#include "AppController.h"
#include "MainWindow.h"
#include <QApplication>
#include <QCommandLineParser>
#include <QIcon>
#ifdef _WIN32
#include "VirtualDisplayWindows.h"
#include <windows.h>
#include <timeapi.h>
#endif

int main(int argc, char **argv) {
    QCoreApplication::setApplicationName("DispV");
    QCoreApplication::setApplicationVersion(DISPV_VERSION);
    QGuiApplication::setDesktopFileName("dispv");
    QApplication app(argc, argv);
#ifdef _WIN32
    if (app.arguments().value(1) == "--display-helper") return VirtualDisplayWindows::helperMain(app.arguments().mid(2));
#endif
#ifdef _WIN32
    timeBeginPeriod(1); // default 15 ms sleeps are too coarse above 60 fps
#endif
    Q_INIT_RESOURCE(dispv); // resources in a static library need this
    app.setStyle("Fusion");
    app.setWindowIcon(QIcon(":/dispv/icon.png"));
    QApplication::setQuitOnLastWindowClosed(false); // MainWindow quits explicitly

    QCommandLineParser p;
    p.setApplicationDescription("Use another computer on your network as a second display.");
    p.addHelpOption();
    p.addVersionOption();
    p.addOptions({{"profile", "Keep separate settings under <name>, to run two copies on one computer.", "name"},
                  {"extend", "Use the device at <address> as a second display.", "address[:port]"},
                  {"mirror", "Copy this screen to the device at <address>.", "address[:port]"},
                  {"verbose", "Print connection and video statistics."}});
    p.process(app);

    Settings settings(p.value("profile"));
    AppController controller(settings);
    MainWindow window(controller);
    if (p.isSet("verbose")) {
        QObject::connect(&controller, &AppController::error, [](const QString &e) { qInfo().noquote() << "error:" << e; });
        QObject::connect(&controller, &AppController::statsChanged, [&] {
            for (const auto *l : {&controller.outgoing(), &controller.incoming()}) {
                if (!l->conn) continue;
                const StreamStats &s = l->stats;
                qInfo().noquote() << (l == &controller.outgoing() ? "out" : "in ") << s.size.width() << "x" << s.size.height()
                                  << QString::number(s.fps, 'f', 1) << "fps" << QString::number(s.mbps, 'f', 2) << "Mbps"
                                  << QString::number(s.latencyMs, 'f', 1) << "ms" << s.encoder << (s.udp ? "udp" : "tcp")
                                  << QString::number(s.lossPercent, 'f', 1) << "% resent";
            }
        });
    }
    controller.start();
    window.show();
    for (const QString mode : {"extend", "mirror"}) {
        if (!p.isSet(mode)) continue;
        const QString a = p.value(mode), host = a.section(':', 0, 0);
        const quint16 port = a.contains(':') ? a.section(':', 1).toUShort() : 47801;
        controller.shareTo(host, host, port, mode == "extend" ? Mode::Extend : Mode::Mirror);
        break;
    }
    return app.exec();
}
