#include <QApplication>
#include "mainwindow.h"

int main(int argc, char *argv[]) {
    QApplication app(argc, argv);
    app.setApplicationName("injciv6-linux-gui");
    app.setApplicationDisplayName("injciv6 (Linux Native)");
    app.setApplicationVersion("0.4.0");
    app.setOrganizationName("injciv6");
    app.setDesktopFileName("injciv6-linux-gui");

    icv6_linux::MainWindow win;
    win.show();
    return app.exec();
}
