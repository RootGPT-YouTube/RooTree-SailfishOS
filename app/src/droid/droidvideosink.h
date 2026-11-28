#pragma once

#include <QMutex>
#include <QQuickItem>
#include <memory>
#include <vector>

struct _DroidMediaBuffer;

// La superficie video «senza copie» del decoder hardware, presa da RooTheater
// (src/media/DroidVideoSink, Qt5) e rifatta per Qt 6 (RooTree 0.9.9, 28/11/2026).
//
// Come in RooTheater: il decoder (droidmedia) consegna buffer gralloc; ognuno
// diventa un'EGLImage legata a una texture GL_TEXTURE_EXTERNAL_OES, che il
// driver legge già in RGB (YUV e piastrelle li sistema lui). Nessun pixel passa
// dalla CPU. Cambia solo il modo di disegnare: in Qt 6 il grafo della scena va
// per RHI e un QSGMaterial con uno shader samplerExternalOES non si può più
// scrivere a mano; un QSGRenderNode invece riceve il contesto OpenGL e disegna
// da sé, con lo stesso shader di RooTheater.
//
// Lo stato (buffer in attesa, buffer e immagine in vista, immagini e buffer da
// buttare) sta in un SinkState condiviso col nodo: il nodo vive sul thread di
// disegno e può sopravvivere all'elemento.
class DroidVideoSink : public QQuickItem
{
    Q_OBJECT
public:
    explicit DroidVideoSink(QQuickItem *parent = nullptr);
    ~DroidVideoSink() override;

    // Dal thread di presentazione del decoder: il buffer passa alla superficie,
    // che lo restituisce al decoder quando arriva il successivo (o al reset).
    void presentBuffer(_DroidMediaBuffer *buffer);

    // Restituisce i buffer tenuti; clearPicture=false lascia in vista l'ultimo
    // fotogramma (un salto riavvia il decoder sotto: senza, lampeggerebbe nero).
    void reset(bool clearPicture = true);

    // I riferimenti del backend ai buffer di un decoder chiuso: si buttano
    // (droid_media_buffer_destroy) solo dopo le EGLImage che li usano ancora.
    void retireBuffers(const std::vector<_DroidMediaBuffer *> &buffers);

    struct SinkState;

protected:
    QSGNode *updatePaintNode(QSGNode *old, UpdatePaintNodeData *) override;

private slots:
    void requestUpdate() { update(); }

private:
    std::shared_ptr<SinkState> m_state;
};
