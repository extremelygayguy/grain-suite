#include <QApplication>
#include <QStringList>

#include "gui/style_kit.h"
#include "tilegui/tile_window.h"

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("Tile Studio"));
    QApplication::setOrganizationName(QStringLiteral("GrainTextureGenerator"));
    QApplication::setOrganizationDomain(QStringLiteral("graintexturegenerator"));

    grain::applyStudioTheme(app);

    // Self-test hooks (also handy from scripts):
    //   TileStudio <images…> --export-pdf <out.pdf>  render current + export
    //   TileStudio <images…> --export-all <dir>      batch export all jobs
    //   TileStudio <images…> --render                preflight, stay open
    QStringList imageArgs;
    QString exportArg, exportAllArg;
    bool renderArg = false;
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (a == QStringLiteral("--export-pdf") && i + 1 < argc)
            exportArg = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--export-all") && i + 1 < argc)
            exportAllArg = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--render"))
            renderArg = true;
        else
            imageArgs << a;
    }

    grain::TileWindow win;
    win.show();
    for (const QString& p : imageArgs) win.openImagePath(p);
    if (imageArgs.isEmpty() && exportArg.isEmpty() && exportAllArg.isEmpty())
        win.restoreSession(); // reopen last session's images

    if (!exportArg.isEmpty()) {
        int result = 1;
        QObject::connect(&win, &grain::TileWindow::preflightFinished, &win,
                         [&](bool ok) {
                             result = ok && win.exportPdfTo(exportArg) ? 0 : 1;
                             QApplication::exit(result);
                         });
        win.renderPreflight();
        return QApplication::exec();
    }
    if (!exportAllArg.isEmpty()) {
        QObject::connect(&win, &grain::TileWindow::batchExportFinished, &win,
                         [&](int written, int failed) {
                             QApplication::exit(
                                 written > 0 && failed == 0 ? 0 : 1);
                         });
        win.exportAllPdfsTo(exportAllArg);
        return QApplication::exec();
    }
    if (renderArg) win.renderPreflight();
    return QApplication::exec();
}
