#include "pdf.h"

#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QRunnable>
#include <QUrl>
#include <QVariantList>

#include <memory>

#include <poppler/cpp/poppler-document.h>
#include <poppler/cpp/poppler-page-renderer.h>
#include <poppler/cpp/poppler-page.h>

namespace {

// Il documento aperto per ultimo, tenuto fra una pagina e l'altra: riaprirlo a
// ogni pagina vorrebbe dire rileggere l'indice del file ogni volta. Si usa solo
// dal thread del fornitore (uno) e dal thread dell'interfaccia (info), sotto
// il lucchetto.
QMutex docLock;
std::unique_ptr<poppler::document> doc;
QString docPath;
qint64 docStamp = 0;

// col lucchetto preso
poppler::document *open(const QString &path)
{
    const QFileInfo fi(path);
    const qint64 stamp = fi.lastModified().toMSecsSinceEpoch() ^ fi.size();
    if (doc && docPath == path && docStamp == stamp)
        return doc.get();
    doc.reset(poppler::document::load_from_file(QFile::encodeName(path).toStdString()));
    docPath = path;
    docStamp = stamp;
    return doc.get();
}

class PageJob : public QObject, public QRunnable
{
    Q_OBJECT
public:
    PageJob(const QString &path, int page, int width) : m_path(path), m_page(page), m_width(width) {}
    void run() override
    {
        QImage out;
        {
            QMutexLocker l(&docLock);
            poppler::document *d = open(m_path);
            if (d && !d->is_locked() && m_page >= 0 && m_page < d->pages()) {
                std::unique_ptr<poppler::page> p(d->create_page(m_page));
                if (p) {
                    const poppler::rectf r = p->page_rect();
                    const double rotated = (p->orientation() == poppler::page::landscape
                                            || p->orientation() == poppler::page::seascape) ? r.height() : r.width();
                    if (rotated > 0) {
                        const double dpi = 72.0 * m_width / rotated;
                        poppler::page_renderer pr;
                        pr.set_render_hints(poppler::page_renderer::antialiasing
                                            | poppler::page_renderer::text_antialiasing
                                            | poppler::page_renderer::text_hinting);
                        // la carta è bianca anche dove il PDF non dice niente
                        pr.set_paper_color(0xffffffff);
                        const poppler::image img = pr.render_page(p.get(), dpi, dpi);
                        if (img.is_valid())
                            out = QImage(reinterpret_cast<const uchar *>(img.const_data()), img.width(), img.height(),
                                         img.bytes_per_row(), QImage::Format_ARGB32).copy();
                    }
                }
            }
        }
        emit done(out);
    }
signals:
    void done(const QImage &image);

private:
    QString m_path;
    int m_page;
    int m_width;
};

class PageResponse : public QQuickImageResponse
{
public:
    PageResponse(const QString &path, int page, int width, QThreadPool *pool)
    {
        auto *job = new PageJob(path, page, width);
        connect(job, &PageJob::done, this, [this](const QImage &img) {
            m_image = img;
            emit finished();
        });
        pool->start(job);
    }
    QQuickTextureFactory *textureFactory() const override
    {
        return QQuickTextureFactory::textureFactoryForImage(m_image);
    }
    QString errorString() const override { return m_image.isNull() ? QStringLiteral("pagina non disegnata") : QString(); }

private:
    QImage m_image;
};

} // namespace

QVariantMap Pdf::info(const QString &path) const
{
    QVariantMap m;
    QMutexLocker l(&docLock);
    poppler::document *d = open(path);
    if (!d) {
        m.insert(QStringLiteral("error"), tr("Il PDF non si apre (file rovinato o non è un PDF)"));
        return m;
    }
    if (d->is_locked()) {
        m.insert(QStringLiteral("locked"), true);
        return m;
    }
    QVariantList sizes;
    const int n = d->pages();
    for (int i = 0; i < n; ++i) {
        std::unique_ptr<poppler::page> p(d->create_page(i));
        double w = 595, h = 842;   // A4, se la pagina non si legge
        if (p) {
            const poppler::rectf r = p->page_rect();
            const bool side = p->orientation() == poppler::page::landscape || p->orientation() == poppler::page::seascape;
            w = side ? r.height() : r.width();
            h = side ? r.width() : r.height();
        }
        sizes.append(QVariantMap{ { QStringLiteral("w"), w }, { QStringLiteral("h"), h } });
    }
    m.insert(QStringLiteral("pages"), n);
    m.insert(QStringLiteral("sizes"), sizes);
    return m;
}

PdfPageProvider::PdfPageProvider()
{
    m_pool.setMaxThreadCount(1);
}

// id = <percorso con encodeURIComponent>#<pagina>
QQuickImageResponse *PdfPageProvider::requestImageResponse(const QString &id, const QSize &requestedSize)
{
    const int hash = id.lastIndexOf(QLatin1Char('#'));
    const QString path = QUrl::fromPercentEncoding(id.left(hash).toUtf8());
    const int page = id.mid(hash + 1).toInt();
    // niente larghezze folli: oltre 3000 px una pagina pesa decine di MB
    const int width = qBound(64, requestedSize.width() > 0 ? requestedSize.width() : 1080, 3000);
    return new PageResponse(path, page, width, &m_pool);
}

#include "pdf.moc"
