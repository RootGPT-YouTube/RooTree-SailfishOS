#pragma once

#include <QImage>
#include <QMutex>
#include <QQuickItem>
#include <QTimer>

typedef struct _GstElement GstElement;
typedef struct _GstAppSink GstAppSink;
class DroidCodecBackend;
class DroidVideoSink;

// Il lettore video di RooTree (0.9.9, richiesta dell'utente del 28/11). Due motori:
//  - hardware, preso da RooTheater (app/src/droid/): ffmpeg legge il file, il
//    decoder del telefono (droidmedia) decodifica, il fotogramma si disegna
//    senza copie (DroidVideoSink), l'audio va a PulseAudio sincronizzato;
//  - software, di ripiego (il file ha un codec che il decoder del telefono non
//    prende, o il decoder si rompe): GStreamer di sistema, playbin che riduce i
//    fotogrammi alla misura dello schermo e li passa in RGBA a un appsink.
// Si prova sempre prima l'hardware; il ripiego è automatico e riparte da dove
// si era. Mentre suona, lo schermo non si spegne (MCE, come i lettori di Sailfish).
class VideoPlayer : public QQuickItem
{
    Q_OBJECT
    Q_PROPERTY(QString source READ source WRITE setSource NOTIFY sourceChanged)
    Q_PROPERTY(bool playing READ playing NOTIFY playingChanged)
    Q_PROPERTY(bool ended READ ended NOTIFY endedChanged)
    Q_PROPERTY(qint64 position READ position NOTIFY positionChanged)
    Q_PROPERTY(qint64 duration READ duration NOTIFY durationChanged)
    Q_PROPERTY(QSize videoSize READ videoSize NOTIFY videoSizeChanged)
    Q_PROPERTY(bool hasVideo READ hasVideo NOTIFY videoSizeChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)
    Q_PROPERTY(bool ready READ ready NOTIFY readyChanged)
    // "hardware", "software" o "" (niente aperto)
    Q_PROPERTY(QString decoder READ decoder NOTIFY decoderChanged)

public:
    explicit VideoPlayer(QQuickItem *parent = nullptr);
    ~VideoPlayer() override;

    QString source() const { return m_source; }
    void setSource(const QString &path);
    bool playing() const { return m_playing; }
    bool ended() const { return m_ended; }
    qint64 position() const { return m_position; }
    qint64 duration() const { return m_duration; }
    QSize videoSize() const { return m_videoSize; }
    bool hasVideo() const { return m_videoSize.isValid(); }
    QString error() const { return m_error; }
    bool ready() const { return m_ready; }
    QString decoder() const;

    Q_INVOKABLE void play();
    Q_INVOKABLE void pause();
    // in millisecondi; `accurate` = proprio lì (più lento), altrimenti il
    // fotogramma chiave più vicino (mentre si trascina la barra)
    Q_INVOKABLE void seek(qint64 ms, bool accurate = true);
    // ferma tutto e libera il file (chiudendo il visore, o prima di eliminarlo)
    Q_INVOKABLE void stop();

signals:
    void sourceChanged();
    void playingChanged();
    void endedChanged();
    void positionChanged();
    void durationChanged();
    void videoSizeChanged();
    void errorChanged();
    void readyChanged();
    void decoderChanged();

protected:
    QSGNode *updatePaintNode(QSGNode *old, UpdatePaintNodeData *) override;
    void geometryChange(const QRectF &now, const QRectF &before) override;

private:
    enum Mode { None, Hardware, Software };
    void setMode(Mode m);
    void startHardware();
    void onDroidState();
    void fallBackToSoftware();
    void layoutSink();
    void setReady(bool r);
    void setVideoSize(const QSize &s);
    void build();
    void teardown();
    void poll();
    void setPlaying(bool p);
    void setError(const QString &e);
    void keepScreenOn(bool on);
    static int onSample(GstAppSink *sink, void *self);

    QString m_source;
    Mode m_mode = None;
    DroidCodecBackend *m_droid = nullptr;
    DroidVideoSink *m_sink = nullptr;
    qint64 m_resumeMs = -1;     // ripiego in software: da dove ripartire
    GstElement *m_pipeline = nullptr;
    QTimer m_poll;
    QTimer m_blanking;
    bool m_playing = false;
    bool m_ended = false;
    bool m_ready = false;
    bool m_wantPlay = false;
    qint64 m_position = 0;
    qint64 m_duration = 0;
    QSize m_videoSize;
    QString m_error;

    // l'ultimo fotogramma, scritto dal thread di GStreamer
    QMutex m_lock;
    QImage m_frame;
    bool m_newFrame = false;
};
