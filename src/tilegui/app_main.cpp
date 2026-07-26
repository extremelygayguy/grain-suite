#include <QApplication>
#include <QFileInfo>
#include <QFileOpenEvent>
#include <QStringList>

#include "gui/style_kit.h"
#include "tilegui/tile_window.h"

namespace {

// macOS delivers Finder/Dock opens (double-click, drag onto the Dock
// icon) as QFileOpenEvent, not argv. Events can arrive before the window
// exists, so they queue until a window is attached.
class TileApplication : public QApplication {
public:
    using QApplication::QApplication;

    void attach(grain::TileWindow* win) {
        win_ = win;
        for (const QString& p : pending_) deliver(p);
        pending_.clear();
    }

protected:
    bool event(QEvent* e) override {
        if (e->type() == QEvent::FileOpen) {
            const QString path = static_cast<QFileOpenEvent*>(e)->file();
            if (!path.isEmpty()) {
                if (win_)
                    deliver(path);
                else
                    pending_ << path;
            }
            return true;
        }
        return QApplication::event(e);
    }

private:
    void deliver(const QString& path) {
        if (QFileInfo(path).suffix().toLower() == QStringLiteral("json"))
            win_->loadLayoutPresetFile(path);
        else
            win_->openImagePath(path);
        win_->raise();
        win_->activateWindow();
    }

    grain::TileWindow* win_ = nullptr;
    QStringList pending_;
};

} // namespace

int main(int argc, char** argv) {
    TileApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("Laser Raster Engine"));
    QApplication::setOrganizationName(QStringLiteral("GrainTextureGenerator"));
    QApplication::setOrganizationDomain(QStringLiteral("graintexturegenerator"));

    grain::applyStudioTheme(app);

    // Self-test hooks (also handy from scripts):
    //   TileStudio <images…> --export-pdf <out.pdf>  render current + export
    //   TileStudio <images…> --export-all <dir>      batch export all jobs
    //   TileStudio <images…> --render                preflight, stay open
    //   TileStudio --calibrate-target <out.pdf>      build the calibration
    //                                               wizard and write its
    //                                               round-1 target sheet
    QStringList imageArgs;
    QString exportArg, exportAllArg, calTargetArg;
    bool renderArg = false;
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (a == QStringLiteral("--export-pdf") && i + 1 < argc)
            exportArg = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--export-all") && i + 1 < argc)
            exportAllArg = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--calibrate-target") && i + 1 < argc)
            calTargetArg = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--render"))
            renderArg = true;
        else
            imageArgs << a;
    }

    grain::TileWindow win;
    win.show();
    for (const QString& p : imageArgs) win.openImagePath(p);
    if (imageArgs.isEmpty() && exportArg.isEmpty() && exportAllArg.isEmpty() &&
        calTargetArg.isEmpty())
        win.restoreSession(); // reopen last session's images
    app.attach(&win);         // deliver queued Finder/Dock opens

    // The calibration sheet needs no image open — it IS the artwork — so this
    // hook is synchronous and exits without entering the event loop.
    if (!calTargetArg.isEmpty())
        return win.writeCalibrationTargetTo(calTargetArg) ? 0 : 1;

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
