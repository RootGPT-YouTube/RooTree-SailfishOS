/*
    RooTheater — a multimedia player for Sailfish OS (used in RooTree).
    Copyright (C) 2026 RootGPT

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program. If not, see <http://www.gnu.org/licenses/>.
*/

// Preso da RooTheater (src/media/DroidCodecBackend.cpp, stesso autore, GPLv3) il 28/11/2026 per il
// lettore video di RooTree 0.9.9: vedi app/src/droid/LEGGIMI.md per cosa è cambiato.

#include "droidcodecbackend.h"
#include "droidcodec.h"
#include "droidvideosink.h"

#include <QUrl>
#include <QThread>
#include <QDebug>

#include <cstring>
#include <cstdlib>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavcodec/bsf.h>
#include <libavutil/mathematics.h>
#include <libavutil/rational.h>
#include <libavutil/channel_layout.h>
#include <libavutil/display.h>
#include <libswresample/swresample.h>

#include <pulse/simple.h>
#include <pulse/error.h>
#include <pulse/def.h>

#include <droidmedia.h>
#include <droidmediacodec.h>
}

#include <chrono>
#include <cmath>

namespace {
// Audio packet-queue depth. Demux blocks when full, so the audio thread's
// real-time pa_simple_write paces the WHOLE pipeline (demux + video) — bounding
// memory and keeping A/V together. ~96 packets ≈ a couple seconds of audio.
const size_t kMaxAudioPackets = 96;

// Video packet-queue depth (demux → video-feed thread). Deliberately deeper than
// kMaxAudioPackets (~2 s) so audio backpressure stays the pipeline's pacer and the
// ~200-290 ms decoder re-prime stall at a loop seam is absorbed here without the
// demux ever blocking — which would also stop it feeding audio (→ PA underrun).
const size_t kMaxVideoPackets = 120;

// Distinct (non-null, non-EOF) sentinel pushed into the audio queue at a loop
// restart. avcodec_flush_buffers() must run on the audio thread (it races the
// concurrent decode if called from the demux thread), and must take effect at the
// right point in the stream — so the demux marks the loop seam in-band here and the
// audio thread flushes its decoder when it pops the marker, clearing stale state
// from the previous lap (the source of the loop-restart audio crackle).
AVPacket *const kAudioFlushMarker = reinterpret_cast<AVPacket *>(1);

// Monotonic wall clock shared between the audio and video threads (microseconds).
qint64 steadyNowUs()
{
    using namespace std::chrono;
    return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
}
}

namespace {

// ffmpeg codec id → (OMX MIME, Annex-B bitstream-filter name). Only codecs the
// droidmedia HW decoders take; selection already gated by DroidCodec.
struct CodecMap { AVCodecID id; const char *mime; const char *bsf; };
const CodecMap kCodecs[] = {
    { AV_CODEC_ID_H264, "video/avc",  "h264_mp4toannexb" },
    { AV_CODEC_ID_HEVC, "video/hevc", "hevc_mp4toannexb" },
    { AV_CODEC_ID_VP9,  "video/x-vnd.on2.vp9", nullptr },
    { AV_CODEC_ID_VP8,  "video/x-vnd.on2.vp8", nullptr },
    { AV_CODEC_ID_MPEG4, "video/mp4v-es", nullptr },
};
const CodecMap *mapFor(AVCodecID id)
{
    for (const auto &m : kCodecs)
        if (m.id == id) return &m;
    return nullptr;
}

// Scan an Annex-B H.264 bitstream for the first SPS (NAL type 7) and PPS (type 8),
// returned WITHOUT start codes but WITH their NAL header byte (as avcC wants them).
// Handles both 3- and 4-byte start codes. Returns true once both are found.
bool extractSpsPps(const uint8_t *d, int size, QByteArray &sps, QByteArray &pps)
{
    int i = 0;
    while (i + 3 <= size) {
        if (!(d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1)) { ++i; continue; }
        const int nalStart = i + 3;
        int j = nalStart;
        while (j + 3 <= size && !(d[j] == 0 && d[j + 1] == 0 && d[j + 2] == 1)) ++j;
        int nalEnd = (j + 3 <= size) ? j : size;
        // Drop the trailing zero(s) that belong to the next NAL's 4-byte start code.
        while (nalEnd > nalStart && d[nalEnd - 1] == 0) --nalEnd;
        if (nalEnd > nalStart) {
            const int type = d[nalStart] & 0x1F;
            if (type == 7 && sps.isEmpty())
                sps = QByteArray(reinterpret_cast<const char *>(d + nalStart), nalEnd - nalStart);
            else if (type == 8 && pps.isEmpty())
                pps = QByteArray(reinterpret_cast<const char *>(d + nalStart), nalEnd - nalStart);
        }
        if (!sps.isEmpty() && !pps.isEmpty())
            return true;
        i = (j + 3 <= size) ? j : size;
    }
    return !sps.isEmpty() && !pps.isEmpty();
}

// Build an AVCDecoderConfigurationRecord (avcC) from one SPS and one PPS NAL.
// Empty if the SPS is too short to read its profile/level triplet.
QByteArray buildAvcc(const QByteArray &sps, const QByteArray &pps)
{
    if (sps.size() < 4)
        return QByteArray();
    QByteArray a;
    a.reserve(11 + sps.size() + pps.size());
    a.append(char(1));              // configurationVersion
    a.append(sps.at(1));            // AVCProfileIndication
    a.append(sps.at(2));            // profile_compatibility
    a.append(sps.at(3));            // AVCLevelIndication
    a.append(char(0xFF));           // 6 reserved bits + lengthSizeMinusOne = 3
    a.append(char(0xE1));           // 3 reserved bits + numOfSequenceParameterSets = 1
    a.append(char((sps.size() >> 8) & 0xFF));
    a.append(char(sps.size() & 0xFF));
    a.append(sps);
    a.append(char(1));              // numOfPictureParameterSets = 1
    a.append(char((pps.size() >> 8) & 0xFF));
    a.append(char(pps.size() & 0xFF));
    a.append(pps);
    return a;
}

// C thunks for the codec's output DroidMediaBufferQueue (its callback arg types
// can't be forward-declared in the header, so the trampolines live here).
// frame_available returns true: WE took the buffer and are responsible for
// releasing it back to the pool (droid_media_buffer_release).
bool frameAvailableThunk(void *data, DroidMediaBuffer *buffer)
{
    static_cast<DroidCodecBackend *>(data)->onFrameAvailable(buffer);
    return true;
}
bool bufferCreatedThunk(void *data, DroidMediaBuffer *buffer)
{
    static_cast<DroidCodecBackend *>(data)->onBufferCreated(buffer);
    return true;   // keep it: false would make droidmedia drop the frame
}
void buffersReleasedThunk(void *) {}

// Buffer ref/unref for droid_media_codec_queue(). droidmedia dereferences this
// callbacks pointer (it does NOT accept null — passing null crashes inside
// libdroidmedia), and may hold the input data past the call, so we hand it an
// owned copy and free it on unref.
void rtBufRef(void *) {}
void rtBufUnref(void *data) { free(data); }

// Max decoded frames buffered between the droidmedia output thread and the present
// thread. Small: just enough to absorb pacing/present jitter without holding many
// gralloc buffers out of the decoder's pool (the sink holds ≤2 more).
constexpr size_t kMaxPendingFrames = 4;
// Minimum time between two decoder (re)starts — see m_restartTimer in the header.
constexpr qint64 kMinRestartGapMs = 2000;

} // namespace

