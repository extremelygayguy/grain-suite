// Tile Studio main window: poster viewport (center) with sheet overlay,
// layout / screen / grain controls (left), toolbar, and the studio
// status-pill preview protocol: instant continuous-tone draft while
// editing, pixel-exact screened preflight on demand.
#pragma once
#include <QImage>
#include <QMainWindow>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

#include "screen/screen.h"
#include "tile/layout.h"

class QComboBox;
class QCheckBox;
class QDoubleSpinBox;
class QLabel;
class QProgressBar;
class QSpinBox;
class QStackedWidget;
class QTimer;
class QVBoxLayout;

namespace grain {

class PosterViewport;

class TileWindow : public QMainWindow {
    Q_OBJECT
public:
    TileWindow();
    ~TileWindow() override;

    bool openImagePath(const QString& path);
    // Programmatic pipeline (also used by the --export-pdf self-test).
    void renderPreflight();
    bool exportPdfTo(const QString& path);

signals:
    // Emitted when a preflight render lands (ok) or fails.
    void preflightFinished(bool ok);

protected:
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dropEvent(QDropEvent* e) override;

private:
    // --- UI construction ---
    QWidget* buildControls();
    void rebuildModeFields();

    // --- actions ---
    void openImage();
    void loadPreset();
    void clearPreset();
    void exportPdf();

    // --- model ---
    void specChanged();      // any layout/screen parameter edited
    void resolveLayout();
    void schedulePreview();
    void updatePreview();    // regenerate the viewport image for the view
    QImage draftView() const;
    QImage exactView() const;

    enum class Light { Green, Amber, Red };
    void setLight(Light l, const QString& text);

    // --- state ---
    QString imagePath_;
    int64_t srcW_ = 0, srcH_ = 0;
    QImage thumb_; // grayscale draft source, ~1600 px long side

    tile::PosterSpec spec_;
    screen::ScreenParams sp_;
    bool grayMode_ = false;

    QString presetPath_;
    std::string presetText_; // empty = no grain stack

    bool layoutValid_ = false;
    tile::PosterLayout lo_;

    // Render result: the screened poster plane (or gray plane), tagged
    // with the parameter revision it was rendered from.
    std::shared_ptr<screen::BitPlane> bits_;
    std::shared_ptr<std::vector<uint8_t>> gray8_;
    bool resultGray_ = false;
    uint64_t paramRev_ = 1, resultRev_ = 0;
    bool resultCurrent() const {
        return resultRev_ == paramRev_ && (bits_ || gray8_);
    }
    bool rendering_ = false;
    bool pendingExport_ = false;

    // --- widgets ---
    PosterViewport* viewport_ = nullptr;
    QLabel* statusInfo_ = nullptr;
    QProgressBar* progress_ = nullptr;
    QTimer* debounce_ = nullptr;
    QComboBox* zoomBox_ = nullptr;
    QLabel* presetLabel_ = nullptr;
    QStackedWidget* modeStack_ = nullptr;
    QComboBox* paperBox_ = nullptr;
    QDoubleSpinBox* paperW_ = nullptr;
    QDoubleSpinBox* paperH_ = nullptr;
    QWidget* lpiRow_ = nullptr;
    QWidget* angleRow_ = nullptr;
    QWidget* thresholdRow_ = nullptr;
};

} // namespace grain
