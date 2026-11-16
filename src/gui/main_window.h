// Grain Studio main window: viewport (center), grain stack + layer controls
// (right), toolbar with presets/zoom/export, status bar with progress.
#pragma once
#include <QMainWindow>
#include <QElapsedTimer>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include <array>

#include "core/stack.h"
#include "gui/curve_widget.h"
#include "gui/flow_diagram.h"
#include "gui/histogram_panel.h"
#include "gui/image_document.h"
#include "gui/levels_widget.h"
#include "gui/render_job_key.h"
#include "gui/locked_bake.h"
#include "gui/viewport.h"

class QComboBox;
class QFormLayout;
class QLabel;
class QMenu;
class QProgressBar;
class QScrollArea;
class QTimer;
class QVBoxLayout;
class QUndoStack;

namespace grain {

class PanelStack;
class CollapsiblePanel;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    MainWindow();
    ~MainWindow() override;

    bool openImagePath(const QString& path);
    // Re-decodes the current RAW document in place after a development option
    // (highlight recovery) changed: same document, layer stack and view; only
    // the decoded pixels and what depends on them are refreshed. Returns false
    // (leaving everything as it was) for non-RAW documents or on failure.
    bool redevelopRaw(int highlightMode);
    bool loadPresetPath(const QString& path);
    // Called at startup when no file argument was given: opens the standard
    // test chart if the "open target on launch" setting is enabled.
    void maybeOpenDefaultImage();
    // Generates (once, cached) and opens a test target of the given size.
    void openTestTarget(int64_t w, int64_t h, const QString& cacheName);

private:
    void addRecentFile(const QString& path);
    void rebuildRecentMenu();
    QMenu* recentMenu_ = nullptr;

public:

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dropEvent(QDropEvent* e) override;

private:
    // The GUI's source of truth is preset-shaped JSON per layer; the engine
    // stack is rebuilt from it on every change, so save/load presets and the
    // CLI behave identically.
    friend struct MainWindowTestAccess;
    struct UiLayer {
        std::string type;
        nlohmann::json params;
        double opacity = 1.0;
        std::string blendMode = "add";
        bool enabled = true;
        std::string input = "original"; // or "composite": serial routing
        double shadows = 1.0;    // grain response in shadows
        double highlights = 1.0; // grain response in highlights
        double chGain[3] = {1.0, 1.0, 1.0};
        double blendIfThis[4] = {0.0, 0.0, 1.0, 1.0};
        double blendIfUnder[4] = {0.0, 0.0, 1.0, 1.0};
        bool blendIfDefault() const {
            return blendIfThis[0] == 0 && blendIfThis[1] == 0 &&
                   blendIfThis[2] == 1 && blendIfThis[3] == 1 &&
                   blendIfUnder[0] == 0 && blendIfUnder[1] == 0 &&
                   blendIfUnder[2] == 1 && blendIfUnder[3] == 1;
        }
    };

    struct EditState {
        std::vector<UiLayer> layers;
        nlohmann::json base;
        int lookVersion = 2;
        int selection = -1;
    };
    class EditCommand;
    EditState editState() const;
    void restoreEditState(const EditState& state);
    void recordEdit();
    QUndoStack* undoStack_ = nullptr;
    EditState lastEditState_;
    std::string lastEditJson_;
    bool restoringEdit_ = false;
    uint64_t nextGesture_ = 0;
    uint64_t activeGesture_ = 0;

    void openImage();
    void loadPreset();
    void savePreset();
    void exportImage();
    // Hands the current processed result to the Laser Raster Engine (⌘P):
    // renders the full stack to a temp file, then opens it in LRE (reusing a
    // running LRE instance if one is up).
    void sendToLaserRasterEngine();
    // Expands a filename pattern (tokens like {name} {date} {seq} {grain})
    // into a base filename — no directory, no extension.
    QString expandExportName(const QString& pattern, int seq) const;
    void addLayer(const std::string& type);
    void removeLayer();
    void moveLayer(int delta);
    void refreshLayerList(int selectRow);
    void rebuildEditor();
    void rebuildBaseEditor();
    void rebuildStack();
    void queueLivePreview();
    void rebuildLiveStack();
    nlohmann::json stackJson() const;

    void schedulePreview();
    void launchOwnedJob(std::function<void()> work,
                        std::function<void(const QString&)> reportError = {});
    void startRender();
    // Background pass: renders the visible region at full resolution with
    // exact export coordinates, box-downsamples to the viewport, and swaps
    // it in — so zoomed-out previews match export precisely.
    void startAccurateRender(const Viewport::View& v, uint64_t gen,
                             const RenderJobKey& key);

    // Navigation cache: delivered previews keyed by exact view + settings
    // revision, so toggling between views (fit <-> 100%) re-renders
    // nothing. Invalidated whenever settings change.
    struct CachedPreview {
        RenderJobKey key;
        QImage img;
    };
    std::vector<CachedPreview> previewCache_;
    CachedPreview* cacheFind(const RenderJobKey& key);
    void cacheStore(const RenderJobKey& key, const QImage& img);
    RenderJobKey renderJobKey(const Viewport::View& view,
                              RenderQuality quality) const;