DroidCodecBackend::DroidCodecBackend(QObject *parent)
    : QObject(parent)
{
    // Worker → GUI marshalling for state/position (frames go via frameReady).
    connect(this, &DroidCodecBackend::postState, this,
            &DroidCodecBackend::onPostState, Qt::QueuedConnection);
    connect(this, &DroidCodecBackend::postPosition, this,
            &DroidCodecBackend::onPostPosition, Qt::QueuedConnection);
    connect(this, &DroidCodecBackend::postDuration, this,
            &DroidCodecBackend::onPostDuration, Qt::QueuedConnection);
    connect(this, &DroidCodecBackend::postVideoInfo, this,
            &DroidCodecBackend::onPostVideoInfo, Qt::QueuedConnection);
    m_restartTimer.setSingleShot(true);
    connect(&m_restartTimer, &QTimer::timeout, this, [this]() {
        if (m_pendingSeekMs >= 0)
            seek(m_pendingSeekMs);
    });
}

DroidCodecBackend::~DroidCodecBackend()
{
    stop();
}

void DroidCodecBackend::setVideoSink(DroidVideoSink *sink)
{
    if (m_sink == sink)
        return;
    m_sink = sink;
    emit videoSinkChanged();
}

void DroidCodecBackend::setLoop(bool on)
{
    if (m_loop.load() == on)
        return;
    m_loop.store(on);
    emit loopChanged();
}

// ── lifecycle ────────────────────────────────────────────────────────────────

void DroidCodecBackend::play(const QString &url)
{
    stop();
    m_sinceStart.start();
    m_url = url;
    m_gen.fetch_add(1);    // stale state updates from the torn-down pipeline now drop
    m_stop = false;
    m_paused = false;
    m_firstPtsUs = -1;
    m_loopOffsetUs.store(0);
    m_videoEos = false;
    m_audioDone = false;
    m_presenting = false;
    { std::lock_guard<std::mutex> lk(m_clockMutex); m_clockValid = false; m_clockFrozen = false; }
    emitState(Opening);
    m_presentThread = std::thread([this]() { presentLoop(); });
    m_videoFeedThread = std::thread([this]() { videoFeedLoop(); });
    m_demuxThread = std::thread([this]() { demuxLoop(); });
}

void DroidCodecBackend::pause()
{
    if (m_state == Playing) {
        m_paused = true;
        freezeClock(true);   // stop the master clock so it doesn't run away while paused
        emitState(Paused);
    }
}

void DroidCodecBackend::togglePause()
{
    if (m_state == Playing)
        pause();
    else if (m_state == Paused) {
        m_paused = false;
        // Re-anchor the clock so we don't fast-forward to catch up.
        m_firstPtsUs = -1;
        freezeClock(false);   // resume the master clock from where it paused
        emitState(Playing);
    }
}

void DroidCodecBackend::stop()
{
    m_restartTimer.stop();      // a held-back restart dies with the pipeline
    m_pendingSeekMs = -1;
    m_stop = true;
    m_paused = false;
    // Wake the audio thread (it may be blocked on the packet queue) and the demux
    // thread (it may be blocked pushing to a full queue), then join both.
    m_aqNotEmpty.notify_all();
    m_aqNotFull.notify_all();
    // Wake the present thread (waiting on an empty queue) and onFrameAvailable (it
    // may be blocked pushing to a full queue).
    m_frameQNotEmpty.notify_all();
    m_frameQNotFull.notify_all();
    // Wake the video-feed thread (waiting on an empty queue) and the demux (it may be
    // blocked pushing video to a full queue).
    m_vqNotEmpty.notify_all();
    m_vqNotFull.notify_all();
    if (m_demuxThread.joinable())
        m_demuxThread.join();
    if (m_audioThread.joinable())
        m_audioThread.join();
    // The video-feed thread may be blocked INSIDE droid_media_codec_queue: the
    // codec's input source holds at most 5 buffers and add() waits for room, which
    // only consumption or a drain gives. A decoder that has stalled (restarted again
    // right after starting — two quick track changes or seeks) never consumes, so
    // the join below waited forever and froze the GUI (gdb on the POCO: GUI thread
    // in stop() → join, feed thread in pthread_cond_wait inside libdroidmedia).
    // Draining makes add() drop the buffer and return; nothing is lost, the codec
    // is torn down anyway. The demux is joined, so nothing queues behind it.
    if (m_codec)
        droid_media_codec_drain(m_codec);
    // Join the video-feed thread (it frees any unsubmitted copies on exit) and the
    // present thread (it drains/releases any queued buffers) BEFORE destroying the
    // codec, else a later queue/release hits a dead codec.
    if (m_videoFeedThread.joinable())
        m_videoFeedThread.join();
    if (m_presentThread.joinable())
        m_presentThread.join();
    // Return the sink's pinned buffers to the pool BEFORE destroying the codec
    // (the buffer queue dies with it), else a later release is use-after-free.
    if (m_sink)
        m_sink->reset(!m_seeking);   // a seek keeps the picture, a stop blanks it
    teardown();
    // Close this generation only now: teardown() is what makes the codec fire its EOS
    // callback, and that Ended must still carry the OLD generation so it is dropped.
    m_gen.fetch_add(1);
    if (m_state != Stopped) {
        m_state = Stopped;
        emit stateChanged();
    }
}

void DroidCodecBackend::seek(qlonglong ms)
{
    // Robust seek = RESTART the pipeline at the target. Flushing the live OMX
    // decoder fails on this device: it can't reclaim the output buffers the
    // zero-copy sink still holds ("can not return buffer to native window" →
    // the codec errors out and dies). So we tear down and re-open at the seek
    // point, reusing the proven stop()/play() path. Heavier (codec re-init) but
    // reliable; a smoother in-place seek can come once buffer hand-back is solved.
    if (m_state != Playing && m_state != Paused && m_state != Opening)
        return;
    if (ms < 0)
        ms = 0;
    // Too soon after the last start (or that start hasn't reached Playing yet):
    // hold the restart back, keeping only the latest target (see m_restartTimer).
    const qint64 since = m_sinceStart.isValid() ? m_sinceStart.elapsed() : kMinRestartGapMs;
    if (since < kMinRestartGapMs || m_state == Opening) {
        m_pendingSeekMs = ms;
        m_restartTimer.start(int(qMax<qint64>(100, kMinRestartGapMs - since)));
        m_positionMs = ms;
        emit positionChanged();
        return;
    }
    m_pendingSeekMs = -1;
    m_startMs = ms;        // consumed by openInput() of the restarted pipeline
    m_seeking = true;      // ...and stop() must not blank the picture meanwhile
    play(m_url);           // play() calls stop() first (joins threads, teardown)
    m_seeking = false;
    m_positionMs = ms;     // optimistic until the first post-seek frame posts
    emit positionChanged();
}

