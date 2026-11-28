#include <QDir>
#include <csignal>
#include <execinfo.h>
#include <unistd.h>
#include <QFont>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickWindow>
#include <QUrl>

#include "filesystem.h"
#include "foldermodel.h"
#include "jobmanager.h"
#include "opener.h"
#include "remotes.h"
#include "searchmodel.h"
#include "syncs.h"
#include "thumbnailer.h"
#include "videoplayer.h"

namespace {
// Un crash (SIGBUS, SIGSEGV…) lascia nel registro la pila delle chiamate: sul
// telefono i core dump non arrivano (la cartella è di root), e senza non si
// saprebbe in che libreria è successo. Solo funzioni sicure nei gestori di segnale.
void crashed(int sig)
{
    static const char head[] = "harbour-rootree: crash, segnale ";
    char num[4] = { char('0' + sig / 10 % 10), char('0' + sig % 10), '\n', 0 };
    ssize_t r = write(2, head, sizeof(head) - 1);
    r = write(2, num, 3);
    (void)r;
    void *frames[48];
    backtrace_symbols_fd(frames, backtrace(frames, 48), 2);
    signal(sig, SIG_DFL);
    raise(sig);
}
}

int main(int argc, char *argv[])
{
    // pronta prima: backtrace() carica libgcc_s alla prima chiamata, non nel gestore
    { void *f[2]; backtrace(f, 2); }
    for (int sig : { SIGBUS, SIGSEGV, SIGILL, SIGFPE, SIGABRT })
        signal(sig, crashed);
    // l'audio dei video (lettore hardware, PulseAudio): ruolo di lettore
    // multimediale, così il volume del telefono lo comanda e Sailfish lo
    // instrada e lo abbassa nelle chiamate (pa_simple non ha un proplist suo)
    if (qEnvironmentVariableIsEmpty("PULSE_PROP"))
        qputenv("PULSE_PROP", "media.role=x-maemo");
    // il lettore hardware disegna con OpenGL (QSGRenderNode con EGLImage)
    QQuickWindow::setGraphicsApi(QSGRendererInterface::OpenGL);
    QGuiApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("com.github.RootGPT_YouTube"));
    app.setApplicationName(QStringLiteral("rootree"));
    app.setDesktopFileName(QStringLiteral("harbour-rootree"));

    // il font di RooTundra (Rajdhani, OFL) per tutta l'app
    const QString fonts = QCoreApplication::applicationDirPath() + QStringLiteral("/qml/fonts/");
    QFontDatabase::addApplicationFont(fonts + QStringLiteral("Rajdhani-Light.ttf"));
    const int id = QFontDatabase::addApplicationFont(fonts + QStringLiteral("Rajdhani-Medium.ttf"));
    if (id >= 0) {
        QFont font(QFontDatabase::applicationFontFamilies(id).value(0));
        font.setWeight(QFont::Medium);
        app.setFont(font);
    }

    qmlRegisterType<FolderModel>("RooTree", 1, 0, "FolderModel");
    qmlRegisterType<SearchModel>("RooTree", 1, 0, "SearchModel");
    qmlRegisterType<VideoPlayer>("RooTree", 1, 0, "VideoPlayer");
    FileSystem fs;
    JobManager jobs;
    qmlRegisterSingletonInstance("RooTree", 1, 0, "Fs", &fs);
    qmlRegisterSingletonInstance("RooTree", 1, 0, "Jobs", &jobs);
    Remotes remotes;
    qmlRegisterSingletonInstance("RooTree", 1, 0, "Remotes", &remotes);
    Syncs syncs(&jobs);
    qmlRegisterSingletonInstance("RooTree", 1, 0, "Syncs", &syncs);
    Opener opener;
    qmlRegisterSingletonInstance("RooTree", 1, 0, "Opener", &opener);

    QQmlApplicationEngine engine;
    engine.addImageProvider(QStringLiteral("thumb"), new ThumbProvider(false));
    engine.addImageProvider(QStringLiteral("picture"), new ThumbProvider(true));
    // come «dolphin <cartella>»: si apre lì, altrimenti nella home
    const QStringList args = app.arguments();
    const QString start = args.size() > 1 && QDir(args.at(1)).exists() ? QDir(args.at(1)).absolutePath()
                                                                        : QDir::homePath();
    engine.rootContext()->setContextProperty(QStringLiteral("startPath"), start);
    // il QML sta in qml/ accanto al binario vero (vedi CMakeLists.txt): non
    // accanto ad argv[0], che il launcher forgia = /usr/bin/harbour-rootree
    const QString qml = QCoreApplication::applicationDirPath() + QStringLiteral("/qml/Main.qml");
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed,
                     &app, [] { QCoreApplication::exit(255); }, Qt::QueuedConnection);
    engine.load(QUrl::fromLocalFile(qml));
    return app.exec();
}
