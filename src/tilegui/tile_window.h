// Tile Studio main window: multiple images open as jobs (document tabs),
// each with its own layout / color / tone / screen settings; poster
// viewport with sheet overlay (center), state-driven controls (left,
// rebuilt on tab switch), layout presets as JSON, batch PDF export, and
// the studio status-pill preview protocol: instant continuous-tone draft
// while editing, pixel-exact screened preflight on demand.
#pragma once
#include <QImage>
#include <QMainWindow>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "io/image_io.h"
#include "screen/gray_space.h"
#include "screen/screen.h"
#include "screen/tone.h"
#include "tile/layout.h"

class QComboBox;
class QCheckBox;
class QDoubleSpinBox;
class QFormLayout;
class QLabel;
class QProgressBar;
class QScrollArea;
class QSpinBox;
class QStackedWidget;
class QTabBar;
class QTimer;
class QVBoxLayout;

namespace grain {

class CurveWidget;
class LevelsWidget;
class PosterViewport;

class TileWindow : public QMainWindow {
    Q_OBJECT
public:
    TileWindow();
    ~TileWindow() override;

    bool openImagePath(const QString& path); // opens as a new job
    bool loadLayoutPresetFile(const QString& path);
    // Reopens the images from the previous session (Settings toggle).
    void restoreSession();
    // Programmatic pipeline (also used by the self-test flags).
    void renderPreflight();
    bool exportPdfTo(const QString& path);
    void exportAllPdfsTo(const QString& dir);

signals:
    // Emitted when a preflight render lands (ok) or fails.
    void preflightFinished(bool ok);
    // Emitted when a batch export completes.
    void batchExportFinished(int written, int failed);

protected:
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dropEvent(QDropEvent* e) override;

private:
    // One open image with everything that belongs to it. The window's
    // loose members mirror the CURRENT job while it is edited; stashJob /
    // loadJob copy between the two on tab switches.
    struct Job {
        uint64_t id = 0;
        QString path;
        int64_t srcW = 0, srcH = 0;
        QImage thumb;
        std::shared_ptr<std::vector<uint16_t>> cache; // decoded RAW
        ImageInfo cacheInfo;

        tile::PosterSpec spec;
        screen::ScreenParams sp;
        screen::GraySpace gs;
        screen::ToneParams tone;
        bool grayMode = false;

        bool layoutValid = false;
        tile::PosterLayout lo;

        std::shared_ptr<screen::BitPlane> bits;
        std::shared_ptr<std::vector<uint8_t>> gray8;
        bool resultGray = false;
        uint64_t paramRev = 1, resultRev = 0;
    };

    // --- UI construction ---
    QWidget* buildControls(); // fully state-driven from current members
    void rebuildControls();

    // --- actions ---
    void openImages();
    void exportPdf();
    void exportAllPdfs();
    void printPoster(); // direct submission to a CUPS queue
    void applySettingsToAll();
    void saveLayoutPreset();
    void loadLayoutPreset();

    // --- job management ---
    Job* currentJob();
    Job* jobById(uint64_t id);
    void stashJob();          // members -> jobs_[cur_]
    void loadJob(int index);  // jobs_[index] -> members + UI refresh
    void closeJob(int index);
    void resetToEmpty();
    void saveSession(); // persist open image paths + current tab

    // --- model ---
    void specChanged();      // any layout/screen parameter edited
    void resolveLayout();
    void schedulePreview();
    void updatePreview();    // regenerate the viewport image for the view
    QImage draftView() const;
    QImage exactView() const;
    void computeHistogram();

    enum class Light { Green, Amber, Red };
    void setLight(Light l, const QString& text);

    // --- current-job editing state (mirrors jobs_[cur_]) ---
    QString imagePath_;
    int64_t srcW_ = 0, srcH_ = 0;
    QImage thumb_;
    std::shared_ptr<std::vector<uint16_t>> srcCache_;
    ImageInfo srcCacheInfo_;

    tile::PosterSpec spec_;
    screen::ScreenParams sp_;
    screen::GraySpace gs_;
    screen::ToneParams tone_;
    bool grayMode_ = false;

    bool layoutValid_ = false;
    tile::PosterLayout lo_;

    std::shared_ptr<screen::BitPlane> bits_;
    std::shared_ptr<std::vector<uint8_t>> gray8_;
    bool resultGray_ = false;
    uint64_t paramRev_ = 1, resultRev_ = 0;
    bool resultCurrent() const {
        return resultRev_ == paramRev_ && (bits_ || gray8_);
    }

    std::vector<std::unique_ptr<Job>> jobs_;
    int cur_ = -1;
    uint64_t nextJobId_ = 1;
    uint64_t curJobId_ = 0;

    // Display unit for physical dimensions (index into the unit table in
    // tile_window.cpp; engine stays mm). Persisted app-wide in QSettings.
    int unit_ = 0;

    bool rendering_ = false;
    bool exporting_ = false;  // batch export in flight
    bool pendingExport_ = false;
    bool pendingPrint_ = false;
    bool loadingJob_ = false; // suppress specChanged during loadJob
    // Live preflight: the exact screened render re-runs automatically
    // (debounced) after every change; Space toggles it off.
    bool autoPreflight_ = true;

    // --- widgets ---
    PosterViewport* viewport_ = nullptr;
    QTabBar* docTabs_ = nullptr;
    QScrollArea* controlScroll_ = nullptr;
    QLabel* statusInfo_ = nullptr;
    QProgressBar* progress_ = nullptr;
    QTimer* debounce_ = nullptr;
    QTimer* renderDebounce_ = nullptr;
    QComboBox* zoomBox_ = nullptr;
    QStackedWidget* modeStack_ = nullptr;
    QComboBox* paperBox_ = nullptr;
    QDoubleSpinBox* paperW_ = nullptr;
    QDoubleSpinBox* paperH_ = nullptr;
    QFormLayout* screenForm_ = nullptr;
    QWidget* lpiRow_ = nullptr;
    QWidget* angleRow_ = nullptr;
    QWidget* thresholdRow_ = nullptr;
    QWidget* dotRow_ = nullptr;
    LevelsWidget* levels_ = nullptr;
    CurveWidget* curve_ = nullptr;
};

} // namespace grain