void DroidCodecBackend::selectTracks(int videoStream, int audioStream)
{
    if (videoStream == m_wantVideo && audioStream == m_wantAudio)
        return;
    m_wantVideo = videoStream;
    m_wantAudio = audioStream;
    // Restart at the playhead with the new streams (like a seek, it resumes
    // playback if paused); a stopped pipeline picks them up on its next play().
    seek(m_pendingSeekMs >= 0 ? m_pendingSeekMs : m_positionMs);
}

// ── ffmpeg demux + droidmedia decode (worker thread) ─────────────────────────

bool DroidCodecBackend::openInput(const QString &url)
{
    const QString path = QUrl(url).isLocalFile() ? QUrl(url).toLocalFile() : url;
    const QByteArray src = path.toUtf8();
    const QString scheme = QUrl(url).scheme();
    const bool isNetwork = !scheme.isEmpty() && scheme != QLatin1String("file");
    m_errorKind = ErrNone;

    // Without these options ffmpeg parses an HLS/DASH playlist but is then blocked
    // from fetching its http(s) segments, so av_read_frame never yields a packet and
    // the codec errors out — surfacing (misleadingly) as "Hardware decode error".
    // RooTree apre solo file locali: niente opzioni di rete
    int rc = avformat_open_input(&m_fmt, src.constData(), nullptr, nullptr);
    if (rc < 0) {
        // A failed open of a network URL is almost always the connection (DNS, TCP,
        // TLS, 4xx/5xx); a local file that won't open is a bad/unreadable container.
        m_errorKind = isNetwork ? ErrNetwork : ErrDemux;
        qWarning("DroidCodec: avformat_open_input failed"); return false;
    }
    if (avformat_find_stream_info(m_fmt, nullptr) < 0)
        { m_errorKind = ErrDemux; qWarning("DroidCodec: find_stream_info failed"); return false; }

    m_videoStream = av_find_best_stream(m_fmt, AVMEDIA_TYPE_VIDEO, m_wantVideo, -1, nullptr, 0);
    if (m_videoStream < 0)
        { m_errorKind = ErrUnsupported; qWarning("DroidCodec: no video stream"); return false; }

    AVStream *st = m_fmt->streams[m_videoStream];
    const CodecMap *cm = mapFor(st->codecpar->codec_id);
    if (!cm)
        { m_errorKind = ErrUnsupported; qWarning("DroidCodec: codec %d not mapped", st->codecpar->codec_id); return false; }

    // openInput runs on the worker thread; marshal duration/seekable to the GUI
    // thread so the NOTIFY signals fire there (QML never saw them before, which
    // pinned the seek slider to the end with duration stuck at 0).
    if (m_fmt->duration > 0)
        emit postDuration(m_fmt->duration / (AV_TIME_BASE / 1000));

    // RooTree: la rotazione dei video della fotocamera sta nella matrice di
    // visualizzazione del contenitore (in RooTheater la leggeva MediaProbe);
    // av_display_rotation_get dà i gradi ANTIORARI, il disegno li vuole orari
    {
        int rot = 0;
        const AVPacketSideData *sd = av_packet_side_data_get(st->codecpar->coded_side_data,
                                                             st->codecpar->nb_coded_side_data,
                                                             AV_PKT_DATA_DISPLAYMATRIX);
        if (sd && sd->size >= 9 * 4) {
            const double ccw = av_display_rotation_get(reinterpret_cast<const int32_t *>(sd->data));
            if (!std::isnan(ccw))
                rot = (int(std::lround(-ccw)) % 360 + 360) % 360;
            rot = (rot + 45) / 90 * 90 % 360;
        }
        emit postVideoInfo(st->codecpar->width, st->codecpar->height, rot);
    }

    // Seek target carried over from seek() (which restarts the pipeline): jump to
    // the keyframe at/just before it before any packet is read or decoded.
    m_seekFloorUs = m_startMs > 0 ? m_startMs * 1000 : -1;
    if (m_startMs > 0) {
        av_seek_frame(m_fmt, -1, av_rescale(m_startMs, AV_TIME_BASE, 1000), AVSEEK_FLAG_BACKWARD);
        m_startMs = 0;
    }

    // Bitstream filter → Annex-B (mp4/mkv carry AVCC). VP8/VP9 need none.
    if (cm->bsf) {
        const AVBitStreamFilter *f = av_bsf_get_by_name(cm->bsf);
        if (!f || av_bsf_alloc(f, &m_bsf) < 0)
            { m_errorKind = ErrDecode; qWarning("DroidCodec: bsf %s alloc failed", cm->bsf); return false; }
        avcodec_parameters_copy(m_bsf->par_in, st->codecpar);
        m_bsf->time_base_in = st->time_base;
        if (av_bsf_init(m_bsf) < 0)
            { m_errorKind = ErrDecode; qWarning("DroidCodec: bsf init failed"); return false; }
    }
    qInfo("DroidCodec: %s %dx%d mime=%s", cm->bsf ? cm->bsf : "raw",
          st->codecpar->width, st->codecpar->height, cm->mime);

    // droidmedia decoder. codec_data = the (Annex-B, after bsf) SPS/PPS so the
    // OMX decoder is configured even before the first in-band parameter set.
    DroidMediaCodecDecoderMetaData meta;
    std::memset(&meta, 0, sizeof(meta));
    meta.parent.type = cm->mime;
    meta.parent.width = st->codecpar->width;
    meta.parent.height = st->codecpar->height;
    AVRational fr = st->avg_frame_rate;
    meta.parent.fps = (fr.den > 0) ? (fr.num / fr.den) : 30;
    // No NO_MEDIA_BUFFER flag: the decoder outputs gralloc buffers on its
    // DroidMediaBufferQueue (zero-copy v0.3.3), not a linear CPU buffer.
    // meta.parent.flags stays 0 (memset above).

    // codec_data MUST be the container's codec config (avcC/hvcC box), NOT the
    // Annex-B SPS/PPS: droidmedia hands it to stagefright's
    // convertMetaDataToMessage(), which parses it as an avcC box (passing the
    // bsf's Annex-B extradata here fails with "Cannot convertMetaDataToMessage").
    // The decoded *frames* are still fed as Annex-B via the bitstream filter.
    const AVCodecParameters *vpar = st->codecpar;
    const bool haveAvcc = vpar->extradata && vpar->extradata_size >= 7
                          && vpar->extradata[0] == 1;
    if (haveAvcc) {
        meta.codec_data.size = vpar->extradata_size;
        meta.codec_data.data = vpar->extradata;
    } else if (vpar->codec_id == AV_CODEC_ID_H264) {
        // MPEG-TS HLS (and raw H.264) carry no avcC — SPS/PPS are in-band Annex-B.
        // Find them (from any annexb extradata first, else by pre-reading packets)
        // and synthesize the avcC droidmedia needs. Pre-read packets are stashed in
        // m_primePackets and replayed by demuxLoop() so no frames are lost.
        QByteArray sps, pps;
        if (vpar->extradata && vpar->extradata_size > 0)
            extractSpsPps(vpar->extradata, vpar->extradata_size, sps, pps);
        if (sps.isEmpty() || pps.isEmpty()) {
            AVPacket *pp = av_packet_alloc();
            int guard = 0;
            while (guard++ < 200 && (sps.isEmpty() || pps.isEmpty())) {
                if (av_read_frame(m_fmt, pp) < 0) break;
                AVPacket *keep = av_packet_alloc();
                av_packet_move_ref(keep, pp);
                m_primePackets.push_back(keep);
                if (keep->stream_index == m_videoStream)
                    extractSpsPps(keep->data, keep->size, sps, pps);
            }
            av_packet_free(&pp);
        }
        m_codecData = buildAvcc(sps, pps);
        if (!m_codecData.isEmpty()) {
            meta.codec_data.size = m_codecData.size();
            meta.codec_data.data = reinterpret_cast<uint8_t *>(m_codecData.data());
            qInfo("DroidCodec: synthesized avcC (%d B) from in-band SPS/PPS",
                  int(m_codecData.size()));
        } else {
            qWarning("DroidCodec: no in-band SPS/PPS found — decoder may fail");
        }
    }

    if (!droid_media_codec_is_supported(&meta.parent, false))
        { m_errorKind = ErrUnsupported; qWarning("DroidCodec: is_supported=false for %s", cm->mime); return false; }

    m_codec = droid_media_codec_create_decoder(&meta);
    if (!m_codec)
        { m_errorKind = ErrDecode; qWarning("DroidCodec: create_decoder returned null"); return false; }

    DroidMediaCodecCallbacks cb;
    std::memset(&cb, 0, sizeof(cb));
    cb.signal_eos = &DroidCodecBackend::eosCb;
    cb.error = &DroidCodecBackend::errorCb;
    cb.size_changed = &DroidCodecBackend::sizeChangedCb;
    droid_media_codec_set_callbacks(m_codec, &cb, this);

    // Output path: decoded gralloc buffers arrive on the codec's buffer queue.
    m_queue = droid_media_codec_get_buffer_queue(m_codec);
    if (!m_queue)
        { m_errorKind = ErrDecode; qWarning("DroidCodec: get_buffer_queue returned null"); return false; }
    DroidMediaBufferQueueCallbacks qcb;
    std::memset(&qcb, 0, sizeof(qcb));
    qcb.buffer_created = &bufferCreatedThunk;
    qcb.frame_available = &frameAvailableThunk;
    qcb.buffers_released = &buffersReleasedThunk;
    droid_media_buffer_queue_set_callbacks(m_queue, &qcb, this);

    if (!droid_media_codec_start(m_codec))
        { m_errorKind = ErrDecode; qWarning("DroidCodec: codec_start failed"); return false; }
    qInfo("DroidCodec: decoder started (buffer-queue output)");

    // Audio is best-effort: a failure here must not stop the (working) video.
    m_hasAudio = openAudio();
    return true;
}

