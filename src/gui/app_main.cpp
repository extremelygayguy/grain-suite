#include <QApplication>

#include "gui/main_window.h"

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("Grain Studio"));
    QApplication::setOrganizationName(QStringLiteral("GrainTextureGenerator"));
    QApplication::setOrganizationDomain(QStringLiteral("graintexturegenerator"));
    grain::MainWindow win;
    win.show();
    if (argc > 1)
        win.openImagePath(QString::fromLocal8Bit(argv[1]));
    else
        win.maybeOpenDefaultImage();
    return QApplication::exec();
}
