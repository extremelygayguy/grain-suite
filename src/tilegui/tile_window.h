// Tile Studio main window: multiple images open as jobs (document tabs),
// each with its own layout / color / tone / screen settings; poster
// viewport with sheet overlay (center), state-driven controls (left,
// rebuilt on tab switch), layout presets as JSON, batch PDF export, and
// the studio status-pill preview protocol: instant continuous-tone draft
// while editing, pixel-exact screened preflight on demand.
#pragma once
#include <QImage>
#include <QMainWindow>
#include <QPointer>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "io/image_io.h"
#include "io/print_cups.h"
#include "screen/gray_space.h"
#include "screen/printer_profile.h"
#include "screen/screen.h"
#include "screen/tone.h"
#include "tile/layout.h"
#include "tilegui/print_settings_form.h"

class QComboBox;
class QAction;
class QCheckBox;
class QDoubleSpinBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QScrollArea;
class QSpinBox;
class QStackedWidget;
class QTabBar;
class QTimer;
class QVBoxLayout;

namespace grain {

class CalibrationWindow;
class CurveWidget;
class LevelsWidget;
class PosterViewport;

class TileWindow : public QMainWindow {
    Q_OBJECT
    // The calibration wizard is a companion of this window, not a client of
    // it: it drives the same print settings, the same screen parameters and
    // the same CUPS submission. Friendship keeps that coupling explicit and
    // in one place instead of widening the public surface for one caller.
    friend class CalibrationWindow;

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

    // Submit an already-rendered PDF to the selected queue with the OUTPUT
    // panel's options. This is the app's ONLY route to the printer: the
    // poster path and the calibration wizard both go through it, so the
    // media / quality / source / print-scaling contract can never differ
    // between a proof and a calibration sheet. `copies` <= 1 and an empty
    // `pageRanges` send no such option at all. outMsg carries the CUPS job
    // id on success and the error text on failure; it is never shown by
    // this function (the caller owns its own error surface).
    bool submitPdf(const QString& pdfPath, int copies,
                   const QString& pageRanges, bool landscape,
                   double paperWmm, double paperHmm, int dpi,
                   QString& outMsg);

    // The only supported way to create a PrintSettingsForm: it binds the
    // form to THIS window's app-wide print members and QSettings keys, so
    // every instance — OUTPUT panel, wizard setup page, wizard print page —
    // is a view onto one store rather than a copy of it.
    PrintSettingsForm* makePrintSettingsForm(PrintSettingsForm::Mode mode,
                                             QWidget* parent);

    // Self-test hook (app_main --calibrate-target): construct the calibration
    // wizard and write its round-1 target sheet to `path`. The GUI's own
    // sheet-render path is the one part of this feature tile_tests cannot
    // reach, because that binary links no Qt.
    bool writeCalibrationTargetTo(const QString& path);

signals:
    // Emitted when a preflight render lands (ok) or fails.
    void preflightFinished(bool ok);
    // Emitted when a batch export completes.
    void batchExportFinished(int written, int failed);

protected:
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dropEvent(QDropEvent* e) override;

private:
    // A full settings state — the unit of undo/redo and the layout preset.
    struct Snapshot {
        tile::PosterSpec spec;
        screen::ScreenParams sp;
        screen::GraySpace gs;
        screen::ToneParams tone;
        bool grayMode = false;
    };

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

        // Undo/redo, per document (Photoshop-style). Each entry is a full
        // settings snapshot; drags coalesce into one entry via the timer.
        std::vector<Snapshot> undo, redo;
        Snapshot committed;      // last settled state
        bool committedInit = false;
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
    void optimizeLayout(bool compare);
    QAction* optimizeAct_ = nullptr;
    QAction* compareLayoutsAct_ = nullptr;

    // --- output / print settings (app-wide, NOT per-image) ---
    // These persist across image switches and successive prints, so the
    // media/quality/queue you dialled in once stay put — the whole point
    // of a RIP over ad-hoc printing. Backed by QSettings, mirrored here,
    // edited live in the OUTPUT panel (no print-time popup).
    QWidget* buildOutputGroup();  // the OUTPUT panel module
    void loadPrintSettings();     // QSettings -> members (called once)
    void reloadPrintCaps();       // query queue caps, clamp saved choices
    void refreshOutputChoices();  // repopulate quality/media/source combos
    void savePrintSettings();     // members -> QSettings
    // CUPS queue enumeration forks lpstat, so cache it for the session
    // instead of re-running it on every control rebuild (undo/redo/tab/unit).
    const std::vector<PrinterInfo>& cachedPrinters();

