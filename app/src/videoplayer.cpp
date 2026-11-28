#include "videoplayer.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCall>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QQuickWindow>
#include <QSGImageNode>
#include <QScreen>
#include <QUrl>

#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include "droid/droidcodec.h"
#include "droid/droidcodecbackend.h"
#include "droid/droidvideosink.h"
#include "thumbnailer.h"

namespace {
// MCE tiene acceso lo schermo per 60 s a ogni richiesta: la si rinnova prima
constexpr int blankingPauseMs = 50000;

void mceCall(const char *method)
{
    QDBusConnection::systemBus().asyncCall(QDBusMessage::createMethodCall(
        QStringLiteral("com.nokia.mce"), QStringLiteral("/com/nokia/mce/request"),
        QStringLiteral("com.nokia.mce.request"), QString::fromLatin1(method)));
}

// il primo elemento che c'è fra quelli chiesti (videoconvertscale è di GStreamer 1.22+)
bool hasElement(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return false;
    gst_object_unref(f);
    return true;
}
}

VideoPlayer::VideoPlayer(QQuickItem *parent)
    : QQuickItem(parent)
{
    setFlag(ItemHasContents, true);
    m_poll.setInterval(100);
    connect(&m_poll, &QTimer::timeout, this, &VideoPlayer::poll);
    m_blanking.setInterval(blankingPauseMs);
    connect(&m_blanking, &QTimer::timeout, this, [] { mceCall("req_display_blanking_pause"); });

    // Chiudendo l'app (gesto verso l'alto) col video che va, RooTree moriva con
    // SIGBUS (POCO, 28/11 18:44:53): decoder, thread e buffer gralloc si
    // smontavano mentre Qt distruggeva già finestra e contesto EGL. Si ferma
    // tutto prima, con tutto ancora vivo: quando la finestra sparisce e quando
    // l'app sta per uscire (l'ordine di RooTheater: buffer restituiti, poi decoder).
    connect(qApp, &QCoreApplication::aboutToQuit, this, &VideoPlayer::stop);
    connect(this, &QQuickItem::windowChanged, this, [this](QQuickWindow *w) {
        if (!w)
            return;
        connect(w, &QWindow::visibleChanged, this, [this](bool visible) {
            if (!visible && m_mode != None)
                stop();
        });
    });

    // il motore hardware di RooTheater: il backend (thread suoi) e la superficie
    // che disegna senza copie, figlia di questo elemento
    m_sink = new DroidVideoSink(this);
    m_sink->setVisible(false);
    m_droid = new DroidCodecBackend(this);
    m_droid->setVideoSink(m_sink);
    connect(m_droid, &DroidCodecBackend::stateChanged, this, &VideoPlayer::onDroidState);
    connect(m_droid, &DroidCodecBackend::positionChanged, this, [this] {
        if (m_mode != Hardware || m_droid->position() == m_position)
            return;
        m_position = m_droid->position();
        emit positionChanged();
    });
    connect(m_droid, &DroidCodecBackend::durationChanged, this, [this] {
        if (m_mode != Hardware || m_droid->duration() == m_duration)
            return;
        m_duration = m_droid->duration();
        emit durationChanged();
    });
    connect(m_droid, &DroidCodecBackend::videoInfoChanged, this, [this] {
        if (m_mode != Hardware)
            return;
        const bool side = m_droid->rotation() == 90 || m_droid->rotation() == 270;
        setVideoSize(side ? QSize(m_droid->videoHeight(), m_droid->videoWidth())
                          : QSize(m_droid->videoWidth(), m_droid->videoHeight()));
        layoutSink();
    });
}

QString VideoPlayer::decoder() const
{
    return m_mode == Hardware ? QStringLiteral("hardware") : m_mode == Software ? QStringLiteral("software") : QString();
}

void VideoPlayer::setMode(Mode m)
{
    if (m == m_mode)
        return;
    m_mode = m;
    m_sink->setVisible(m == Hardware);
    update();
    emit decoderChanged();
}

void VideoPlayer::setReady(bool r)
{
    if (r == m_ready)
        return;
    m_ready = r;
    emit readyChanged();
}