bool DroidCodecBackend::openAudio()
{
    if (m_wantAudio == -2)
        { qInfo("DroidCodec: audio track off"); return false; }
    m_audioStream = av_find_best_stream(m_fmt, AVMEDIA_TYPE_AUDIO, m_wantAudio, -1, nullptr, 0);
    if (m_audioStream < 0)
        { qInfo("DroidCodec: no audio stream"); return false; }

    AVStream *as = m_fmt->streams[m_audioStream];
    const AVCodec *dec = avcodec_find_decoder(as->codecpar->codec_id);
    if (!dec) { qWarning("DroidCodec: no audio decoder for id %d", as->codecpar->codec_id); return false; }
    m_audioCtx = avcodec_alloc_context3(dec);
    if (!m_audioCtx) return false;
    avcodec_parameters_to_context(m_audioCtx, as->codecpar);
    if (avcodec_open2(m_audioCtx, dec, nullptr) < 0)
        { qWarning("DroidCodec: avcodec_open2 (audio) failed"); return false; }

    m_outRate = m_audioCtx->sample_rate > 0 ? m_audioCtx->sample_rate : 48000;
    m_outChannels = m_audioCtx->ch_layout.nb_channels >= 2 ? 2 : 1; // downmix to stereo/mono

    AVChannelLayout outLayout;
    av_channel_layout_default(&outLayout, m_outChannels);
    if (swr_alloc_set_opts2(&m_swr, &outLayout, AV_SAMPLE_FMT_S16, m_outRate,
                            &m_audioCtx->ch_layout, m_audioCtx->sample_fmt,
                            m_audioCtx->sample_rate, 0, nullptr) < 0 || swr_init(m_swr) < 0)
        { qWarning("DroidCodec: swresample init failed"); av_channel_layout_uninit(&outLayout); return false; }
    av_channel_layout_uninit(&outLayout);

    qInfo("DroidCodec: audio %d Hz, %d ch (out S16) — PulseAudio", m_outRate, m_outChannels);
    m_audioThread = std::thread([this]() { audioLoop(); });
    return true;
}

