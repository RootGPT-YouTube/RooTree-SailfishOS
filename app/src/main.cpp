#include <QDir>
#include <csignal>
#include <cstring>
#include <execinfo.h>
#include <fcntl.h>
#include <ucontext.h>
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
#include "pdf.h"

namespace {
// Un crash (SIGBUS, SIGSEGV…) lascia nel registro dove è successo: sul telefono
// i core dump non arrivano (la cartella è di root). backtrace() si ferma al
// segnale quando il codice che è caduto non ha le tabelle di srotolamento
// (le librerie Android via libhybris: visto il 28/11), quindi si scrivono anche
// il PC, l'LR, l'indirizzo che ha fatto cadere e la mappa delle librerie, per
// trovare da soli in quale libreria e a che punto. Solo chiamate sicure qui.
void say(const char *t) { ssize_t r = write(2, t, strlen(t)); (void)r; }
void sayHex(const char *label, unsigned long v)
{
    char b[32];
    int i = 31;
    b[i] = 0;
    do { b[--i] = "0123456789abcdef"[v & 15]; v >>= 4; } while (v && i > 2);
    b[--i] = 'x'; b[--i] = '0';
    say(label); say(b + i); say("\n");
}
void crashed(int sig, siginfo_t *info, void *ctx)
{
    say("harbour-rootree: crash, segnale ");
    char num[4] = { char('0' + sig / 10 % 10), char('0' + sig % 10), '\n', 0 };
    say(num);
    sayHex("  indirizzo: ", (unsigned long)info->si_addr);
#if defined(__aarch64__)
    const ucontext_t *uc = static_cast<const ucontext_t *>(ctx);
    sayHex("  pc: ", uc->uc_mcontext.pc);
    sayHex("  lr: ", uc->uc_mcontext.regs[30]);
#elif defined(__arm__)
    const ucontext_t *uc = static_cast<const ucontext_t *>(ctx);
    sayHex("  pc: ", uc->uc_mcontext.arm_pc);
    sayHex("  lr: ", uc->uc_mcontext.arm_lr);
#else
    (void)ctx;
#endif
    void *frames[48];
    backtrace_symbols_fd(frames, backtrace(frames, 48), 2);
    // le parti eseguibili della mappa: bastano per dire quale libreria
    int fd = open("/proc/self/maps", O_RDONLY);
    if (fd >= 0) {
        char buf[4096], line[512];
        int n, len = 0;
        while ((n = int(read(fd, buf, sizeof buf))) > 0) {
            for (int i = 0; i < n; ++i) {
                if (buf[i] != '\n') {
                    if (len < int(sizeof line) - 2) line[len++] = buf[i];
                    continue;
                }
                line[len] = 0;
                if (strstr(line, " r-xp ")) { say("  map "); say(line); say("\n"); }
                len = 0;
            }
        }
        close(fd);
    }
    signal(sig, SIG_DFL);
    raise(sig);
}
}

int main(int argc, char *argv[])
{
    // pronta prima: backtrace() carica libgcc_s alla prima chiamata, non nel gestore
    { void *f[2]; backtrace(f, 2); }
    struct sigaction sa = {};
    sa.sa_sigaction = crashed;
    sa.sa_flags = SA_SIGINFO;
    for (int sig : { SIGBUS, SIGSEGV, SIGILL, SIGFPE, SIGABRT })
        sigaction(sig, &sa, nullptr);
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
    Pdf pdf;
    qmlRegisterSingletonInstance("RooTree", 1, 0, "Pdf", &pdf);

    QQmlApplicationEngine engine;
    engine.addImageProvider(QStringLiteral("thumb"), new ThumbProvider(false));
    engine.addImageProvider(QStringLiteral("picture"), new ThumbProvider(true));
    // il lettore PDF (0.9.9): le pagine disegnate da poppler
    engine.addImageProvider(QStringLiteral("pdfpage"), new PdfPageProvider);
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
