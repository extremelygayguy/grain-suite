#include <QApplication>
#include <QFileInfo>
#include <QFileOpenEvent>
#include <QStringList>

#include "gui/main_window.h"
#include "gui/style_kit.h"

namespace {

// macOS delivers Finder/Dock opens (double-click, drag onto the Dock icon)
// as QFileOpenEvent, not argv. Events can arrive before the window exists,
// so they queue until a window is attached.
class GrainApplication : public QApplication {
public:
    using QApplication::QApplication;

    void attach(grain::MainWindow* win) {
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
            win_->loadPresetPath(path);
        else
            win_->openImagePath(path);
        win_->raise();
        win_->activateWindow();
    }

    grain::MainWindow* win_ = nullptr;
    QStringList pending_;
};

} // namespace

int main(int argc, char** argv) {
    GrainApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("Grain Studio"));
    QApplication::setOrganizationName(QStringLiteral("GrainTextureGenerator"));
    QApplication::setOrganizationDomain(QStringLiteral("graintexturegenerator"));

    grain::applyStudioTheme(app);

    grain::MainWindow win;
    win.show();
    if (argc > 1)
        win.openImagePath(QString::fromLocal8Bit(argv[1]));
    else
        win.maybeOpenDefaultImage();
    app.attach(&win); // deliver any queued Finder/Dock opens
    return QApplication::exec();
}