void VideoPlayer::setVideoSize(const QSize &s)
{
    if (s == m_videoSize)
        return;
    m_videoSize = s;
    emit videoSizeChanged();
}

void VideoPlayer::geometryChange(const QRectF &now, const QRectF &before)
{
    QQuickItem::geometryChange(now, before);
    layoutSink();
}

// i video della fotocamera girati: la superficie si ruota (larga quanto
// l'elemento è alto) attorno al centro, come faceva RooTheater nel QML
void VideoPlayer::layoutSink()
{
    const int rot = m_mode == Hardware ? m_droid->rotation() : 0;
    const bool side = rot == 90 || rot == 270;
    const qreal w = side ? height() : width(), h = side ? width() : height();
    m_sink->setSize(QSizeF(w, h));
    m_sink->setPosition(QPointF((width() - w) / 2, (height() - h) / 2));
    m_sink->setTransformOrigin(QQuickItem::Center);
    m_sink->setRotation(rot);
}

void VideoPlayer::startHardware()
{
    setMode(Hardware);
    m_resumeMs = -1;
    layoutSink();
}

void VideoPlayer::onDroidState()
{
    if (m_mode != Hardware)
        return;
    switch (m_droid->state()) {
    case DroidCodecBackend::Playing:
        setReady(true);
        setPlaying(true);
        break;
    case DroidCodecBackend::Paused:
        setReady(true);
        setPlaying(false);
        break;
    case DroidCodecBackend::Ended:
        setPlaying(false);
        if (!m_ended) {
            m_ended = true;
            emit endedChanged();
        }
        break;
    case DroidCodecBackend::Error:
        // il decoder del telefono non prende questo file (o si è rotto): si
        // riparte in software da dove si era
        qWarning("RooTree: decoder hardware non disponibile (errore %d), passo a GStreamer", int(m_droid->errorKind()));
        QMetaObject::invokeMethod(this, [this] { fallBackToSoftware(); }, Qt::QueuedConnection);
        break;
    default:
        break;
    }
}

void VideoPlayer::fallBackToSoftware()
{
    if (m_mode != Hardware)
        return;
    const qint64 at = m_position;
    m_droid->stop();
    setMode(Software);
    build();
    if (at > 0)
        m_resumeMs = at;
    play();
}

VideoPlayer::~VideoPlayer()
{
    teardown();
}

void VideoPlayer::setSource(const QString &path)
{
    if (path == m_source)
        return;
    teardown();
    m_source = path;
    emit sourceChanged();
    if (m_source.isEmpty())
        return;
    // prima il decoder del telefono (se droidmedia si accende in questo
    // processo); il file lo apre il backend a play()
    if (DroidCodec::initialize()) {
        startHardware();
    } else {
        setMode(Software);
        build();
    }
}