void DroidCodecBackend::demuxLoop()
{
    if (!DroidCodec::initialize() || !openInput(m_url)) {
        emitState(Error);
        return;
    }
    emitState(Playing);

    AVStream *st = m_fmt->streams[m_videoStream];
    AVPacket *pkt = av_packet_alloc();
    AVPacket *out = av_packet_alloc();

    auto submit = [&](AVPacket *p) {
        // droidmedia may hold the input data past the call and frees it via the
        // unref callback, so build an owned copy (not the AVPacket's buffer) here on
        // the demux thread, then hand it to the video-feed thread, which does the
        // (possibly blocking) droid_media_codec_queue. Keeping the blocking call off
        // the demux thread is what stops a loop-seam re-prime stall starving audio.
        void *copy = malloc(static_cast<size_t>(p->size));
        if (!copy)
            return;
        std::memcpy(copy, p->data, static_cast<size_t>(p->size));

        VideoPacket vp;
        vp.data = copy;
        vp.size = p->size;
        vp.ts = ((p->pts != AV_NOPTS_VALUE)
                 ? av_rescale_q(p->pts, st->time_base, AVRational{1, 1000000}) : 0)
                + m_loopOffsetUs.load();   // keep fed ts monotonic across loops
        vp.sync = (p->flags & AV_PKT_FLAG_KEY) != 0;

        std::unique_lock<std::mutex> lk(m_vqMutex);
        m_vqNotFull.wait(lk, [this] { return m_stop || m_vq.size() < kMaxVideoPackets; });
        if (m_stop) { lk.unlock(); free(copy); return; }
        m_vq.push_back(vp);
        lk.unlock();
        m_vqNotEmpty.notify_one();
    };

    // Route one demuxed packet to the video (bsf → submit) or the audio queue.
    // Shared by the prime-packet replay below and the main read loop.
    auto dispatch = [&](AVPacket *p) {
        if (p->stream_index == m_videoStream) {
            if (m_bsf) {
                if (av_bsf_send_packet(m_bsf, p) == 0)
                    while (av_bsf_receive_packet(m_bsf, out) == 0) {
                        submit(out);
                        av_packet_unref(out);
                    }
            } else {
                submit(p);
            }
        } else if (m_hasAudio && p->stream_index == m_audioStream) {
            // Hand a cloned packet to the audio thread, with backpressure: this
            // wait is what paces the demux (and thus the whole pipeline) to the
            // audio thread's real-time output.
            if (AVPacket *clone = av_packet_clone(p)) {
                // Same loop offset as the video, in the audio stream's time base,
                // so the audio master clock stays monotonic across loops too.
                const qint64 off = m_loopOffsetUs.load();
                if (off > 0) {
                    const int64_t a = av_rescale_q(off, AVRational{1, 1000000},
                                                   m_fmt->streams[m_audioStream]->time_base);
                    if (clone->pts != AV_NOPTS_VALUE) clone->pts += a;
                    if (clone->dts != AV_NOPTS_VALUE) clone->dts += a;
                }
                std::unique_lock<std::mutex> lk(m_aqMutex);
                m_aqNotFull.wait(lk, [this] { return m_stop || m_aq.size() < kMaxAudioPackets; });
                if (m_stop) { lk.unlock(); av_packet_free(&clone); }
                else { m_aq.push_back(clone); lk.unlock(); m_aqNotEmpty.notify_one(); }
            }
        }
    };

    // Replay packets pre-read while synthesizing the avcC (MPEG-TS), in order, so
    // the decoder sees the stream from its first byte. Empty for containers w/ avcC.
    for (AVPacket *p : m_primePackets) {
        if (!m_stop)
            dispatch(p);
        av_packet_free(&p);
    }
    m_primePackets.clear();

    while (!m_stop) {
        if (m_paused) { QThread::msleep(20); continue; }
        if (av_read_frame(m_fmt, pkt) < 0) {
            // EOF. If looping, rewind the demuxer and keep feeding the SAME
            // decoder (no teardown). Bump the timestamp offset by the file
            // duration so fed video+audio ts stay monotonic across loops.
            av_packet_unref(pkt);
            if (m_loop.load() && !m_stop && m_fmt->duration > 0) {
                m_loopOffsetUs.fetch_add(m_fmt->duration);
                av_seek_frame(m_fmt, -1, 0, AVSEEK_FLAG_BACKWARD);
                if (m_bsf) av_bsf_flush(m_bsf);
                // Mark the loop seam in-band so the audio thread flushes its decoder
                // before the next lap's packets (avoids the restart crackle).
                if (m_hasAudio) {
                    std::lock_guard<std::mutex> lk(m_aqMutex);
                    m_aq.push_back(kAudioFlushMarker);
                    m_aqNotEmpty.notify_one();
                }
                continue;
            }
            break;
        }
        dispatch(pkt);
        av_packet_unref(pkt);
    }

    // Tell the audio thread no more packets are coming (EOF sentinel = nullptr).
    if (m_hasAudio) {
        std::lock_guard<std::mutex> lk(m_aqMutex);
        m_aq.push_back(nullptr);
        m_aqNotEmpty.notify_one();
    }

    // Tell the video-feed thread to drain the decoder (end-of-stream) AFTER it has
    // submitted every queued packet — an in-band null marker, not a direct drain
    // here, because the demux raced ahead and m_vq may still be draining.
    if (!m_stop) {
        std::lock_guard<std::mutex> lk(m_vqMutex);
        m_vq.push_back(VideoPacket{nullptr, 0, 0, false});
        m_vqNotEmpty.notify_one();
    }
    av_packet_free(&pkt);
    av_packet_free(&out);
}

void DroidCodecBackend::videoFeedLoop()
{
    while (!m_stop) {
        if (m_paused) { QThread::msleep(20); continue; }

        VideoPacket vp;
        {
            std::unique_lock<std::mutex> lk(m_vqMutex);
            m_vqNotEmpty.wait(lk, [this] { return m_stop || !m_vq.empty(); });
            if (m_stop) break;
            vp = m_vq.front();
            m_vq.pop_front();
            lk.unlock();
            m_vqNotFull.notify_one();
        }

        if (!vp.data) {                       // EOF marker: signal end-of-stream
            // Drain tells the decoder no more input is coming; it still has to push
            // out the frames it holds. Ending here would cut the tail (see
            // waitForPlaybackEnd), so wait for the pipeline to run dry first.
            droid_media_codec_drain(m_codec);
            waitForPlaybackEnd();
            if (!m_stop) {
                // Land the position exactly on the end: the last frame's timestamp
                // is short of the file duration whenever the video track is (phone
                // -camera clips always are), and a progress bar frozen at 89% reads
                // as "it stopped early" even though the audio played out.
                if (m_durationMs > 0)
                    emit postPosition(m_durationMs);
                emitState(Ended);
            }
            continue;
        }

        DroidMediaCodecData d;
        std::memset(&d, 0, sizeof(d));
        d.data.data = vp.data;
        d.data.size = vp.size;
        d.ts = vp.ts;
        d.sync = vp.sync;

        // Non-null callbacks are REQUIRED: droid_media_codec_queue dereferences this
        // pointer (passing null crashes inside libdroidmedia at +0x12c4c).
        DroidMediaBufferCallbacks cb;
        std::memset(&cb, 0, sizeof(cb));
        cb.ref = &rtBufRef;
        cb.unref = &rtBufUnref;   // frees the copy when droidmedia is done
        cb.data = vp.data;
        droid_media_codec_queue(m_codec, &d, &cb); // may block on decoder input
    }

    // Stopping: free any copies not yet handed to the codec (the codec frees the
    // ones it already took via the unref callback).
    std::lock_guard<std::mutex> lk(m_vqMutex);
    for (const auto &vp : m_vq)
        free(vp.data);
    m_vq.clear();
    m_vqNotFull.notify_all();
}