    ImageInfo docInfo() const;

    std::shared_ptr<ImageDocument> doc_;
    std::vector<UiLayer> layers_;
    nlohmann::json baseJson_ = nlohmann::json::object();
    std::shared_ptr<const GrainStack> stack_;

    Viewport* viewport_ = nullptr;
    FlowDiagram* flow_ = nullptr;
    int selectedLayer_ = -1;
    void updateFlowDiagram();
    QWidget* editorHost_ = nullptr;
    QVBoxLayout* editorLayout_ = nullptr;
    QVBoxLayout* baseLayout_ = nullptr;
    LevelsWidget* levelsW_ = nullptr;
    CurveWidget* curveW_ = nullptr;
    std::array<std::vector<float>, 4> histograms_;

    // Chained live histograms. A float [0,1] proxy of the source (~500k
    // samples) is snapshotted once at load, then the base ops are replayed
    // stage-by-stage over a copy of it so each editor shows the image
    // ENTERING its stage: Levels backdrop = after Tone, Curves backdrop =
    // after Tone+Levels, Output = after the full base develop.
    std::vector<float> histProxy_;
    int histProxyCh_ = 0;
    int64_t histProxyN_ = 0;
    std::array<std::vector<float>, 4> histLevelsIn_, histCurvesIn_, histOutput_;
    QTimer* histDebounce_ = nullptr;
    // The OUTPUT histogram lives as a reorderable/collapsible panel; recreated
    // with the stacks on each rebuild, in whichever column it was last placed.
    HistogramPanel* outputHist_ = nullptr;

    // Two panel columns the base/histogram modules can be dragged between: the
    // left base column and a stack below the fixed grain editor on the right.
    PanelStack* leftStack_ = nullptr;
    PanelStack* rightStack_ = nullptr;
    // The layer editor's own panel — retitled to name the selected layer.
    CollapsiblePanel* layerPanel_ = nullptr;
    QVBoxLayout* rightStackLay_ = nullptr;
    QScrollArea* baseScroll_ = nullptr;
    QScrollArea* grainScroll_ = nullptr;
    void applyPanelLayout(bool factory); // reset to default / factory layout
    void savePanelLayoutDefault();       // remember the current arrangement
    // GUI sessions render with the reordered contiguous stages (lookVersion
    // 2) so the histogram backdrops match the render; loaded legacy presets
    // keep the version they were saved with.
    int baseLookVersion_ = 2;
    void buildHistProxy();
    void computeStagedHistograms();
    static void binHistograms(const float* px, int64_t n, int ch,
                              std::array<std::vector<float>, 4>& out);

    void computeHistograms();
    QLabel* statusInfo_ = nullptr;
    QLabel* renderStatus_ = nullptr;
    QTimer* diagnosticTimer_ = nullptr;
    QElapsedTimer previewElapsed_;
    QString previewStatusText_;
    int previewStatusPercent_ = -1;
    qint64 previewDurationMs_ = -1;
    void refreshDiagnosticLine();
    QProgressBar* progress_ = nullptr;
    QTimer* debounce_ = nullptr;
    // Slider/curve drags update the canonical editor state immediately, but
    // stack construction is rate-limited so pointer events cannot outrun the
    // preview worker. The committed value still creates one undo edit.
    QTimer* liveEditDebounce_ = nullptr;

    std::atomic<uint64_t> renderGen_{0};
    std::atomic<uint64_t> requestEpoch_{1};
    bool rendering_ = false;
    bool renderPending_ = false;
    bool previewEnabled_ = true;
    // Revision counters: a render only starts when the requested view or
    // the stack actually changed since the last request.
    uint64_t stackRev_ = 1;
    uint64_t shownRev_ = 0; // stack revision of the preview on screen
    uint64_t lastReqStackRev_ = 0;
    uint64_t lastReqEpoch_ = 0;
    Viewport::View lastReqView_;

    enum class PreviewLight { Amber, Green, Red };
    void setPreviewLight(PreviewLight light, const QString& text,
                         int progress = -1);

    // Locked render: one exact source/prefix identity plus a RasterStore-
    // backed immutable stage document and the immutable original snapshot.
    // The compatibility checkpoint is used only when it is an exact planner
    // boundary; otherwise rendering transparently uses the original full plan.
    int lockedLayer_ = -1;
    std::shared_ptr<LockedBakeState> lockedBake_;
    std::atomic<bool> baking_{false};
    std::string prefixDumpFor(int lastIncl) const;
    void rebuildSuffixStack();
    void toggleLockAt(int layerIndex);
    void discardLock(const QString& why);
    std::shared_ptr<ImageDocument> renderDoc() const;
    std::shared_ptr<const GrainStack> renderStack() const;

    std::atomic<bool> exporting_{false};
    std::atomic<int> busyThreads_{0};
    std::mutex jobsMutex_;
    std::vector<std::thread> ownedJobs_;
};

} // namespace grain
