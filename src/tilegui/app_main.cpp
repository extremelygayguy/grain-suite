#include <QApplication>

#include "gui/style_kit.h"
#include "tilegui/tile_window.h"

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("Tile Studio"));
    QApplication::setOrganizationName(QStringLiteral("GrainTextureGenerator"));
    QApplication::setOrganizationDomain(QStringLiteral("graintexturegenerator"));

    grain::applyStudioTheme(app);

    // Self-test: TileStudio <image> --export-pdf <out.pdf> renders the
    // preflight and exports headlessly, then quits (exit 0 on success).
    QString imageArg, exportArg;
    bool renderArg = false; // --render: kick off the preflight, stay open
    for (int i = 1; i < argc; ++i) {
        if (QString::fromLatin1(argv[i]) == QStringLiteral("--export-pdf") &&
            i + 1 < argc)
            exportArg = QString::fromLocal8Bit(argv[++i]);
        else if (QString::fromLatin1(argv[i]) == QStringLiteral("--render"))
            renderArg = true;
        else
            imageArg = QString::fromLocal8Bit(argv[i]);
    }

    grain::TileWindow win;
    win.show();
    if (!imageArg.isEmpty()) win.openImagePath(imageArg);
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
    if (renderArg) win.renderPreflight();
    return QApplication::exec();
}