    // --- printer calibration (app-wide, NOT per-image, NOT in a preset) ---
    // The measured transfer LUT lives here and nowhere else: it is not in
    // Snapshot (so it never enters undo, which round-trips through
    // settingsToJson and would silently drop it), not in Job (so a tab
    // switch cannot shuffle it), and not in a layout preset (so a
    // calibration can neither be clobbered by artwork nor shipped inside
    // it). It is injected at exactly the two render snapshot points.
    // `base` is copied so a caller can linearize any job's params, not just
    // the live ones; the LUT is applied only when the stored binding still
    // matches the live printer/paper/screen combination.
    screen::ScreenParams screenParamsFor(const screen::ScreenParams& base) const;
    screen::ScreenParams liveScreenParams() const; // = screenParamsFor(sp_)
    void autoBindProfile();                        // re-resolve on any change
    bool applyProfileFile(const QString& path);
    void openCalibration();
    void refreshCalibrationRow();  // the OUTPUT panel's CALIBRATION row

    std::vector<float> calLut_;          // empty = identity (uncorrected)
    float calCutoff_ = 0.0f;
    screen::BindResult calBind_;
    QString calProfilePath_;
    bool calApply_ = true;               // QSettings "cal/apply"
    // Every field bindProfile() compares, flattened. autoBindProfile() runs
    // from specChanged(), which fires on every keystroke and every frame of a
    // slider drag; re-scanning the profile store that often would be absurd,
    // and almost every one of those edits cannot move the binding at all. An
    // unchanged key is the early-out.
    std::string calKey_;
    QPointer<CalibrationWindow> calWindow_;

    // --- job management ---
    Job* currentJob();
    Job* jobById(uint64_t id);
    void stashJob();          // members -> jobs_[cur_]
    void loadJob(int index);  // jobs_[index] -> members + UI refresh
    void closeJob(int index);
    void resetToEmpty();
    void saveSession(); // persist open image paths + current tab

    // --- undo / redo (per document) ---
    Snapshot captureSnapshot() const;
    void applySnapshot(const Snapshot& s);
    void commitUndoState();  // coalesce timer: push a settled edit onto undo
    void undo();
    void redo();

    // --- margins ---
    // Set one edge (0=L,1=R,2=T,3=B) in mm, honoring the link toggles,
    // then write every affected value back into the number fields.
    void setMarginMm(int edge, double mm);
    void syncMarginFields(); // push spec_ margins into the 4 spinboxes

    // --- model ---
    void specChanged();      // any layout/screen parameter edited
    void resolveLayout();
    void updateLayoutStatus();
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
    bool applyingSnapshot_ = false; // suppress undo capture during undo/redo
    // Live preflight: the exact screened render re-runs automatically
    // (debounced) after every change; Space toggles it off.
    bool autoPreflight_ = true;

    // Margin link toggles (window-wide). Both on = all four move together.
    bool linkLR_ = false;
    bool linkTB_ = false;
    // Set while syncMarginFields pushes spec_ into the spinboxes, so the
    // spinbox valueChanged (which updates the paired slider) can fire without
    // re-entering setMarginMm.
    bool marginSyncing_ = false;

    // Output / print settings — app-wide, persisted (see buildOutputGroup).
    QString printQueue_;    // CUPS queue name
    QString printQuality_;  // cupsPrintQuality choice
    QString printMedia_;    // MediaType choice
    QString printSource_;   // InputSlot choice
    int printCopies_ = 1;
    QString printSheets_;   // page-range ("" = all); session-only
    PrinterCaps printCaps_; // cached caps of printQueue_
    std::vector<PrinterInfo> printerCache_; // CUPS queues (see cachedPrinters)
    bool printerCacheValid_ = false;

    // --- widgets ---
    PosterViewport* viewport_ = nullptr;
    QTabBar* docTabs_ = nullptr;
    QScrollArea* controlScroll_ = nullptr;
    QLabel* statusInfo_ = nullptr;
    QProgressBar* progress_ = nullptr;
    QTimer* debounce_ = nullptr;
    QTimer* renderDebounce_ = nullptr;
    QTimer* undoTimer_ = nullptr; // coalesces a burst of edits into 1 undo
    QComboBox* zoomBox_ = nullptr;
    QDoubleSpinBox* marginSpin_[4] = {nullptr, nullptr, nullptr, nullptr};
    QStackedWidget* modeStack_ = nullptr;
    QComboBox* paperBox_ = nullptr;
    QDoubleSpinBox* paperW_ = nullptr;
    QDoubleSpinBox* paperH_ = nullptr;
    QFormLayout* screenForm_ = nullptr;
    // The OUTPUT panel's print block. rebuildControls() deleteLater()s the
    // whole control tree on every unit change, preset load, undo and tab
    // switch, so this is a QPointer and every use is guarded: a cap reload
    // can legitimately arrive while no form exists (loadPrintSettings runs
    // in the constructor, before the first buildControls).
    QPointer<PrintSettingsForm> outputForm_;
    // The CALIBRATION row of the same panel, guarded for the same reason.
    QPointer<QLabel> calPill_;
    QPointer<QPushButton> calToggleBtn_;
    QWidget* lpiRow_ = nullptr;
    QWidget* angleRow_ = nullptr;
    QWidget* thresholdRow_ = nullptr;
    QWidget* dotRow_ = nullptr;
    LevelsWidget* levels_ = nullptr;
    CurveWidget* curve_ = nullptr;
};

} // namespace grain