void VideoPlayer::build()
{
    thumbnailer::initGstreamer();
    setError(QString());
    m_pipeline = gst_element_factory_make("playbin", nullptr);
    if (!m_pipeline) {
        setError(tr("GStreamer: manca playbin"));
        return;
    }
    // i fotogrammi ridotti a stare nello schermo (in verticale: largo quanto il
    // lato corto, alto quanto il lungo), così la conversione in RGBA costa
    // poco; videoscale tiene le proporzioni (provato: 1920×1080 → 1080×608)
    QSize box(1080, 2400);
    if (QScreen *s = QGuiApplication::primaryScreen()) {
        const QSize px = s->size() * s->devicePixelRatio();
        box = QSize(qMin(px.width(), px.height()), qMax(px.width(), px.height()));
    }
    const QString scale = hasElement("videoconvertscale") ? QStringLiteral("videoconvertscale n-threads=4")
                                                          : QStringLiteral("videoscale ! videoconvert n-threads=4");
    // videoflip video-direction=auto: gira i video della fotocamera secondo il tag
    const QString flip = hasElement("videoflip") ? QStringLiteral("videoflip video-direction=auto ! ") : QString();
    const QByteArray desc = QStringLiteral("%4%1 ! video/x-raw,format=RGBA,pixel-aspect-ratio=1/1,width=[1,%2],height=[1,%3] "
                                           "! appsink name=sink max-buffers=2 drop=true")
                                .arg(scale).arg(box.width()).arg(box.height()).arg(flip).toUtf8();
    GError *err = nullptr;
    GstElement *bin = gst_parse_bin_from_description(desc.constData(), TRUE, &err);
    if (!bin) {
        setError(QString::fromUtf8(err ? err->message : "video-sink"));
        if (err)
            g_error_free(err);
        gst_object_unref(m_pipeline);
        m_pipeline = nullptr;
        return;
    }
    GstElement *sink = gst_bin_get_by_name(GST_BIN(bin), "sink");
    GstAppSinkCallbacks cb = {};
    cb.new_sample = reinterpret_cast<GstFlowReturn (*)(GstAppSink *, gpointer)>(&VideoPlayer::onSample);
    gst_app_sink_set_callbacks(GST_APP_SINK(sink), &cb, this, nullptr);
    gst_object_unref(sink);

    // l'audio come un lettore multimediale: PulseAudio di Sailfish lo instrada
    // per ruolo (altoparlante, cuffie, BT) e lo abbassa durante una chiamata
    GstElement *audio = gst_element_factory_make("pulsesink", nullptr);
    if (audio) {
        GstStructure *props = gst_structure_new("props", "media.role", G_TYPE_STRING, "x-maemo",
                                                "application.name", G_TYPE_STRING, "RooTree", nullptr);
        g_object_set(audio, "stream-properties", props, nullptr);
        gst_structure_free(props);
    }
    const QByteArray uri = QUrl::fromLocalFile(m_source).toEncoded();
    g_object_set(m_pipeline, "uri", uri.constData(), "video-sink", bin, nullptr);
    if (audio)
        g_object_set(m_pipeline, "audio-sink", audio, nullptr);
    // niente sottotitoli (flag text = 4): video 1, audio 2, soft volume 16
    g_object_set(m_pipeline, "flags", 1 | 2 | 16, nullptr);

    m_wantPlay = false;
    // in pausa: si vede subito il primo fotogramma
    if (gst_element_set_state(m_pipeline, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE)
        setError(tr("Il video non si apre"));
    m_poll.start();
}

void VideoPlayer::teardown()
{
    m_poll.stop();
    keepScreenOn(false);
    if (m_mode == Hardware)
        m_droid->stop();
    m_resumeMs = -1;
    if (m_pipeline) {
        // NULL aspetta che il thread di GStreamer abbia finito: dopo, onSample non arriva più
        gst_element_set_state(m_pipeline, GST_STATE_NULL);
        gst_object_unref(m_pipeline);
        m_pipeline = nullptr;
    }
    {
        QMutexLocker l(&m_lock);
        m_frame = QImage();
        m_newFrame = true;
    }
    const bool hadReady = m_ready;
    m_ready = false;
    m_wantPlay = false;
    setPlaying(false);
    if (m_ended) {
        m_ended = false;
        emit endedChanged();
    }
    if (m_position) {
        m_position = 0;
        emit positionChanged();
    }
    if (m_duration) {
        m_duration = 0;
        emit durationChanged();
    }
    if (m_videoSize.isValid()) {
        m_videoSize = QSize();
        emit videoSizeChanged();
    }
    if (hadReady)
        emit readyChanged();
    setMode(None);
    update();
}

void VideoPlayer::play()
{
    if (m_mode == Hardware) {
        if (m_droid->state() == DroidCodecBackend::Paused) {
            m_droid->togglePause();
        } else if (m_droid->state() != DroidCodecBackend::Playing && m_droid->state() != DroidCodecBackend::Opening) {
            // fermo o finito: da capo
            if (m_ended) {
                m_ended = false;
                emit endedChanged();
            }
            m_droid->play(QUrl::fromLocalFile(m_source).toString());
        }
        setPlaying(true);
        return;
    }
    if (!m_pipeline && !m_source.isEmpty()) {
        setMode(Software);
        build();
    }
    if (!m_pipeline)
        return;
    if (m_ended) {
        // finito: si ricomincia da capo
        gst_element_seek_simple(m_pipeline, GST_FORMAT_TIME, GstSeekFlags(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT), 0);
        m_ended = false;
        emit endedChanged();
    }
    m_wantPlay = true;
    gst_element_set_state(m_pipeline, GST_STATE_PLAYING);
    setPlaying(true);
}

void VideoPlayer::pause()
{
    if (m_mode == Hardware) {
        m_droid->pause();
        setPlaying(false);
        return;
    }
    m_wantPlay = false;
    if (m_pipeline)
        gst_element_set_state(m_pipeline, GST_STATE_PAUSED);
    setPlaying(false);
}

void VideoPlayer::seek(qint64 ms, bool accurate)
{
    if (m_mode == Hardware) {
        // un salto riavvia il decoder (RooTheater: svuotarlo vivo lo blocca):
        // mentre si trascina la barra si sposta solo l'ora, al rilascio si salta
        if (accurate) {
            if (m_ended) {
                m_ended = false;
                emit endedChanged();
                m_droid->play(QUrl::fromLocalFile(m_source).toString());
            }
            m_droid->seek(ms);
        }
        m_position = qMax<qint64>(0, ms);
        emit positionChanged();
        return;
    }
    if (!m_pipeline)
        return;
    const GstSeekFlags flags = GstSeekFlags(GST_SEEK_FLAG_FLUSH | (accurate ? GST_SEEK_FLAG_ACCURATE
                                                                            : (GST_SEEK_FLAG_KEY_UNIT | GST_SEEK_FLAG_SNAP_NEAREST)));
    gst_element_seek_simple(m_pipeline, GST_FORMAT_TIME, flags, qMax<qint64>(0, ms) * GST_MSECOND);
    if (m_ended) {
        m_ended = false;
        emit endedChanged();
    }
    m_position = qMax<qint64>(0, ms);
    emit positionChanged();
}

void VideoPlayer::stop()
{
    teardown();
}

void VideoPlayer::setPlaying(bool p)
{
    if (p == m_playing)
        return;
    m_playing = p;
    keepScreenOn(p);
    emit playingChanged();
}

void VideoPlayer::setError(const QString &e)
{
    if (e == m_error)
        return;
    m_error = e;
    emit errorChanged();
}

void VideoPlayer::keepScreenOn(bool on)
{
    if (on == m_blanking.isActive())
        return;
    if (on) {
        mceCall("req_display_blanking_pause");
        m_blanking.start();
    } else {
        m_blanking.stop();
        mceCall("req_display_cancel_blanking_pause");
    }
}

// il bus letto a giro (niente main loop di GLib da agganciare): fine, errori,
// durata, e la posizione mentre suona
void VideoPlayer::poll()
{
    if (!m_pipeline)
        return;
    GstBus *bus = gst_element_get_bus(m_pipeline);
    while (GstMessage *msg = gst_bus_pop(bus)) {
        switch (GST_MESSAGE_TYPE(msg)) {
        case GST_MESSAGE_EOS:
            m_wantPlay = false;
            gst_element_set_state(m_pipeline, GST_STATE_PAUSED);
            setPlaying(false);
            m_ended = true;
            emit endedChanged();
            if (m_duration && m_position != m_duration) {
                m_position = m_duration;
                emit positionChanged();
            }
            break;
        case GST_MESSAGE_ERROR: {
            GError *err = nullptr;
            gst_message_parse_error(msg, &err, nullptr);
            setError(QString::fromUtf8(err ? err->message : "?"));
            if (err)
                g_error_free(err);
            m_wantPlay = false;
            gst_element_set_state(m_pipeline, GST_STATE_PAUSED);
            setPlaying(false);
            break;
        }
        case GST_MESSAGE_ASYNC_DONE:
        case GST_MESSAGE_DURATION_CHANGED: {
            gint64 d = 0;
            if (gst_element_query_duration(m_pipeline, GST_FORMAT_TIME, &d) && d > 0 && d / GST_MSECOND != m_duration) {
                m_duration = d / GST_MSECOND;
                emit durationChanged();
            }
            if (!m_ready && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ASYNC_DONE) {
                m_ready = true;
                emit readyChanged();
                // ripiego dal decoder hardware: si riprende da dove si era
                if (m_resumeMs > 0) {
                    gst_element_seek_simple(m_pipeline, GST_FORMAT_TIME,
                                            GstSeekFlags(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT), m_resumeMs * GST_MSECOND);
                    m_resumeMs = -1;
                }
            }
            break;
        }
        default:
            break;
        }
        gst_message_unref(msg);
    }
    gst_object_unref(bus);
    if (m_playing) {
        gint64 p = 0;
        if (gst_element_query_position(m_pipeline, GST_FORMAT_TIME, &p) && p >= 0 && p / GST_MSECOND != m_position) {
            m_position = p / GST_MSECOND;
            emit positionChanged();
        }
    }
    // la misura del video, dal primo fotogramma
    QSize s;
    {
        QMutexLocker l(&m_lock);
        s = m_frame.size();
    }
    if (s.isValid() && s != m_videoSize) {
        m_videoSize = s;
        emit videoSizeChanged();
    }
}

// dal thread di GStreamer: si copia il fotogramma e si chiede di ridisegnare
int VideoPlayer::onSample(GstAppSink *sink, void *data)
{
    auto *self = static_cast<VideoPlayer *>(data);
    GstSample *sample = gst_app_sink_pull_sample(sink);
    if (!sample)
        return GST_FLOW_OK;
    GstVideoInfo info;
    GstMapInfo map;
    GstBuffer *buf = gst_sample_get_buffer(sample);
    if (gst_video_info_from_caps(&info, gst_sample_get_caps(sample)) && gst_buffer_map(buf, &map, GST_MAP_READ)) {
        QImage img(map.data, GST_VIDEO_INFO_WIDTH(&info), GST_VIDEO_INFO_HEIGHT(&info),
                   GST_VIDEO_INFO_PLANE_STRIDE(&info, 0), QImage::Format_RGBA8888);
        QImage copy = img.copy();
        gst_buffer_unmap(buf, &map);
        {
            QMutexLocker l(&self->m_lock);
            self->m_frame = std::move(copy);
            self->m_newFrame = true;
        }
        QMetaObject::invokeMethod(self, "update", Qt::QueuedConnection);
    }
    gst_sample_unref(sample);
    return GST_FLOW_OK;
}

// la texture la tiene il nodo e la cancella lui (anche quando il grafo della
// scena butta il nodo, chiudendo il visore): niente doppie cancellazioni né perdite
namespace {
struct FrameNode : QSGNode
{
    QSGImageNode *image = nullptr;
    QSGTexture *texture = nullptr;
    ~FrameNode() override { delete texture; }
};
}

QSGNode *VideoPlayer::updatePaintNode(QSGNode *old, UpdatePaintNodeData *)
{
    if (m_mode != Software) {   // in hardware disegna la superficie figlia
        delete old;
        return nullptr;
    }
    auto *node = static_cast<FrameNode *>(old);
    QImage frame;
    bool fresh = false;
    {
        QMutexLocker l(&m_lock);
        frame = m_frame;
        fresh = m_newFrame;
        m_newFrame = false;
    }
    if (frame.isNull() || width() <= 0 || height() <= 0) {
        delete node;
        return nullptr;
    }
    if (!node) {
        node = new FrameNode;
        node->image = window()->createImageNode();
        node->image->setFiltering(QSGTexture::Linear);
        node->image->setOwnsTexture(false);
        node->appendChildNode(node->image);
        fresh = true;
    }
    if (fresh) {
        QSGTexture *t = window()->createTextureFromImage(frame);
        node->image->setTexture(t);
        delete node->texture;
        node->texture = t;
    }
    // dentro l'elemento, con le proporzioni del video
    const QSizeF fit = QSizeF(frame.size()).scaled(size(), Qt::KeepAspectRatio);
    node->image->setRect(QRectF(QPointF((width() - fit.width()) / 2, (height() - fit.height()) / 2), fit));
    return node;
}
