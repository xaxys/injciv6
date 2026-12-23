#include <QApplication>
#include <functional>

#include "config_ipc.h"
#include "i18n.h"
#include "mainwindow.h"

int main(int argc, char *argv[]) {
    QApplication app(argc, argv);
    app.setApplicationName("injciv6-linux-gui");
    app.setApplicationDisplayName("injciv6");
    app.setApplicationVersion("0.4.0");
    app.setOrganizationName("injciv6");
    app.setDesktopFileName("injciv6-linux-gui");

    icv6_linux::AppSettings initSettings = icv6_linux::loadAppSettings();
    icv6_linux::installAppLanguage(initSettings.language);

    std::function<void(const QRect &, int, int)> spawnWindow;
    spawnWindow = [&](const QRect &geom, int page, int toolsTab) {
        auto *win = new icv6_linux::MainWindow(page, toolsTab);
        win->setAttribute(Qt::WA_DeleteOnClose, true);
        if (geom.isValid()) win->setGeometry(geom);
        QObject::connect(win, &icv6_linux::MainWindow::languageReloadRequested, &app,
                         [&spawnWindow, win](const QString &lang, const QRect &g, int p, int tt) {
                             icv6_linux::installAppLanguage(lang);
                             spawnWindow(g, p, tt);
                             win->close();
                         });
        win->show();
    };

    spawnWindow(QRect(), -1, -1);
    return app.exec();
}