void DroidCodecBackend::audioLoop()
{
    AVFrame *frame = av_frame_alloc();
    int maxOutSamples = 0;
    uint8_t *outBuf = nullptr;   // interleaved S16 scratch
    int err = 0;

    auto popPacket = [this](AVPacket **pktOut, bool *eof) -> bool {
        std::unique_lock<std::mutex> lk(m_aqMutex);
        m_aqNotEmpty.wait(lk, [this] { return m_stop || !m_aq.empty(); });
        if (m_stop) return false;
        AVPacket *p = m_aq.front();
        m_aq.pop_front();
        lk.unlock();
        m_aqNotFull.notify_one();
        if (!p) { *eof = true; *pktOut = nullptr; return true; } // EOF sentinel
        *pktOut = p;
        return true;
    };

    AVStream *as = m_fmt->streams[m_audioStream];
    bool eof = false;
    while (!m_stop && !eof) {
        if (m_paused) { QThread::msleep(20); continue; }

        AVPacket *pkt = nullptr;
        if (!popPacket(&pkt, &eof))
            break;
        if (pkt == kAudioFlushMarker) {        // loop seam: clear stale decoder state
            avcodec_flush_buffers(m_audioCtx);
            continue;
        }
        if (avcodec_send_packet(m_audioCtx, pkt) == 0 || eof) { /* keep draining on eof */ }
        av_packet_free(&pkt);

        while (!m_stop && avcodec_receive_frame(m_audioCtx, frame) == 0) {
            // Accurate seek: audio that ends before the target is never played.
            const qint64 floorUs = m_seekFloorUs.load();
            if (floorUs >= 0 && frame->pts != AV_NOPTS_VALUE && frame->sample_rate > 0) {
                const qint64 startUs = av_rescale_q(frame->pts, as->time_base, AVRational{1, 1000000});
                const qint64 durUs = qint64(frame->nb_samples) * 1000000 / frame->sample_rate;
                if (startUs + durUs <= floorUs)
                    continue;
            }
            const int outSamples = swr_get_out_samples(m_swr, frame->nb_samples);
            const int needBytes = outSamples * m_outChannels * 2;
            if (outSamples > maxOutSamples) {
                free(outBuf);
                outBuf = static_cast<uint8_t *>(malloc(needBytes));
                maxOutSamples = outSamples;
            }
            if (!outBuf) break;
            const int n = swr_convert(m_swr, &outBuf, outSamples,
                                      const_cast<const uint8_t **>(frame->extended_data),
                                      frame->nb_samples);
            if (n <= 0)
                continue;
            const int bytes = n * m_outChannels * 2;

            // Lazily open the PulseAudio stream now that we know the format.
            if (!m_pa) {
                pa_sample_spec ss;
                ss.format = PA_SAMPLE_S16LE;
                ss.rate = m_outRate;
                ss.channels = m_outChannels;
                // Cap the buffer to ~150 ms. The server default is much larger
                // (~300 ms), so audio only becomes audible after a long prefill;
                // video then has to wait that long for the master clock at startup
                // (the residual startup hitch). A smaller buffer makes audio audible
                // sooner — shorter startup wait — while staying well clear of
                // underruns at 30 fps. Other fields = (uint32_t)-1 ⇒ server default.
                pa_buffer_attr attr;
                std::memset(&attr, 0xFF, sizeof(attr));
                attr.tlength = (static_cast<uint32_t>(m_outRate) * m_outChannels * 2) * 150 / 1000;
                m_pa = pa_simple_new(nullptr, "RooTree", PA_STREAM_PLAYBACK, nullptr,
                                     "playback", &ss, nullptr, &attr, &err);
                if (!m_pa) { qWarning("DroidCodec: pa_simple_new failed: %s", pa_strerror(err)); m_hasAudio = false; goto done; }
                qInfo("DroidCodec: PulseAudio stream opened");
            }

            // Master clock: timestamp of audio now AUDIBLE = this frame's pts minus
            // whatever is still buffered downstream in PulseAudio.
            if (frame->pts != AV_NOPTS_VALUE) {
                const qint64 ptsUs = av_rescale_q(frame->pts, as->time_base, AVRational{1, 1000000});
                const pa_usec_t lat = pa_simple_get_latency(m_pa, &err);
                setAudioAnchor(qMax<qint64>(0, ptsUs - static_cast<qint64>(lat)));
            }

            if (pa_simple_write(m_pa, outBuf, static_cast<size_t>(bytes), &err) < 0) {
                qWarning("DroidCodec: pa_simple_write failed: %s", pa_strerror(err));
                m_hasAudio = false;
                goto done;
            }
        }
    }

done:
    if (m_pa && !m_stop)
        pa_simple_drain(m_pa, &err);   // returns once the buffer has been played out
    m_audioDone = true;                // ⇒ the audio side of the file is finished
    free(outBuf);
    av_frame_free(&frame);
}

// ── decoded-frame path (droidmedia decode thread) ────────────────────────────

void DroidCodecBackend::eosCb(void *data)
{
    // The decoder has emitted everything it had. NOT the end of playback: queued
    // frames may still be waiting to be presented and the audio tail may still be
    // playing. Just record it — waitForPlaybackEnd() decides when it is over.
    // (This also fires during teardown(), which is why it must not emit anything.)
    static_cast<DroidCodecBackend *>(data)->m_videoEos = true;
}

void DroidCodecBackend::waitForPlaybackEnd()
{
    // Runs on the video-feed thread once the last packet has been drained into the
    // decoder. Playback is over when BOTH sides have run dry:
    //   video — the codec signalled EOS (or stopped producing), the present queue
    //           is empty and no frame is being paced;
    //   audio — the audio thread has returned from pa_simple_drain(), i.e. the
    //           PulseAudio buffer has actually been played out.
    // Waiting for the audio is what restores the tail on phone-camera clips, whose
    // audio track outlives the video track by ~0.45 s.
    const int kIdleMs  = 500;    // no frames for this long ⇒ the decoder is done
    const int kLimitMs = 15000;  // hang guard: never wait forever on a stuck codec

    QElapsedTimer t;
    t.start();
    qint64 idleSince = -1;

    while (!m_stop) {
        if (m_paused) {          // paused on the last frame: don't run the guards
            t.restart();
            idleSince = -1;
            QThread::msleep(20);
            continue;
        }

        bool idle;
        {
            std::lock_guard<std::mutex> lk(m_frameQMutex);
            idle = m_frameQ.empty();
        }
        idle = idle && !m_presenting.load();

        if (!idle)
            idleSince = -1;
        else if (idleSince < 0)
            idleSince = t.elapsed();

        // Trust the EOS callback, but don't depend on it: if the decoder simply
        // stops delivering, an idle present pipeline means the same thing.
        const bool videoDone = idle && idleSince >= 0
                && (m_videoEos.load() || t.elapsed() - idleSince >= kIdleMs);
        const bool audioDone = !m_hasAudio.load() || m_audioDone.load();
        if (videoDone && audioDone)
            return;

        // Keep the position moving while the audio tail plays. It is normally
        // driven by presented frames, and there are none left down here.
        if (m_hasAudio.load()) {
            const qint64 clk = masterClockUs();
            if (clk >= 0) {
                const qint64 posMs = qMax<qint64>(0, (clk - m_loopOffsetUs.load()) / 1000);
                if (posMs - m_lastPosEmitMs >= 200) {
                    m_lastPosEmitMs = posMs;
                    emit postPosition(m_durationMs > 0 ? qMin(posMs, (qint64)m_durationMs) : posMs);
                }
            }
        }

        if (t.elapsed() > kLimitMs) {
            qWarning("DroidCodec: end-of-stream wait timed out (videoEos=%d audioDone=%d)",
                     int(m_videoEos.load()), int(m_audioDone.load()));
            return;
        }
        QThread::msleep(20);
    }
}

