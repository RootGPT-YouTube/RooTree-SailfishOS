#pragma once

#include <QObject>
#include <QQuickAsyncImageProvider>
#include <QThreadPool>
#include <QVariantMap>

// Il lettore PDF di RooTree (0.9.9, richiesta dell'utente del 28/11: i PDF si
// aprivano in un'app esterna). poppler-cpp di sistema, lo stesso delle
// anteprime e di Documenti di Sailfish.
//
// Pdf (singleton QML): le informazioni del documento, per disporre le pagine
// prima di disegnarle (numero e misure in punti).
// PdfPageProvider: «image://pdfpage/<percorso>#<pagina>», una pagina disegnata
// alla larghezza chiesta dal QML (sourceSize.width), su un thread a parte.
class Pdf : public QObject
{
    Q_OBJECT
public:
    using QObject::QObject;
    // {pages: n, sizes: [{w, h}…] in punti, locked: bool, error: "…"}
    Q_INVOKABLE QVariantMap info(const QString &path) const;
};

class PdfPageProvider : public QQuickAsyncImageProvider
{
public:
    PdfPageProvider();
    QQuickImageResponse *requestImageResponse(const QString &id, const QSize &requestedSize) override;

private:
    // una pagina alla volta: poppler::document non regge due thread insieme, e
    // così il documento aperto si tiene fra una pagina e l'altra (pdf.cpp)
    QThreadPool m_pool;
};