void DroidCodecBackend::errorCb(void *data, int err)
{
    qWarning("DroidCodec: codec error callback err=%d", err);
    auto *self = static_cast<DroidCodecBackend *>(data);
    self->m_errorKind = ErrDecode;   // a runtime fault inside the HW decoder
    self->emitState(Error);
}

int DroidCodecBackend::sizeChangedCb(void *, int32_t, int32_t)
{
    return 0; // geometry is read per buffer from droid_media_buffer_get_info
}

void DroidCodecBackend::setAudioAnchor(qint64 audibleUs)
{
    // The raw measurement audibleUs = (audio pts − PulseAudio latency) is JUMPY:
    // pa_simple_get_latency() is quantised to PA's fragment size, so it advances in
    // ~80 ms stair-steps. Re-anchoring the master clock to it every audio frame made
    // masterClockUs() step instead of run smoothly, and any video frame landing on a
    // step's riser over-slept by up to a fragment (~80 ms), blocking the decoder
    // output thread → the periodic startup stutter.
    //
    // Instead keep a free-running clock and only SLEW it toward the measurement: a
    // proportional low-pass that rejects the quantisation noise while still tracking
    // the true (real-time) audio playhead. A large discontinuity (seek/loop restart)
    // still snaps so we don't slew across a gap for seconds.
    std::lock_guard<std::mutex> lk(m_clockMutex);
    const qint64 now = steadyNowUs();
    if (!m_clockValid) {
        m_clockBaseUs = audibleUs;
        m_clockBaseAtUs = now;
        m_clockValid = true;
        return;
    }
    const qint64 projected = m_clockBaseUs + (now - m_clockBaseAtUs);
    const qint64 err = audibleUs - projected;
    // ±300 ms ⇒ a real discontinuity, not jitter: snap. Otherwise slew by err/8.
    m_clockBaseUs   = (err > 300000 || err < -300000) ? audibleUs : projected + err / 8;
    m_clockBaseAtUs = now;
}

qint64 DroidCodecBackend::masterClockUs()
{
    std::lock_guard<std::mutex> lk(m_clockMutex);
    if (!m_clockValid)
        return -1;
    if (m_clockFrozen)               // paused: hold the clock where it was
        return m_clockBaseUs;
    return m_clockBaseUs + (steadyNowUs() - m_clockBaseAtUs);
}

void DroidCodecBackend::freezeClock(bool freeze)
{
    std::lock_guard<std::mutex> lk(m_clockMutex);
    if (freeze == m_clockFrozen || !m_clockValid)
        { m_clockFrozen = freeze; return; }
    const qint64 now = steadyNowUs();
    if (freeze)
        m_clockBaseUs += now - m_clockBaseAtUs; // capture the value at pause
    m_clockBaseAtUs = now;                       // resume continues from that value
    m_clockFrozen = freeze;
}

void DroidCodecBackend::onBufferCreated(_DroidMediaBuffer *buffer)
{
    // Non-null user data, or droidmedia calls buffer_created again — with one more
    // reference — every time it hands a reused slot back (private.cpp: "Recreate
    // the user data if it was cleared").
    droid_media_buffer_set_user_data(buffer, this);
    std::lock_guard<std::mutex> lk(m_ownedMutex);
    m_ownedBuffers.push_back(buffer);
}

void DroidCodecBackend::onFrameAvailable(_DroidMediaBuffer *buffer)
{
    // Runs on the droidmedia output thread. Do NOT pace here — that would block the
    // next frame's delivery. Read the timestamp and hand the buffer to the present
    // thread, which paces it. Backpressure (queue full) is the only wait, and it
    // applies only when we are genuinely ahead, not for every frame's full duration.
    if (m_stop) { droid_media_buffer_release(buffer, nullptr, nullptr); return; }

    DroidMediaBufferInfo info;
    std::memset(&info, 0, sizeof(info));
    droid_media_buffer_get_info(buffer, &info);

    // Buffer-queue timestamps follow the Android graphics convention: nanoseconds.
    // (Verified by the per-frame delta in the log; ~33e6 ⇒ ns @ 30fps.) Audio pts
    // and this share one timeline: video us == ts/1000 == absolute file time.
    const qint64 vptsUs = info.timestamp / 1000;

    std::unique_lock<std::mutex> lk(m_frameQMutex);
    m_frameQNotFull.wait(lk, [this] { return m_stop || m_frameQ.size() < kMaxPendingFrames; });
    if (m_stop) { lk.unlock(); droid_media_buffer_release(buffer, nullptr, nullptr); return; }
    m_frameQ.push_back({ buffer, vptsUs });
    lk.unlock();
    m_frameQNotEmpty.notify_one();
}

void DroidCodecBackend::presentLoop()
{
    while (true) {
        // Honour pause here too: otherwise the thread keeps draining frames already
        // decoded/buffered ahead (present queue + decoder output pool) against the
        // free-running master clock, so the picture coasts ~1 s past the pause press.
        if (m_paused && !m_stop) { QThread::msleep(20); continue; }
        PendingFrame f;
        {
            std::unique_lock<std::mutex> lk(m_frameQMutex);
            m_frameQNotEmpty.wait(lk, [this] { return m_stop || !m_frameQ.empty(); });
            if (m_stop) break;
            f = m_frameQ.front();
            m_frameQ.pop_front();
            lk.unlock();
            m_frameQNotFull.notify_one();
        }
        // Accurate seek: frames between the keyframe and the target go straight
        // back to the decoder, unshown (20 ms slack keeps the frame AT the target).
        const qint64 floorUs = m_seekFloorUs.load();
        if (floorUs >= 0 && f.vptsUs + 20000 < floorUs) {
            droid_media_buffer_release(f.buf, nullptr, nullptr);
            continue;
        }
        paceAndPresent(f.buf, f.vptsUs);
    }
    // Stopping: release any buffers still queued before the codec is torn down.
    std::lock_guard<std::mutex> lk(m_frameQMutex);
    for (const auto &f : m_frameQ)
        droid_media_buffer_release(f.buf, nullptr, nullptr);
    m_frameQ.clear();
    m_frameQNotFull.notify_all();
}

// RAII flag for the pacing window (see waitForPlaybackEnd): a frame popped from
// the queue but not yet handed to the sink must not look like an idle pipeline.
namespace {
struct PresentingFlag {
    std::atomic<bool> &f;
    explicit PresentingFlag(std::atomic<bool> &flag) : f(flag) { f = true; }
    ~PresentingFlag() { f = false; }
};
}

void DroidCodecBackend::paceAndPresent(_DroidMediaBuffer *buffer, qint64 vptsUs)
{
    PresentingFlag presenting(m_presenting);
    // Runs on the present thread: pace against the master (audio) clock, post the
    // position, then hand the gralloc buffer to the zero-copy sink.
    const qint64 ts = vptsUs * 1000;

    if (m_hasAudio && masterClockUs() >= 0) {
        // A/V sync: audio is the master clock — hold the frame until audio
        // playback reaches its timestamp (present immediately if already late).
        // masterClockUs() interpolates between audio anchors so this is smooth.
        while (!m_stop) {
            const qint64 ahead = vptsUs - masterClockUs();
            if (ahead <= 2000) break; // within 2ms or late
            QThread::msleep(static_cast<unsigned long>(qMin<qint64>(ahead / 1000, 500)));
        }
    } else {
        // No audio stream (or audio not started yet): pace to wall clock anchored
        // at the first frame, as in stage 1. (We must NOT hold here waiting for the
        // audio clock: holding stops the present thread draining the decoder, which
        // back-pressures the demux thread off the audio packets too, starving the
        // very clock we'd be waiting for.)
        if (m_firstPtsUs < 0) { m_firstPtsUs = ts; m_clock.restart(); }
        const qint64 targetMs = (ts - m_firstPtsUs) / 1000000;
        const qint64 elapsed = m_clock.elapsed();
        if (targetMs > elapsed + 2 && !m_stop)
            QThread::msleep(static_cast<unsigned long>(qMin<qint64>(targetMs - elapsed, 1000)));
    }

    if (!m_stop) {
        // Pacing uses the absolute (offset) ts to match the audio clock, but the
        // UI shows the within-loop position (offset is 0 when not looping).
        const qint64 posUs = vptsUs - m_loopOffsetUs.load();
        const qint64 posMs = (posUs > 0 ? posUs : 0) / 1000;
        // Throttle UI position updates to ~5 Hz. Emitting every frame (30/s) floods
        // the GUI thread (seek-bar/time-label re-eval) and, crucially, delays the
        // queued requestUpdate that recycles decoder output buffers — starving the
        // HW decoder and causing late frames. Always emit on a backward jump
        // (seek/loop) so the UI snaps immediately.
        if (m_lastPosEmitMs < 0 || posMs < m_lastPosEmitMs
            || posMs - m_lastPosEmitMs >= 200) {
            m_lastPosEmitMs = posMs;
            emit postPosition(posMs);
        }
    }

    // Hand the gralloc buffer to the zero-copy sink (it owns the release once it
    // has wrapped/displayed it). With no sink, recycle it straight away.
    if (m_sink && !m_stop)
        m_sink->presentBuffer(buffer);
    else
        droid_media_buffer_release(buffer, nullptr, nullptr);
}

// ── GUI-thread state updates ─────────────────────────────────────────────────

void DroidCodecBackend::emitState(int s)
{
    emit postState(s, m_gen.load());
}

void DroidCodecBackend::onPostState(int s, int gen)
{
    // Emitted by a pipeline that has since been torn down (stop/seek/track change):
    // its state no longer describes what is playing, so drop it.
    if (gen != m_gen.load())
        return;
    if (m_state == s)
        return;
    m_state = static_cast<State>(s);
    emit stateChanged();
}

void DroidCodecBackend::onPostPosition(qlonglong ms)
{
    // Buffers arrive in display order, so position is naturally monotonic during
    // play; we must NOT clamp it (that would block a backward seek's new position).
    m_positionMs = ms;
    emit positionChanged();
}

void DroidCodecBackend::onPostDuration(qlonglong ms)
{
    m_durationMs = ms;
    emit durationChanged();
    if (!m_seekable) {
        m_seekable = true;
        emit seekableChanged();
    }
}

void DroidCodecBackend::onPostVideoInfo(int width, int height, int rotation)
{
    if (width == m_videoW && height == m_videoH && rotation == m_rotation)
        return;
    m_videoW = width;
    m_videoH = height;
    m_rotation = rotation;
    emit videoInfoChanged();
}

void DroidCodecBackend::teardown()
{
    if (m_codec) {
        droid_media_codec_stop(m_codec);
        droid_media_codec_destroy(m_codec);
        m_codec = nullptr;
        m_queue = nullptr; // owned by the codec; just drop our reference
    }
    // Hand back the references buffer_created gave us (see m_ownedBuffers). The
    // threads are joined and the sink has released its buffers, but it may still
    // hold an EGLImage of one of them for the render thread to destroy: the sink
    // drops them after that (DroidVideoSink::retireBuffers).
    {
        std::vector<_DroidMediaBuffer *> owned;
        {
            std::lock_guard<std::mutex> lk(m_ownedMutex);
            owned.swap(m_ownedBuffers);
        }
        if (m_sink)
            m_sink->retireBuffers(owned);
        else
            for (_DroidMediaBuffer *b : owned)
                droid_media_buffer_destroy(b);
    }
    if (m_bsf) { av_bsf_free(&m_bsf); m_bsf = nullptr; }

    // Pre-read prime packets (TS avcC synthesis) not consumed by demuxLoop, e.g.
    // when openInput() failed after pre-reading. Safe to free unconditionally.
    for (AVPacket *p : m_primePackets) av_packet_free(&p);
    m_primePackets.clear();
    m_codecData.clear();

    // Audio teardown (the audio thread is already joined by stop()).
    if (m_pa) { pa_simple_free(m_pa); m_pa = nullptr; }
    if (m_swr) { swr_free(&m_swr); m_swr = nullptr; }
    if (m_audioCtx) { avcodec_free_context(&m_audioCtx); m_audioCtx = nullptr; }
    {
        std::lock_guard<std::mutex> lk(m_aqMutex);
        for (AVPacket *p : m_aq) if (p && p != kAudioFlushMarker) av_packet_free(&p);
        m_aq.clear();
    }
    m_audioStream = -1;
    m_hasAudio = false;
    { std::lock_guard<std::mutex> lk(m_clockMutex); m_clockValid = false; m_clockFrozen = false; }

    if (m_fmt) { avformat_close_input(&m_fmt); m_fmt = nullptr; }
    m_videoStream = -1;
    m_positionMs = 0;
}
