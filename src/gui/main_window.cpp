#include "gui/main_window.h"

#include "gui/blendif_bar.h"
#include "gui/file_safety.h"
#include "gui/job_lifecycle.h"
#include "grain/blur_layer.h"
#include "core/image_geometry.h"
#include "core/param_json.h"
#include "core/seed_util.h"
#include "gui/numeric_control.h"
#include "gui/seed_edit.h"

#include <QApplication>
#include <QCheckBox>
#include <QColorSpace>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <optional>

#include <QActionGroup>
#include "gui/color_picker.h"
#include <QCursor>
#include <QComboBox>
#include <QDialog>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEventLoop>
#include <QFile>
#include <QMimeData>
#include <QFileDialog>
#include <QDateTime>
#include <QFileInfo>
#include <QFormLayout>
#include <QLineEdit>
#include <QMap>
#include <QProcess>
#include <QRegularExpression>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QProgressBar>
#include <QProgressDialog>
#include <QPushButton>
#include <QRandomGenerator>
#include <QSlider>
#include <QScrollArea>
#include <QPointer>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QSplitter>
#include <QStatusBar>
#include <QTabWidget>
#include <QSignalBlocker>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>
#include <QUndoStack>
#include <QUndoCommand>

#include <fstream>
#include <thread>

#include "core/pipeline.h"
#include "core/working_pixels.h"
#include "gui/panel_stack.h"
#include "gui/style_kit.h"
#include "grain/film_grain.h"
#include "io/test_chart.h"

namespace grain {

namespace {

struct ModalJobResult {
    bool ok = false;
    bool cancelled = false;
    QString error;
};

// Runs bounded source/chart I/O off the GUI thread while preserving the
// existing synchronous call contract.  The nested modal event loop keeps the
// application responsive, and cancellation is observed between bounded rows
// or decode bands.
ModalJobResult runModalIoJob(
    QWidget* parent, const QString& title, const QString& label,
    const std::function<bool(const DecodeProgress&, QString*)>& task) {
    std::atomic<bool> cancel{false};
    std::atomic<bool> finished{false};
    std::atomic<bool> hasProgress{false};
    std::atomic<int64_t> doneRows{0};
    std::atomic<int64_t> totalRows{1};
    ModalJobResult result;

    std::jthread worker([&] {
        const DecodeProgress progress = [&](int64_t done, int64_t total) {
            doneRows.store(done, std::memory_order_relaxed);
            totalRows.store(std::max<int64_t>(1, total),
                            std::memory_order_relaxed);
            hasProgress.store(true, std::memory_order_release);
            return !cancel.load(std::memory_order_relaxed);
        };
        try {
            result.ok = task(progress, &result.error);
        } catch (const std::exception& e) {
            result.error = QString::fromUtf8(e.what());
            result.ok = false;
        }
        finished.store(true, std::memory_order_release);
    });

    QProgressDialog dialog(label, QStringLiteral("Cancel"), 0, 1000, parent);
    dialog.setWindowTitle(title);
    dialog.setWindowModality(Qt::WindowModal);
    dialog.setMinimumDuration(250);
    dialog.setAutoClose(false);
    dialog.setAutoReset(false);
    // Reader construction (notably LibRaw development) cannot report row
    // progress.  Show a real busy indicator for that phase rather than a
    // misleading progress bar frozen at 0%, then switch to determinate rows
    // as soon as snapshotting begins.
    dialog.setRange(0, 0);
    QObject::connect(&dialog, &QProgressDialog::canceled, [&] {
        cancel.store(true, std::memory_order_relaxed);
        dialog.setLabelText(QStringLiteral("Cancelling…"));
    });

    QEventLoop loop;
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, [&] {
        if (!hasProgress.load(std::memory_order_acquire)) {
            if (finished.load(std::memory_order_acquire)) loop.quit();
            return;
        }
        if (dialog.maximum() == 0) dialog.setRange(0, 1000);
        const int64_t total = totalRows.load(std::memory_order_relaxed);
        const int64_t done = doneRows.load(std::memory_order_relaxed);
        dialog.setValue(static_cast<int>(std::clamp<int64_t>(
            done * 1000 / std::max<int64_t>(1, total), 0, 999)));
        if (finished.load(std::memory_order_acquire)) loop.quit();
    });
    poll.start(40);
    if (!finished.load(std::memory_order_acquire)) loop.exec();
    worker.join();
    dialog.close();
    result.cancelled = cancel.load(std::memory_order_relaxed);
    return result;
}

} // namespace

class MainWindow::EditCommand : public QUndoCommand {
public:
    EditCommand(MainWindow* window, EditState before, EditState after,
                uint64_t gesture)
        : window_(window), before_(std::move(before)), after_(std::move(after)),
          gesture_(gesture) {
        setText(before_.layers.size() < after_.layers.size() ? QStringLiteral("Add layer")
                : before_.layers.size() > after_.layers.size() ? QStringLiteral("Remove layer")
                : before_.base != after_.base ? QStringLiteral("Base adjustments")
                : QStringLiteral("Layer edit"));
    }
    void undo() override { window_->restoreEditState(before_); }
    void redo() override {
        // The controls already applied the initial edit. Rebuilding them
        // inside their own valueChanged callback would delete the sender.
        if (firstRedo_) firstRedo_ = false;
        else window_->restoreEditState(after_);
    }
    int id() const override { return gesture_ ? 1 : -1; }
    bool mergeWith(const QUndoCommand* other) override {
        const auto* edit = dynamic_cast<const EditCommand*>(other);
        if (!edit || !gesture_ || gesture_ != edit->gesture_) return false;
        after_ = edit->after_;
        return true;
    }
private:
    MainWindow* window_;
    EditState before_, after_;
    uint64_t gesture_;
    bool firstRedo_ = true;
};

MainWindow::EditState MainWindow::editState() const {
    return {layers_, baseJson_, baseLookVersion_, selectedLayer_};
}

void MainWindow::restoreEditState(const EditState& state) {
    restoringEdit_ = true;
    activeGesture_ = 0;
    layers_ = state.layers;
    baseJson_ = state.base;
    baseLookVersion_ = state.lookVersion;
    selectedLayer_ = state.selection;
    rebuildStack(); // also invalidates incompatible baked checkpoints
    rebuildBaseEditor();
    refreshLayerList(selectedLayer_);
    lastEditState_ = editState();
    lastEditJson_ = stackJson().dump();
    restoringEdit_ = false;
}

void MainWindow::recordEdit() {
    if (!undoStack_ || restoringEdit_) return;
    const std::string current = stackJson().dump();
    if (current == lastEditJson_) return;
    auto next = editState();
    undoStack_->push(new EditCommand(this, lastEditState_, next, activeGesture_));
    lastEditState_ = std::move(next);
    lastEditJson_ = current;
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event) {
    auto* widget = qobject_cast<QWidget*>(watched);
    if (widget && (widget == this || isAncestorOf(widget))) {
        if (event->type() == QEvent::MouseButtonPress && !activeGesture_)
            activeGesture_ = ++nextGesture_;
        else if (event->type() == QEvent::MouseButtonRelease ||
                 event->type() == QEvent::WindowDeactivate)
            activeGesture_ = 0;
    }
    return QMainWindow::eventFilter(watched, event);
}

namespace {

using nlohmann::json;

double pval(const json& params, const char* key, double def) {
    if (params.contains(key) && params[key].is_number())
        return params[key].get<double>();
    return def;
}

// sliderRow lives in gui/style_kit.cpp now, shared with Tile Studio.

QImage toQImage(const std::vector<float>& buf, int w, int h, int ch) {
    QImage::Format fmt = ch == 1   ? QImage::Format_Grayscale8
                         : ch == 3 ? QImage::Format_RGB888
                                   : QImage::Format_RGBA8888;
    QImage img(w, h, fmt);
    for (int y = 0; y < h; ++y) {
        uchar* dst = img.scanLine(y);
        const float* src = buf.data() + static_cast<size_t>(y) * w * ch;
        for (int i = 0; i < w * ch; ++i)
            dst[i] = static_cast<uchar>(
                std::clamp(src[i], 0.0f, 1.0f) * 255.0f + 0.5f);
    }
    // Every caller supplies display-sRGB samples. Attach the tag only after
    // the source/profile boundary has actually produced those samples.
    img.setColorSpace(QColorSpace::SRgb);
    return img;
}

const char* kBlendNames[] = {"add", "overlay", "softLight",
                             "hardLight", "screen", "multiply"};
const char* kStockNames[] = {"custom", "kodakPortra400", "kodakPortra800",
                             "kodakGold200", "fujiSuperia400", "ilfordHp5",
                             "kodakTriX"};
const char* kSpectrumNames[] = {"blue", "white", "pink", "brown", "custom"};

QString prettyLayerName(const std::string& type) {
    static const QMap<QString, QString> pretty = {
        {QStringLiteral("filmGrain"), QStringLiteral("Film Grain")},
        {QStringLiteral("stochastic"), QStringLiteral("Stochastic")},
        {QStringLiteral("physicalGrain"),
         QStringLiteral("Physical Grain (Boolean)")},
        {QStringLiteral("waveletNoise"), QStringLiteral("Wavelet Noise")},
        {QStringLiteral("gaborNoise"), QStringLiteral("Gabor Noise")},
        {QStringLiteral("cellularNoise"), QStringLiteral("Cellular (Worley)")},
        {QStringLiteral("spectral"), QStringLiteral("Spectral")},
        {QStringLiteral("crystal"), QStringLiteral("Crystal (silver halide)")},
        {QStringLiteral("halation"), QStringLiteral("Halation")},
        {QStringLiteral("pointillist"), QStringLiteral("Pointillist / Stipple")},
        {QStringLiteral("blackWhite"), QStringLiteral("B&W Mixer")},
        {QStringLiteral("inkStipple"), QStringLiteral("Ink Stipple")},
        {QStringLiteral("voronoiStipple"), QStringLiteral("Voronoi Stipple")},
        {QStringLiteral("blur"), QStringLiteral("Blur")},
        {QStringLiteral("saltPepper"), QStringLiteral("Salt & Pepper")},
        {QStringLiteral("highPass"), QStringLiteral("High Pass")},
        {QStringLiteral("invert"), QStringLiteral("Invert")},
        {QStringLiteral("hueSat"), QStringLiteral("Hue / Saturation")},
        {QStringLiteral("gradientMap"), QStringLiteral("Gradient Map")}};
    return pretty.value(QString::fromStdString(type),
                        QString::fromStdString(type));
}

bool isTapType(const std::string& type) {
    return type == "halation" || type == "pointillist" ||
           type == "inkStipple" || type == "voronoiStipple" ||
           type == "blur" || type == "highPass";
}

bool isAdjustmentType(const std::string& type) {
    return type == "blackWhite" || type == "invert" || type == "hueSat" ||
           type == "gradientMap";
}

} // namespace

namespace {
// Open a file in the OS default application (portable).
void openInDefaultApp(const QString& path) {
    QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

// Reveal a file in Finder / Explorer / a file manager.
void revealInFileManager(const QString& path) {
#if defined(Q_OS_MAC)
    QProcess::startDetached(QStringLiteral("open"),
                            {QStringLiteral("-R"), path});
#elif defined(Q_OS_WIN)
    QProcess::startDetached(
        QStringLiteral("explorer"),
        {QStringLiteral("/select,") + QDir::toNativeSeparators(path)});
#else
    QDesktopServices::openUrl(
        QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
#endif
}

// Launch the Laser Raster Engine with a file. On macOS this uses `open -a`
// so a running LRE instance is reused (the file arrives as a Finder open);
// elsewhere the sibling executable is started directly with the path as
// its argument. Returns false if LRE couldn't be located.
bool openInLaserRasterEngine(const QString& file) {
    const QString appDir = QCoreApplication::applicationDirPath();
#if defined(Q_OS_MAC)
    // In a dev build both bundles are siblings in build/; when installed
    // they usually sit together in /Applications. Try the on-disk target
    // name and the display name.
    const QStringList bundles = {
        QDir::cleanPath(appDir + QStringLiteral("/../../../LaserRasterEngine.app")),
        QDir::cleanPath(appDir + QStringLiteral("/../../../Laser Raster Engine.app")),
        QStringLiteral("/Applications/LaserRasterEngine.app"),
        QStringLiteral("/Applications/Laser Raster Engine.app"),
    };
    for (const QString& b : bundles)
        if (QFileInfo::exists(b))
            return QProcess::startDetached(QStringLiteral("open"),
                                           {QStringLiteral("-a"), b, file});
    // Last resort: let Launch Services resolve it by display name.
    return QProcess::startDetached(
        QStringLiteral("open"),
        {QStringLiteral("-a"), QStringLiteral("Laser Raster Engine"), file});
#elif defined(Q_OS_WIN)
    const QString exe = appDir + QStringLiteral("/LaserRasterEngine.exe");
    return QFileInfo::exists(exe) &&
           QProcess::startDetached(exe, {file});
#else
    const QString exe = appDir + QStringLiteral("/LaserRasterEngine");
    return QFileInfo::exists(exe) &&
           QProcess::startDetached(exe, {file});
#endif
}

// Keep a control column from being held wider than the splitter allows. A
// combo's size hint is its longest item ("kodakPortra400"), and a form field's
// is its content — together they can force the whole side panel wider than its
// pane, which clips every row and raises a horizontal scrollbar. Giving the
// combos an Ignored horizontal policy hands their width to the layout: they
// fill the column and elide, shrinking to a small floor instead of pushing.
void relaxColumnWidth(QWidget* host) {
    if (!host) return;
    for (auto* spin : host->findChildren<QAbstractSpinBox*>())
        spin->setButtonSymbols(QAbstractSpinBox::NoButtons);
    for (QComboBox* cb : host->findChildren<QComboBox*>()) {
        cb->setSizeAdjustPolicy(
            QComboBox::AdjustToMinimumContentsLengthWithIcon);
        cb->setMinimumContentsLength(4);
        cb->setSizePolicy(QSizePolicy::Ignored,
                          cb->sizePolicy().verticalPolicy());
        cb->setMinimumWidth(52);
    }
    for (QFormLayout* fl : host->findChildren<QFormLayout*>())
        fl->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
}

// A section rule inside a module panel. Deliberately subordinate to the
// orange panel header above it: small grey caps, a chevron, a hairline, no
// drag grip. Collapse state is keyed by SECTION id (not by layer type), so
// the choice survives the constant rebuilds a selection change triggers.
// Returns the body widget to fill.
QWidget* addEditorSection(QVBoxLayout* host, const QString& title,
                          const QString& id, bool defaultCollapsed) {
    const QString key = QStringLiteral("layerSections/") + id;
    const bool collapsed = QSettings().value(key, defaultCollapsed).toBool();
    // QPushButton, not QToolButton: Qt only honours text-align in a
    // stylesheet on the former, and these rules must read left-aligned like
    // every other label in the column.
    auto* hdr = new QPushButton;
    hdr->setFlat(true);
    hdr->setCheckable(true);
    hdr->setChecked(!collapsed);
    hdr->setFocusPolicy(Qt::NoFocus); // never steals focus / toggles on space
    hdr->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    hdr->setStyleSheet(QStringLiteral(
        "QPushButton { border:none; border-top:1px solid #333333;"
        " padding:7px 2px 4px 2px; color:#8e8e94; background:transparent;"
        " font-family:'DIN Engschrift Std'; font-size:12px;"
        " letter-spacing:1px; text-align:left; }"
        "QPushButton:hover { color:#e4e4e9; background:transparent; }"
        "QPushButton:checked { background:transparent; }"));
    auto* body = new QWidget;
    auto glyph = [hdr, title](bool open) {
        hdr->setText(QStringLiteral("%1  %2").arg(
            open ? QStringLiteral("▾") : QStringLiteral("▸"), title));
    };
    glyph(!collapsed);
    QObject::connect(hdr, &QPushButton::toggled, body,
                     [body, glyph, key](bool on) {
                         body->setVisible(on);
                         glyph(on);
                         QSettings().setValue(key, !on);
                     });
    // Add to the layout BEFORE showing: a parentless widget is promoted to a
    // top-level window, so setVisible(true) here would flash a floating panel.
    host->addWidget(hdr);
    host->addWidget(body);
    body->setVisible(!collapsed);
    return body;
}

QString droppedFile(const QMimeData* mime) {
    if (!mime->hasUrls()) return {};
    for (const QUrl& url : mime->urls()) {
        QString p = url.toLocalFile();
        QString ext = QFileInfo(p).suffix().toLower();
        if (ext == "tif" || ext == "tiff" || ext == "png" || ext == "jpg" ||
            ext == "jpeg" || ext == "json" ||
            isRawExtension(ext.toStdString()))
            return p;
    }
    return {};
}
} // namespace

MainWindow::MainWindow() {
    setWindowTitle(QStringLiteral("Grain Studio"));
    resize(1280, 840);
    setAcceptDrops(true);

    viewport_ = new Viewport;

    // --- right panel: grain stack + layer editor ---
    auto* right = new QWidget;
    auto* rightLay = new QVBoxLayout(right);

    // Three add menus, one per category — every family gets its own
    // pulldown instead of nesting inside a single "add layer" button.
    auto makeAddBtn = [](const QString& title) {
        auto* btn = new QToolButton;
        btn->setText(title);
        btn->setPopupMode(QToolButton::InstantPopup);
        btn->setMenu(new QMenu(btn));
        return btn;
    };
    auto* grainBtn = makeAddBtn(QStringLiteral("＋ Grain"));
    grainBtn->menu()->addAction(QStringLiteral("Film Grain"), this,
                                [this] { addLayer("filmGrain"); });
    grainBtn->menu()->addAction(
        QStringLiteral("Stochastic (resolution-independent)"), this,
        [this] { addLayer("stochastic"); });
    grainBtn->menu()->addAction(
        QStringLiteral("Physical Grain (Boolean model)"), this,
        [this] { addLayer("physicalGrain"); });
    grainBtn->menu()->addAction(QStringLiteral("Spectral Synthesis"), this,
                                [this] { addLayer("spectral"); });
    grainBtn->menu()->addAction(
        QStringLiteral("Wavelet Noise (band-limited, scale-stable)"), this,
        [this] { addLayer("waveletNoise"); });
    grainBtn->menu()->addAction(
        QStringLiteral("Gabor Noise (fibres, directional)"), this,
        [this] { addLayer("gaborNoise"); });
    grainBtn->menu()->addAction(
        QStringLiteral("Cellular / Worley (cell walls, crazing)"), this,
        [this] { addLayer("cellularNoise"); });
    grainBtn->menu()->addAction(
        QStringLiteral("Crystal (silver halide simulation)"), this,
        [this] { addLayer("crystal"); });
    grainBtn->menu()->addAction(QStringLiteral("Salt && Pepper"), this,
                                [this] { addLayer("saltPepper"); });
    auto* fxBtn = makeAddBtn(QStringLiteral("＋ Effect"));
    fxBtn->menu()->addAction(QStringLiteral("Halation (highlight glow)"), this,
                             [this] { addLayer("halation"); });
    fxBtn->menu()->addAction(QStringLiteral("Pointillist / Stipple"), this,
                             [this] { addLayer("pointillist"); });
    fxBtn->menu()->addAction(QStringLiteral("Ink Stipple (thresholded noise)"),
                             this, [this] { addLayer("inkStipple"); });
    fxBtn->menu()->addAction(
        QStringLiteral("Voronoi Stipple (relaxed dot placement)"), this,
        [this] { addLayer("voronoiStipple"); });
    fxBtn->menu()->addAction(QStringLiteral("Blur / Low Pass (7 algorithms)"),
                             this, [this] { addLayer("blur"); });
    fxBtn->menu()->addAction(QStringLiteral("High Pass (sharpen / texture)"),
                             this, [this] { addLayer("highPass"); });
    auto* adjBtn = makeAddBtn(QStringLiteral("＋ Adjustment"));
    adjBtn->menu()->addAction(QStringLiteral("Black && White Mixer"), this,
                              [this] { addLayer("blackWhite"); });
    adjBtn->menu()->addAction(QStringLiteral("Hue / Saturation"), this,
                              [this] { addLayer("hueSat"); });
    adjBtn->menu()->addAction(QStringLiteral("Gradient Map (duotone / toning)"),
                              this, [this] { addLayer("gradientMap"); });
    adjBtn->menu()->addAction(QStringLiteral("Invert (negative)"), this,
                              [this] { addLayer("invert"); });


    editorHost_ = new QWidget;
    editorLayout_ = new QVBoxLayout(editorHost_);
    editorLayout_->setContentsMargins(0, 0, 0, 0);

    auto* addRow = new QWidget;
    auto* addLay = new QHBoxLayout(addRow);
    addLay->setContentsMargins(0, 0, 0, 0);
    addLay->setSpacing(4);
    // Direct category menus, kept compact above the signal-flow graph.
    grainBtn->setText(QStringLiteral("+ Grain"));
    adjBtn->setText(QStringLiteral("+ Adjustment"));
    fxBtn->setText(QStringLiteral("+ Effect"));
    grainBtn->setObjectName(QStringLiteral("addGrainMenu"));
    adjBtn->setObjectName(QStringLiteral("addAdjustmentMenu"));
    fxBtn->setObjectName(QStringLiteral("addEffectMenu"));
    for (auto* button : {grainBtn, adjBtn, fxBtn}) {
        button->setFixedHeight(28);
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        button->setStyleSheet(QStringLiteral(
            "QToolButton { background:#292929; color:#d8d8dd; border:1px solid #424242;"
            " border-radius:3px; padding:2px 12px 2px 5px; font-size:13px; }"
            "QToolButton:hover { background:#303030; border-color:#a26838; color:#ffffff; }"
            "QToolButton:pressed { background:#35302a; }"
            "QToolButton:focus { border-color:#f5811f; }"
            "QToolButton::menu-indicator { subcontrol-origin:padding;"
            " subcontrol-position:right center; right:4px; width:6px; height:5px; }"));
        addLay->addWidget(button);
    }

    // The Signal Flow diagram IS the stack: click to select, drag to
    // reorder, click the dot to toggle, right-click / Delete to remove.
    // (Its header comes from the enclosing panel, added further down.)
    auto* flowBox = new QWidget;
    flowBox->setToolTip(
        QStringLiteral("Drag boxes to reorder · click the dot to enable/disable"));
    auto* flowLay = new QVBoxLayout(flowBox);
    flowLay->setContentsMargins(0, 0, 0, 0);
    flowLay->setSpacing(2);
    flowLay->addWidget(addRow);
    flow_ = new FlowDiagram;
    flowLay->addWidget(flow_);
    connect(flow_, &FlowDiagram::layerSelected, this, [this](int idx) {
        selectedLayer_ = idx;
        lastEditState_.selection = idx;
        rebuildEditor();
    });
    connect(flow_, &FlowDiagram::reorderRequested, this,
            [this](int from, int to) {
                if (from < 0 || from >= static_cast<int>(layers_.size()) ||
                    to < 0 || to >= static_cast<int>(layers_.size()))
                    return;
                UiLayer moved = std::move(layers_[static_cast<size_t>(from)]);
                layers_.erase(layers_.begin() + from);
                layers_.insert(layers_.begin() + to, std::move(moved));
                refreshLayerList(to);
                rebuildStack();
            });
    connect(flow_, &FlowDiagram::enableToggled, this, [this](int idx) {
        if (idx < 0 || idx >= static_cast<int>(layers_.size())) return;
        layers_[static_cast<size_t>(idx)].enabled =
            !layers_[static_cast<size_t>(idx)].enabled;
        refreshLayerList(selectedLayer_);
        rebuildStack();
    });
    connect(flow_, &FlowDiagram::lockToggled, this,
            [this](int idx) { toggleLockAt(idx); });
    connect(flow_, &FlowDiagram::removeRequested, this, [this](int idx) {
        if (idx < 0 || idx >= static_cast<int>(layers_.size())) return;
        layers_.erase(layers_.begin() + idx);
        refreshLayerList(
            std::min(idx, static_cast<int>(layers_.size()) - 1));
        rebuildStack();
    });
    connect(flow_, &FlowDiagram::duplicateRequested, this,
            [this](int idx, bool reseed) {
                if (idx < 0 || idx >= static_cast<int>(layers_.size())) return;
                // Copy by value BEFORE inserting: the insert may reallocate
                // the vector, which would leave a reference dangling.
                UiLayer copy = layers_[static_cast<size_t>(idx)];
                if (reseed) {
                    // A fresh seed is a different draw of the SAME texture —
                    // stacking two at partial opacity is how you thicken
                    // grain without coarsening it.
                    copy.params["seed"] =
                        QRandomGenerator::global()->bounded(1, 2147483647);
                }
                layers_.insert(layers_.begin() + idx + 1, std::move(copy));
                refreshLayerList(idx + 1);
                rebuildStack();
            });
    // The right column is a panel stack too — Signal Flow and Layer Settings
    // are panels like any other, so a histogram moved over can sit ABOVE them.
    auto* rightStackHost = new QWidget;
    rightStackLay_ = new QVBoxLayout(rightStackHost);
    rightStackLay_->setContentsMargins(4, 4, 4, 4);
    rightLay->addWidget(rightStackHost);
    rightLay->addStretch(1);

    // Base characteristics: its own panel on the left — develop-style
    // adjustments applied before any grain layer.
    auto* baseHost = new QWidget;
    baseLayout_ = new QVBoxLayout(baseHost);
    baseLayout_->setContentsMargins(4, 4, 4, 4);
    baseScroll_ = new QScrollArea;
    baseScroll_->setWidget(baseHost);
    baseScroll_->setWidgetResizable(true);
    baseScroll_->setFrameShape(QFrame::NoFrame);
    auto* basePanel = new QWidget;
    auto* basePanelLay = new QVBoxLayout(basePanel);
    basePanelLay->setContentsMargins(0, 4, 0, 0);
    // Header row: title + a Layout menu (save / reset the panel arrangement).
    auto* baseHeader = new QWidget;
    auto* bh = new QHBoxLayout(baseHeader);
    bh->setContentsMargins(8, 0, 4, 0);
    bh->addWidget(new QLabel(QStringLiteral("Base Characteristics")));
    bh->addStretch(1);
    auto* layoutBtn = new QToolButton;
    layoutBtn->setText(QStringLiteral("Layout ▾"));
    layoutBtn->setAutoRaise(true);
    layoutBtn->setPopupMode(QToolButton::InstantPopup);
    auto* lm = new QMenu(layoutBtn);
    lm->addAction(QStringLiteral("Reset to Default Layout"), this,
                  [this] { applyPanelLayout(false); });
    lm->addAction(QStringLiteral("Save Current Layout as Default"), this,
                  [this] { savePanelLayoutDefault(); });
    lm->addSeparator();
    lm->addAction(QStringLiteral("Reset to Factory Layout"), this,
                  [this] { applyPanelLayout(true); });
    layoutBtn->setMenu(lm);
    bh->addWidget(layoutBtn);
    basePanelLay->addWidget(baseHeader);
    basePanelLay->addWidget(baseScroll_, 1);

    grainScroll_ = new QScrollArea;
    grainScroll_->setWidget(right);
    grainScroll_->setWidgetResizable(true);
    grainScroll_->setFrameShape(QFrame::NoFrame);

    auto* split = new QSplitter;
    split->addWidget(basePanel);
    split->addWidget(viewport_);
    split->addWidget(grainScroll_);
    // Only the viewport absorbs extra width; the two control columns hold
    // their width and can never be collapsed or squeezed below a usable
    // floor by the viewport (which used to clip their contents and raise
    // horizontal scrollbars).
    split->setStretchFactor(0, 0);
    split->setStretchFactor(1, 1);
    split->setStretchFactor(2, 0);
    split->setCollapsible(0, false);
    split->setCollapsible(2, false);
    basePanel->setMinimumWidth(300);
    grainScroll_->setMinimumWidth(300);
    split->setSizes({330, 760, 370});
    setCentralWidget(split);

    // --- panel columns -------------------------------------------------
    // Both columns are PanelStacks in one drag group, so every module —
    // including the grain editor — can be collapsed, reordered, or moved to
    // the other column. The stacks are built ONCE here (never in
    // rebuildBaseEditor) so Signal Flow / Layer Settings survive image opens.
    leftStack_ = new PanelStack(QStringLiteral("panels/grain-base"));
    rightStack_ = new PanelStack(QStringLiteral("panels/grain-right"));
    // One collapse namespace so a moved panel keeps its collapsed flag.
    leftStack_->setCollapseKey(QStringLiteral("panels/grain-base"));
    rightStack_->setCollapseKey(QStringLiteral("panels/grain-base"));
    leftStack_->joinDragGroup(QStringLiteral("grain"));
    rightStack_->joinDragGroup(QStringLiteral("grain"));
    leftStack_->setDropZone(baseScroll_->viewport());
    rightStack_->setDropZone(grainScroll_->viewport());
    baseLayout_->addWidget(leftStack_);
    auto* resetBase = new QPushButton(QStringLiteral("Reset Base"));
    connect(resetBase, &QPushButton::clicked, this, [this] {
        baseJson_ = json::object();
        baseLookVersion_ = 2; // fresh session uses the coherent stage order
        rebuildBaseEditor();
        rebuildStack();
    });
    baseLayout_->addWidget(resetBase);
    baseLayout_->addStretch(1);
    rightStackLay_->addWidget(rightStack_);

    // The grain editor's two panels, created once. They default to the right
    // column but may be moved like anything else.
    {
        const QStringList rightOrder =
            QSettings()
                .value(QStringLiteral("panels/grain-right/order"))
                .toStringList();
        const QStringList leftOrder =
            QSettings()
                .value(QStringLiteral("panels/grain-base/order"))
                .toStringList();
        auto homeFor = [&](const QString& id) {
            return leftOrder.contains(id) ? leftStack_ : rightStack_;
        };
        (void)rightOrder;
        homeFor(QStringLiteral("flow"))
            ->addPanel(QStringLiteral("flow"), QStringLiteral("SIGNAL FLOW"),
                       flowBox);
        layerPanel_ = homeFor(QStringLiteral("layer"))
                          ->addPanel(QStringLiteral("layer"),
                                     QStringLiteral("LAYER SETTINGS"),
                                     editorHost_);
    }

    // Debounced staged-histogram recompute — every base edit funnels through
    // rebuildStack(), which restarts this timer. Must exist before the base
    // editor is first built (rebuildBaseEditor pushes the initial histograms).
    histDebounce_ = new QTimer(this);
    histDebounce_->setSingleShot(true);
    histDebounce_->setInterval(150);
    connect(histDebounce_, &QTimer::timeout, this,
            &MainWindow::computeStagedHistograms);

    // Keep direct manipulation responsive without constructing a new stack
    // for every mouse-move event. A 30 Hz cap is fast enough to track the
    // pointer while naturally coalescing dense native event streams.
    liveEditDebounce_ = new QTimer(this);
    liveEditDebounce_->setSingleShot(true);
    liveEditDebounce_->setInterval(33);
    connect(liveEditDebounce_, &QTimer::timeout, this,
            &MainWindow::rebuildLiveStack);

    rebuildBaseEditor();

    // Commands live in the native macOS menu bar.
    menuBar()->setNativeMenuBar(true);
    // --- file menu: recents ---
    auto* fileMenu = menuBar()->addMenu(QStringLiteral("File"));
    fileMenu->addAction(QStringLiteral("Open Image…"), QKeySequence::Open,
                        this, &MainWindow::openImage);
    recentMenu_ = fileMenu->addMenu(QStringLiteral("Open Recent"));
    rebuildRecentMenu();
    auto* targetMenu = fileMenu->addMenu(QStringLiteral("Open Test Target"));
    targetMenu->addAction(QStringLiteral("Small (1600 × 1200)"), this, [this] {
        openTestTarget(1600, 1200, QStringLiteral("target_small.png"));
    });
    targetMenu->addAction(QStringLiteral("25 MP (6000 × 4200)"), this, [this] {
        openTestTarget(6000, 4200, QStringLiteral("target_25mp.png"));
    });
    targetMenu->addAction(QStringLiteral("50 MP (8500 × 5950)"), this, [this] {
        openTestTarget(8500, 5950, QStringLiteral("target_50mp.png"));
    });
    targetMenu->addAction(QStringLiteral("100 MP (12000 × 8400)"), this, [this] {
        openTestTarget(12000, 8400, QStringLiteral("target_chart_100mp.png"));
    });
    fileMenu->addSeparator();
    fileMenu->addAction(QStringLiteral("Load Preset…"),
                        QKeySequence(QStringLiteral("Ctrl+Shift+O")), this, &MainWindow::loadPreset);
    fileMenu->addAction(QStringLiteral("Save Preset…"), QKeySequence::Save,
                        this, &MainWindow::savePreset);
    fileMenu->addSeparator();
    fileMenu->addAction(QStringLiteral("Export…"),
                        QKeySequence(QStringLiteral("Ctrl+E")), this,
                        &MainWindow::exportImage);
    fileMenu->addAction(QStringLiteral("Send to Laser Raster Engine"),
                        QKeySequence(QStringLiteral("Ctrl+P")), this,
                        &MainWindow::sendToLaserRasterEngine);

    // --- view menu: zoom shortcuts ---
    auto* viewMenu = menuBar()->addMenu(QStringLiteral("View"));
    auto* previewAct = viewMenu->addAction(QStringLiteral("Preview"));
    previewAct->setObjectName(QStringLiteral("togglePreview"));
    previewAct->setCheckable(true);
    previewAct->setChecked(true);
    previewAct->setShortcut(Qt::Key_Space);
    connect(previewAct, &QAction::toggled, this, [this](bool on) {
        previewEnabled_ = on;
        ++stackRev_;
        schedulePreview();
    });
    viewMenu->addSeparator();
    viewMenu->addAction(QStringLiteral("Zoom to 100%"),
                        QKeySequence(QStringLiteral("Ctrl+1")), this, [this] {
                            viewport_->setZoom(1.0);
                        });
    viewMenu->addAction(QStringLiteral("Zoom to Fit && Center"),
                        QKeySequence(QStringLiteral("Ctrl+0")), this, [this] {
                            viewport_->fitAndCenter();
                        });
    viewMenu->addAction(QStringLiteral("Zoom to 200%"),
                        QKeySequence(QStringLiteral("Ctrl+2")), this, [this] {
                            viewport_->setZoom(2.0);
                        });
    viewMenu->addSeparator();
    // Neutral grey-card surround steps; values are the design kit's tokens.
    auto* surroundMenu = viewMenu->addMenu(QStringLiteral("Viewport Background"));
    auto* surroundGroup = new QActionGroup(surroundMenu);
    const int savedGrey =
        QSettings().value(QStringLiteral("viewportGrey"), 46).toInt();
    const struct { const char* name; int v; } kGreys[] = {
        {"Black", 0},      {"10% Grey", 26},  {"18% Grey", 46},
        {"50% Grey", 128}, {"75% Grey", 191}, {"90% Grey", 230},
        {"White", 255}};
    for (const auto& g : kGreys) {
        QAction* act = surroundMenu->addAction(QString::fromLatin1(g.name));
        act->setCheckable(true);
        act->setActionGroup(surroundGroup);
        act->setChecked(g.v == savedGrey);
        const int v = g.v;
        connect(act, &QAction::triggered, this, [this, v] {
            QSettings().setValue(QStringLiteral("viewportGrey"), v);
            viewport_->setSurround(QColor(v, v, v));
        });
    }
    viewport_->setSurround(QColor(savedGrey, savedGrey, savedGrey));

    auto* shadowAct = viewMenu->addAction(QStringLiteral("Image Drop Shadow"));
    shadowAct->setCheckable(true);
    shadowAct->setChecked(
        QSettings().value(QStringLiteral("viewportShadow"), true).toBool());
    viewport_->setImageShadow(shadowAct->isChecked());
    connect(shadowAct, &QAction::toggled, this, [this](bool on) {
        QSettings().setValue(QStringLiteral("viewportShadow"), on);
        viewport_->setImageShadow(on);
    });

    // --- settings menu ---
    auto* settingsMenu = menuBar()->addMenu(QStringLiteral("Settings"));
    auto* launchChart = settingsMenu->addAction(
        QStringLiteral("Open test chart at launch"));
    launchChart->setCheckable(true);
    launchChart->setChecked(
        QSettings().value(QStringLiteral("openTargetOnLaunch"), true).toBool());
    connect(launchChart, &QAction::toggled, this, [](bool on) {
        QSettings().setValue(QStringLiteral("openTargetOnLaunch"), on);
    });

    // One quiet row: source metadata on the left, render diagnostics on the right.
    statusInfo_ = new QLabel(QStringLiteral("No image loaded"));
    statusInfo_->setObjectName(QStringLiteral("sourceDiagnostics"));
    renderStatus_ = new QLabel;
    renderStatus_->setObjectName(QStringLiteral("renderDiagnostics"));
    renderStatus_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    for (QLabel* label : {statusInfo_, renderStatus_}) {
        label->setWordWrap(false);
        label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        label->setFixedHeight(18);
        label->setStyleSheet(QStringLiteral("color:#969696; font-size:11px; padding:0 6px;"));
    }
    statusBar()->setObjectName(QStringLiteral("diagnosticBar"));
    statusBar()->setSizeGripEnabled(false);
    statusBar()->setFixedHeight(22);
    statusBar()->setStyleSheet(QStringLiteral(
        "QStatusBar { border-top:1px solid #333333; } QStatusBar::item { border:none; }"));
    statusBar()->addWidget(statusInfo_, 3);
    statusBar()->addPermanentWidget(renderStatus_, 2);
    progress_ = new QProgressBar;
    progress_->setMaximumWidth(160);
    progress_->setFixedHeight(12);
    progress_->setVisible(false);
    statusBar()->addPermanentWidget(progress_);
    diagnosticTimer_ = new QTimer(this);
    diagnosticTimer_->setInterval(1000);
    connect(diagnosticTimer_, &QTimer::timeout, this, &MainWindow::refreshDiagnosticLine);
    connect(viewport_, &Viewport::statusChanged, this, [this](const QString& text, int percent) {
        previewStatusText_ = text;
        previewStatusPercent_ = percent;
        refreshDiagnosticLine();
    });
    viewport_->setStatusPillVisible(true);
    setPreviewLight(PreviewLight::Red, QStringLiteral("no image"));

    // --- preview machinery ---
    debounce_ = new QTimer(this);
    debounce_->setSingleShot(true);
    debounce_->setInterval(120);
    connect(debounce_, &QTimer::timeout, this, &MainWindow::startRender);
    connect(viewport_, &Viewport::viewChanged, this, [this] {
        schedulePreview();
    });
    connect(viewport_, &Viewport::zoomPillClicked, this, [this] {
        QMenu menu(this);
        menu.addAction(QStringLiteral("Fit"), this,
                       [this] { viewport_->fitAndCenter(); });
        menu.addAction(QStringLiteral("50%"), this,
                       [this] { viewport_->setZoom(0.5); });
        menu.addAction(QStringLiteral("100%"), this,
                       [this] { viewport_->setZoom(1.0); });
        menu.addAction(QStringLiteral("200%"), this,
                       [this] { viewport_->setZoom(2.0); });
        menu.exec(QCursor::pos());
    });

    addLayer("filmGrain"); // start with one layer so controls are visible
    undoStack_ = new QUndoStack(this);
    undoStack_->setUndoLimit(200);
    lastEditState_ = editState();
    lastEditJson_ = stackJson().dump();
    auto* editMenu = new QMenu(QStringLiteral("Edit"), this);
    menuBar()->insertMenu(viewMenu->menuAction(), editMenu);
    auto* undo = undoStack_->createUndoAction(this, QStringLiteral("Undo"));
    undo->setShortcuts(QKeySequence::Undo);
    editMenu->addAction(undo);
    auto* redo = undoStack_->createRedoAction(this, QStringLiteral("Redo"));
    redo->setShortcuts(QKeySequence::Redo);
    editMenu->addAction(redo);
    qApp->installEventFilter(this);
}

MainWindow::~MainWindow() {
    qApp->removeEventFilter(this);
    renderGen_.fetch_add(1);
    requestEpoch_.fetch_add(1);
    std::vector<std::thread> jobs;
    {
        std::lock_guard<std::mutex> lock(jobsMutex_);
        jobs.swap(ownedJobs_);
    }
    for (std::thread& job : jobs)
        if (job.joinable()) job.join();
}

void MainWindow::launchOwnedJob(
    std::function<void()> work,
    std::function<void(const QString&)> reportError) {
    // emplace_back either creates and records the joinable thread or throws
    // synchronously; no detached/unowned worker can survive an allocation or
    // std::thread construction failure.
    try {
        std::lock_guard<std::mutex> lock(jobsMutex_);
        ownedJobs_.emplace_back(
            [this, work = std::move(work), reportError] {
                runGuardedGuiJob(
                    busyThreads_, work,
                    [reportError](const std::string& message) {
                        if (reportError)
                            reportError(QString::fromUtf8(message.c_str()));
                    });
            });
    } catch (const std::exception& e) {
        if (reportError) reportError(QString::fromUtf8(e.what()));
    }
}

ImageInfo MainWindow::docInfo() const {
    return doc_ ? doc_->info() : ImageInfo{};
}

void MainWindow::openImage() {
    QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("Open Image"), {},
        QStringLiteral("Images (*.tif *.tiff *.png *.jpg *.jpeg *.dng *.cr2 "
                       "*.cr3 *.nef *.arw *.raf *.orf *.rw2 *.pef *.srw "
                       "*.x3f *.3fr *.iiq *.nrw *.mrw);;All files (*)"));
    if (!path.isEmpty()) openImagePath(path);
}

bool MainWindow::openImagePath(const QString& path) {
    ReaderOptions readerOptions;
    readerOptions.raw.highlightMode =
        QSettings().value(QStringLiteral("rawHighlight"), 2).toInt();
    auto doc = std::make_shared<ImageDocument>();
    const ModalJobResult load = runModalIoJob(
        this, QStringLiteral("Open Image"),
        QStringLiteral("Loading and snapshotting %1…")
            .arg(QFileInfo(path).fileName()),
        [doc, path, readerOptions](const DecodeProgress& progress,
                                   QString* error) {
            return doc->load(path, readerOptions, error, progress);
        });
    if (!load.ok) {
        if (!load.cancelled)
            QMessageBox::warning(this, QStringLiteral("Open Image"),
                                 load.error);
        return false;
    }
    doc_ = std::move(doc);
    // A new source begins a new editing session, retaining its current look.
    if (undoStack_) undoStack_->clear();
    lastEditState_ = editState();
    lastEditJson_ = stackJson().dump();
    discardLock({});
    const ImageInfo& info = doc_->info();
    statusInfo_->setText(QStringLiteral("%1 — %2 × %3 · %4 channel(s) · %5-bit%6")
                             .arg(QFileInfo(path).fileName())
                             .arg(info.width)
                             .arg(info.height)
                             .arg(info.channels)
                             .arg(info.bitDepth)
                             .arg(info.icc.empty() ? QStringLiteral("")
                                                   : QStringLiteral(" · ICC")));
    statusInfo_->setToolTip(statusInfo_->text());
    if (flow_) {
        double mp = static_cast<double>(info.width) *
                    static_cast<double>(info.height) / 1e6;
        flow_->setSource(
            QFileInfo(path).fileName(),
            QStringLiteral("%1 × %2 · %3 MP · %4-bit%5")
                .arg(info.width)
                .arg(info.height)
                .arg(mp, 0, 'f', mp >= 100 ? 0 : 1)
                .arg(info.bitDepth)
                .arg(info.icc.empty() ? QStringLiteral("")
                                      : QStringLiteral(" · ICC")));
    }
    viewport_->setImageSize(info.width, info.height);
    lastReqView_ = Viewport::View{}; // new image: force a fresh render
    previewCache_.clear();
    addRecentFile(path);
    buildHistProxy();
    computeHistograms();
    // Rebuild the base panel so the RAW DEVELOPMENT section appears (or
    // disappears) to match whether the freshly opened file is a RAW; it also
    // pushes the chained Levels / Curves / Output backdrops for the new image.
    rebuildBaseEditor();
    rebuildEditor(); // pixel-sized grain controls depend on source dimensions
    schedulePreview();
    return true;
}

bool MainWindow::redevelopRaw(int highlightMode) {
    // Only a loaded RAW document has development options to change; any
    // other image never reaches this path.
    if (!doc_ || !doc_->isLoaded() ||
        !isRedevelopablePath(doc_->path().toStdString()))
        return false;
    const ReaderOptions previous = doc_->readerOptions();
    if (previous.raw.highlightMode == highlightMode) return true;
    ReaderOptions next = previous;
    next.raw.highlightMode = highlightMode;

    // Re-decode the SAME document in place with one immutable option value.
    // If it fails, the document still holds the previous pixels and options;
    // there is no fallback to another mode and nothing is half-replaced.
    QString err;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const bool ok = doc_->redevelop(next, &err);
    QApplication::restoreOverrideCursor();
    if (!ok) {
        QMessageBox::warning(this, QStringLiteral("RAW Development"), err);
        return false;
    }
    // Persist the choice only now that it took effect.
    QSettings().setValue(QStringLiteral("rawHighlight"), highlightMode);

    // Only what depends on the decoded pixels is refreshed: a render lock was
    // baked from the old pixels, the histograms describe them, and any preview
    // still on screen or in flight was rendered from them. The layer stack,
    // edit state, file association and the current view are untouched.
    discardLock(QStringLiteral("Render lock discarded — RAW development changed"));
    buildHistProxy();
    computeHistograms();
    computeStagedHistograms();
    ++stackRev_;             // cached/in-flight previews are now stale
    renderGen_.fetch_add(1); // ...and an in-flight render must not display
    previewCache_.clear();
    lastReqView_ = Viewport::View{}; // force a fresh render at the same view
    schedulePreview();
    return true;
}

void MainWindow::addRecentFile(const QString& path) {
    // The auto-generated target chart lives in app data; keep it out.
    if (path.startsWith(QStandardPaths::writableLocation(
            QStandardPaths::AppDataLocation)))
        return;
    QSettings settings;
    QStringList recent =
        settings.value(QStringLiteral("recentFiles")).toStringList();
    recent.removeAll(path);
    recent.prepend(path);
    while (recent.size() > 10) recent.removeLast();
    settings.setValue(QStringLiteral("recentFiles"), recent);
    rebuildRecentMenu();
}

void MainWindow::rebuildRecentMenu() {
    if (!recentMenu_) return;
    recentMenu_->clear();
    QStringList recent =
        QSettings().value(QStringLiteral("recentFiles")).toStringList();
    for (const QString& path : recent) {
        QAction* act = recentMenu_->addAction(QFileInfo(path).fileName());
        act->setToolTip(path);
        connect(act, &QAction::triggered, this, [this, path] {
            if (!QFileInfo::exists(path)) {
                QMessageBox::warning(
                    this, QStringLiteral("Open Recent"),
                    QStringLiteral("File no longer exists:\n%1").arg(path));
                QSettings settings;
                QStringList list =
                    settings.value(QStringLiteral("recentFiles")).toStringList();
                list.removeAll(path);
                settings.setValue(QStringLiteral("recentFiles"), list);
                rebuildRecentMenu();
                return;
            }
            openImagePath(path);
        });
    }
    if (!recent.isEmpty()) {
        recentMenu_->addSeparator();
        connect(recentMenu_->addAction(QStringLiteral("Clear Menu")),
                &QAction::triggered, this, [this] {
                    QSettings().setValue(QStringLiteral("recentFiles"),
                                         QStringList());
                    rebuildRecentMenu();
                });
    } else {
        recentMenu_->addAction(QStringLiteral("(empty)"))->setEnabled(false);
    }
}

void MainWindow::openTestTarget(int64_t w, int64_t h,
                                const QString& cacheName) {
    QString dir =
        QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QDir().mkpath(dir);
    QString chart = dir + QStringLiteral("/") + cacheName;
    if (!QFileInfo::exists(chart)) {
        // Preserve a supported extension so the writer dispatch remains the
        // same while the incomplete file stays distinct from the cache key.
        const QString partial = chart + QStringLiteral(".part.png");
        QFile::remove(partial);
        const ModalJobResult generated = runModalIoJob(
            this, QStringLiteral("Create Test Target"),
            QStringLiteral("Generating %1 × %2 test target…").arg(w).arg(h),
            [partial, w, h](const DecodeProgress& progress, QString*) {
                writeTestChart(partial.toStdString(), w, h, progress);
                return true;
            });
        if (!generated.ok) {
            QFile::remove(partial);
            if (!generated.cancelled)
                QMessageBox::warning(this, QStringLiteral("Create Test Target"),
                                     generated.error);
            return;
        }
        if (!QFile::rename(partial, chart)) {
            QFile::remove(partial);
            QMessageBox::warning(
                this, QStringLiteral("Create Test Target"),
                QStringLiteral("Could not publish the generated test target."));
            return;
        }
    }
    openImagePath(chart);
}

void MainWindow::maybeOpenDefaultImage() {
    if (!QSettings().value(QStringLiteral("openTargetOnLaunch"), true).toBool())
        return;
    // Fast small chart at launch; bigger targets live in File menu.
    openTestTarget(1600, 1200, QStringLiteral("target_small.png"));
}

// Bins the ~500k-sample proxy buildHistProxy() already converted to working
// sRGB, so a load reads and colour-converts the source once, not twice (and
// never runs the profile transform over every pixel).
void MainWindow::computeHistograms() {
    if (histProxy_.empty() || histProxyN_ == 0) {
        for (auto& h : histograms_) h.assign(128, 0.0f);
        return;
    }
    binHistograms(histProxy_.data(), histProxyN_, histProxyCh_, histograms_);
}

// Convert the native samples collected during decode to the display-space
// histogram proxy; the staged histograms replay base ops over copies of it.
void MainWindow::buildHistProxy() {
    histProxy_.clear();
    histProxyN_ = 0;
    histProxyCh_ = 0;
    if (!doc_ || !doc_->isLoaded()) return;
    const auto snap = doc_->snapshot();
    if (!snap || !snap->store) return;
    const ImageInfo& info = snap->info;
    const int ch = info.channels;
    histProxy_ = sourceHistogramProxy(*snap);
    histProxyN_ = static_cast<int64_t>(histProxy_.size() / ch);
    histProxyCh_ = ch;
}

void MainWindow::binHistograms(const float* px, int64_t n, int ch,
                               std::array<std::vector<float>, 4>& out) {
    for (auto& h : out) h.assign(128, 0.0f);
    auto bin = [](float v) {
        return std::min(127, static_cast<int>(std::clamp(v, 0.0f, 1.0f) *
                                              128.0f));
    };
    for (int64_t i = 0; i < n; ++i) {
        const float* p = px + i * ch;
        if (ch >= 3) {
            float y = 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
            out[0][static_cast<size_t>(bin(y))] += 1.0f;
            for (int c = 0; c < 3; ++c)
                out[static_cast<size_t>(c) + 1][static_cast<size_t>(bin(p[c]))] +=
                    1.0f;
        } else {
            int b = bin(p[0]);
            for (auto& h : out) h[static_cast<size_t>(b)] += 1.0f;
        }
    }
    // sqrt scaling, matching computeHistograms().
    for (auto& h : out) {
        float mx = 1e-6f;
        for (float v : h) mx = std::max(mx, v);
        for (float& v : h) v = std::sqrt(v / mx);
    }
}

// Replay the base develop over the proxy, snapshotting between contiguous
// stages so each editor shows the image ENTERING it: Levels backdrop = after
// Tone, Curves backdrop = after Tone+Levels, Output = after the full develop.
void MainWindow::computeStagedHistograms() {
    if (histProxy_.empty() || histProxyN_ == 0) return;
    const int ch = histProxyCh_;
    const int64_t n = histProxyN_;
    const int pc = static_cast<int>(n);
    std::vector<float> buf = histProxy_;
    if (stack_ && !stack_->pointOps.isIdentity()) {
        const BasePointOps& ops = stack_->pointOps;
        using S = BasePointOps::BaseStage;
        if (ops.lookVersion >= 2) {
            ops.applyStage(buf.data(), pc, ch, S::Tone);
            binHistograms(buf.data(), n, ch, histLevelsIn_);
            ops.applyStage(buf.data(), pc, ch, S::Levels);
            binHistograms(buf.data(), n, ch, histCurvesIn_);
            ops.applyStage(buf.data(), pc, ch, S::Curves);
            ops.applyStage(buf.data(), pc, ch, S::Finish);
            binHistograms(buf.data(), n, ch, histOutput_);
        } else {
            // Legacy (v1) presets run the interleaved apply() with no clean
            // stage boundaries; show the source under Levels/Curves and the
            // true developed output so at least Output matches the render.
            binHistograms(buf.data(), n, ch, histLevelsIn_);
            histCurvesIn_ = histLevelsIn_;
            ops.apply(buf.data(), pc, ch);
            binHistograms(buf.data(), n, ch, histOutput_);
        }
    } else {
        binHistograms(buf.data(), n, ch, histLevelsIn_);
        histCurvesIn_ = histLevelsIn_;
        histOutput_ = histLevelsIn_;
    }
    if (levelsW_) levelsW_->setHistograms(histLevelsIn_);
    if (curveW_) curveW_->setHistograms(histCurvesIn_);
    if (outputHist_) outputHist_->setHistograms(histOutput_);
}

json MainWindow::stackJson() const {
    json root;
    root["name"] = "Grain Studio session";
    root["version"] = "1.0";
    if (!baseJson_.empty()) {
        // GUI sessions render with the reordered contiguous stages so the
        // chained histograms match the render; loaded legacy presets keep
        // the version they were saved with (baseLookVersion_).
        json b = baseJson_;
        b["lookVersion"] = baseLookVersion_;
        root["base"] = b;
    }
    json arr = json::array();
    for (const UiLayer& l : layers_) {
        json jl;
        jl["type"] = l.type;
        jl["parameters"] = l.params;
        jl["opacity"] = l.opacity;
        jl["blendMode"] = l.blendMode;
        jl["enabled"] = l.enabled;
        jl["input"] = l.input;
        if (l.shadows != 1.0) jl["shadows"] = l.shadows;
        if (l.highlights != 1.0) jl["highlights"] = l.highlights;
        if (l.chGain[0] != 1.0 || l.chGain[1] != 1.0 || l.chGain[2] != 1.0)
            jl["channelGains"] = json::array(
                {l.chGain[0], l.chGain[1], l.chGain[2]});
        if (!l.blendIfDefault()) {
            jl["blendIf"]["this"] =
                json::array({l.blendIfThis[0], l.blendIfThis[1],
                             l.blendIfThis[2], l.blendIfThis[3]});
            jl["blendIf"]["underlying"] =
                json::array({l.blendIfUnder[0], l.blendIfUnder[1],
                             l.blendIfUnder[2], l.blendIfUnder[3]});
        }
        arr.push_back(jl);
    }
    root["grainLayers"] = arr;
    return root;
}

void MainWindow::setPreviewLight(PreviewLight light, const QString& text,
                                 int progress) {
    if (light == PreviewLight::Amber) {
        if (!previewElapsed_.isValid()) previewElapsed_.start();
        diagnosticTimer_->start();
    } else {
        if (diagnosticTimer_->isActive() && previewElapsed_.isValid())
            previewDurationMs_ = previewElapsed_.elapsed();
        diagnosticTimer_->stop();
    }
    // Viewport status also feeds the single-line diagnostics footer.
    const StatusLight sl = light == PreviewLight::Green  ? StatusLight::Green
                           : light == PreviewLight::Amber ? StatusLight::Amber
                                                          : StatusLight::Red;
    viewport_->setStatus(statusColor(sl), text, progress);
    refreshDiagnosticLine();
}

void MainWindow::refreshDiagnosticLine() {
    QString text;
    const auto view = viewport_->currentView();
    if (doc_ && doc_->isLoaded() && view.valid()) {
        text = QStringLiteral("Preview %1 × %2 · 1:%3")
                   .arg(view.outW).arg(view.outH).arg(view.step);
        const qint64 ms = diagnosticTimer_->isActive() && previewElapsed_.isValid()
                              ? previewElapsed_.elapsed() : previewDurationMs_;
        if (previewStatusText_.contains(QStringLiteral("cached")) && !diagnosticTimer_->isActive())
            text += QStringLiteral(" · cached");
        else if (ms >= 0)
            text += QStringLiteral(" · %1 s").arg(ms / 1000.0, 0, 'f', 1);
    }
    renderStatus_->setText(text);
    renderStatus_->setToolTip(text);
}

std::string MainWindow::prefixDumpFor(int lastIncl) const {
    json j = stackJson();
    json layers = j.value("grainLayers", json::array());
    json arr = json::array();
    for (int i = 0; i <= lastIncl && i < static_cast<int>(layers.size()); ++i)
        arr.push_back(layers[i]);
    j["grainLayers"] = arr;
    return j.dump();
}

void MainWindow::rebuildSuffixStack() {
    if (!lockedBake_) return;
    json j = stackJson();
    json layers = j.value("grainLayers", json::array());
    json arr = json::array();
    for (int i = lockedLayer_ + 1; i < static_cast<int>(layers.size()); ++i)
        arr.push_back(layers[i]);
    json sj;
    sj["name"] = "locked-suffix";
    sj["grainLayers"] = arr; // no base: it is baked into the checkpoint
    lockedBake_->suffixStack =
        std::make_shared<GrainStack>(loadStackFromJson(sj.dump()));
    lockedBake_->cacheUsable = canUseLockedCheckpoint(
        *lockedBake_->prefixStack, *lockedBake_->suffixStack,
        lockedBake_->originalSnapshot->info);
}

std::shared_ptr<ImageDocument> MainWindow::renderDoc() const {
    return (lockedBake_ && lockedBake_->cacheUsable)
               ? lockedBake_->stageDocument
               : doc_;
}

std::shared_ptr<const GrainStack> MainWindow::renderStack() const {
    return (lockedBake_ && lockedBake_->cacheUsable)
               ? lockedBake_->suffixStack
               : stack_;
}

void MainWindow::discardLock(const QString& why) {
    if (lockedLayer_ < 0 && !lockedBake_) return;
    lockedLayer_ = -1;
    lockedBake_.reset();
    if (!why.isEmpty()) statusBar()->showMessage(why, 6000);
}

void MainWindow::toggleLockAt(int layerIndex) {
    if (lockedLayer_ == layerIndex && lockedBake_) {
        discardLock(QStringLiteral("Render lock removed"));
        ++stackRev_;
        previewCache_.clear();
        updateFlowDiagram();
        schedulePreview();
        return;
    }
    if (!doc_ || !doc_->isLoaded() || baking_.load() || exporting_.load())
        return;
    if (layerIndex < 0 || layerIndex >= static_cast<int>(layers_.size()))
        return;
    // Bake the stack up to and including this layer: one export-exact
    // streamed render into a 16-bit checkpoint file.
    const std::string prefixJson = prefixDumpFor(layerIndex);
    std::shared_ptr<const GrainStack> bakeStack;
    try {
        bakeStack =
            std::make_shared<GrainStack>(loadStackFromJson(prefixJson));
    } catch (const std::exception&) {
        return;
    }
    const auto snapshot = doc_->snapshot();
    if (!snapshot) return;
    const LockedBakeKey bakeKey =
        lockedBakeKey(*doc_, prefixJson, bakeStack->pointOps.lookVersion);
    std::shared_ptr<LockedBakeArtifact> artifact;
    try {
        artifact = std::make_shared<LockedBakeArtifact>(
            QStandardPaths::writableLocation(QStandardPaths::AppDataLocation));
    } catch (const std::exception& e) {
        statusBar()->showMessage(QStringLiteral("Lock bake failed: %1")
                                     .arg(QString::fromUtf8(e.what())),
                                 8000);
        return;
    }
    const QString bakePath = artifact->path();
    discardLock({}); // any previous bake is superseded
    baking_.store(true);
    setPreviewLight(PreviewLight::Amber,
                    QStringLiteral("baking locked render…"), 0);
    auto doc = doc_;
    launchOwnedJob([this, doc, snapshot, bakeStack, bakePath, bakeKey,
                    artifact, layerIndex] {
        QString err;
        try {
            // Bake from the immutable source snapshot (never by reopening
            // the file): the lock means exactly these pixels.
            auto reader = openSnapshotReader(snapshot);
            const ImageInfo& info = reader->info();
            WriterOptions wopt;
            wopt.bitDepth = 16;
            wopt.compression = "zip";
            wopt.icc = info.icc;
            auto writer = openWriter(bakePath.toStdString(), info.width,
                                     info.height, info.channels, wopt);
            ColorManager cm(info.icc, info.channels);
            PipelineOptions opt;
            opt.progress = [this](int64_t done, int64_t total) {
                int p = static_cast<int>(100 * done /
                                         std::max<int64_t>(1, total));
                QMetaObject::invokeMethod(
                    this,
                    [this, p] {
                        setPreviewLight(
                            PreviewLight::Amber,
                            QStringLiteral("baking locked render…"), p);
                    },
                    Qt::QueuedConnection);
            };
            applyGrain(*reader, *writer, *bakeStack, cm, opt);
            writer->finish();
        } catch (const std::exception& e) {
            err = QString::fromUtf8(e.what());
        }
        QMetaObject::invokeMethod(
            this,
            [this, err, bakePath, bakeKey, artifact, doc, snapshot, bakeStack,
             layerIndex] {
                baking_.store(false);
                if (!err.isEmpty()) {
                    setPreviewLight(PreviewLight::Red,
                                    QStringLiteral("lock bake failed"));
                    statusBar()->showMessage(
                        QStringLiteral("Lock bake failed: %1").arg(err),
                        8000);
                    return;
                }
                // Document, decoder, colour policy, look version and prefix
                // must all still name the exact submitted source snapshot.
                if (!doc_ || !stack_ || layerIndex >= static_cast<int>(layers_.size()) ||
                    lockedBakeKey(*doc_, prefixDumpFor(layerIndex),
                                  stack_->pointOps.lookVersion) != bakeKey) {
                    statusBar()->showMessage(
                        QStringLiteral(
                            "Layers changed during bake — lock discarded"),
                        6000);
                    schedulePreview();
                    return;
                }
                auto baked = std::make_shared<ImageDocument>();
                QString derr;
                if (!baked->load(bakePath, &derr)) {
                    setPreviewLight(PreviewLight::Red,
                                    QStringLiteral("lock bake failed"));
                    return;
                }
                lockedLayer_ = layerIndex;
                lockedBake_ = std::make_shared<LockedBakeState>();
                lockedBake_->key = bakeKey;
                lockedBake_->layerIndex = layerIndex;
                lockedBake_->sourceDocument = doc;
                lockedBake_->originalSnapshot = snapshot;
                lockedBake_->stageDocument = std::move(baked);
                lockedBake_->prefixStack = bakeStack;
                rebuildSuffixStack();
                ++stackRev_;
                previewCache_.clear();
                updateFlowDiagram();
                statusBar()->showMessage(
                    lockedBake_->cacheUsable
                        ? QStringLiteral("Render locked — exact checkpoint cached")
                        : QStringLiteral("Render locked — full plan retained for exactness"),
                    6000);
                schedulePreview();
            },
            Qt::QueuedConnection);
    }, [this](const QString& error) {
        QMetaObject::invokeMethod(
            this,
            [this, error] {
                baking_.store(false);
                setPreviewLight(PreviewLight::Red,
                                QStringLiteral("lock bake failed"));
                statusBar()->showMessage(
                    QStringLiteral("Lock bake failed: %1").arg(error), 8000);
            },
            Qt::QueuedConnection);
    });
}

void MainWindow::rebuildStack() {
    try {
        stack_ = std::make_shared<GrainStack>(loadStackFromJson(stackJson().dump()));
        recordEdit();
        if (lockedLayer_ >= 0) {
            if (lockedLayer_ >= static_cast<int>(layers_.size()) ||
                !lockedBake_ ||
                prefixDumpFor(lockedLayer_) !=
                    lockedBake_->key.canonicalPrefix)
                discardLock(QStringLiteral(
                    "Render lock discarded — layers at or below it changed"));
            else
                rebuildSuffixStack();
        }
        ++stackRev_;
        previewCache_.clear();
        updateFlowDiagram();
        if (histDebounce_) histDebounce_->start(); // refresh chained histograms
        schedulePreview();
    } catch (const std::exception& e) {
        setPreviewLight(PreviewLight::Red,
                        QStringLiteral("stack error — preview is stale"));
        statusBar()->showMessage(
            QStringLiteral("Preset error: %1").arg(QString::fromUtf8(e.what())),
            5000);
    }
}

void MainWindow::queueLivePreview() {
    // Start only once per interval. Restarting a single-shot timer on every
    // 60/120 Hz pointer event would postpone it forever until release.
    if (liveEditDebounce_ && !liveEditDebounce_->isActive())
        liveEditDebounce_->start();
}

void MainWindow::rebuildLiveStack() {
    try {
        stack_ =
            std::make_shared<GrainStack>(loadStackFromJson(stackJson().dump()));
        // A changed locked prefix cannot safely use the cached checkpoint.
        // Discarding it here makes the live frame reflect the dragged value.
        if (lockedLayer_ >= 0) {
            if (lockedLayer_ >= static_cast<int>(layers_.size()) ||
                !lockedBake_ ||
                prefixDumpFor(lockedLayer_) != lockedBake_->key.canonicalPrefix)
                discardLock(QStringLiteral(
                    "Render lock discarded — layers at or below it changed"));
            else
                rebuildSuffixStack();
        }
        ++stackRev_;
        previewCache_.clear();
        // The ordinary 120 ms navigation debounce deliberately waits for
        // motion to stop. A live control gesture is already rate-limited by
        // liveEditDebounce_, so render this sample now; otherwise a steady
        // drag would perpetually restart the navigation timer and still look
        // commit-only.
        schedulePreview();
        debounce_->stop();
        startRender();
    } catch (const std::exception& e) {
        setPreviewLight(PreviewLight::Red,
                        QStringLiteral("stack error — preview is stale"));
        statusBar()->showMessage(
            QStringLiteral("Preset error: %1").arg(QString::fromUtf8(e.what())),
            5000);
    }
}

void MainWindow::dragEnterEvent(QDragEnterEvent* e) {
    if (!droppedFile(e->mimeData()).isEmpty()) e->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent* e) {
    QString path = droppedFile(e->mimeData());
    if (path.isEmpty()) return;
    e->acceptProposedAction();
    if (QFileInfo(path).suffix().toLower() == QStringLiteral("json"))
        loadPresetPath(path);
    else
        openImagePath(path);
}

void MainWindow::loadPreset() {
    QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("Load Preset"),
        QDir::current().filePath(QStringLiteral("presets")),
        QStringLiteral("Grain presets (*.json)"));
    if (!path.isEmpty()) loadPresetPath(path);
}

bool MainWindow::loadPresetPath(const QString& path) {
    try {
        std::ifstream f(path.toStdString());
        json root = json::parse(f);
        loadStackFromJson(root.dump()); // validate before adopting
        std::vector<UiLayer> next;
        for (const auto& jl : root.at("grainLayers")) {
            UiLayer l;
            l.type = jl.at("type").get<std::string>();
            l.params = jl.value("parameters", json::object());
            double op = jl.value("opacity", 1.0);
            l.opacity = op > 1.0 ? op / 100.0 : op;
            // Mirror core/stack.cpp's defaultBlend exactly: the engine
            // defaults highPass to overlay when blendMode is omitted, not
            // the generic "add" every other layer type gets.
            l.blendMode = jl.value(
                "blendMode", l.type == "halation"   ? std::string("screen")
                            : l.type == "highPass" ? std::string("overlay")
                                                    : std::string("add"));
            l.enabled = jl.value("enabled", true);
            l.input = jl.value("input", isTapType(l.type)
                                            ? std::string("composite")
                                            : std::string("original"));
            l.shadows = jl.value("shadows", 1.0);
            l.highlights = jl.value("highlights", 1.0);
            if (jl.contains("channelGains") && jl["channelGains"].is_array() &&
                jl["channelGains"].size() == 3)
                for (int c = 0; c < 3; ++c)
                    l.chGain[c] = jl["channelGains"][c].get<double>();
            if (jl.contains("blendIf")) {
                auto readRamp = [&](const char* key, double* dst) {
                    if (jl["blendIf"].contains(key) &&
                        jl["blendIf"][key].is_array() &&
                        jl["blendIf"][key].size() == 4)
                        for (int i = 0; i < 4; ++i) {
                            double v = jl["blendIf"][key][i].get<double>();
                            dst[i] = v > 1.0 ? v / 255.0 : v;
                        }
                };
                readRamp("this", l.blendIfThis);
                readRamp("underlying", l.blendIfUnder);
            }
            next.push_back(std::move(l));
        }
        layers_ = std::move(next);
        baseJson_ = root.value("base", json::object());
        // Honour a preset's saved look version; a legacy preset with base ops
        // but no version stays on the old interleaved order so it reproduces.
        baseLookVersion_ =
            baseJson_.value("lookVersion", baseJson_.empty() ? 2 : 1);
        baseJson_.erase("lookVersion"); // kept out of baseJson_; re-injected in stackJson
        rebuildBaseEditor();
        refreshLayerList(0);
        rebuildStack();
        statusBar()->showMessage(
            QStringLiteral("Loaded preset %1").arg(QFileInfo(path).fileName()),
            4000);
        return true;
    } catch (const std::exception& e) {
        QMessageBox::warning(this, QStringLiteral("Load Preset"),
                             QString::fromUtf8(e.what()));
        return false;
    }
}

void MainWindow::savePreset() {
    QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("Save Preset"),
        QDir::current().filePath(QStringLiteral("presets/my_preset.json")),
        QStringLiteral("Grain presets (*.json)"));
    if (path.isEmpty()) return;
    try {
        saveFileAtomically(path, QByteArray::fromStdString(stackJson().dump(2) + "\n"));
        statusBar()->showMessage(QStringLiteral("Preset saved"), 3000);
    } catch (const std::exception& e) {
        QMessageBox::warning(this, QStringLiteral("Save Preset failed"),
                             QString::fromUtf8(e.what()));
    }
}

void MainWindow::addLayer(const std::string& type) {
    UiLayer l;
    l.type = type;
    if (layerTypeUsesSeed(type))
        l.params["seed"] = QRandomGenerator::global()->bounded(1, 1000000);
    if (isTapType(type)) l.input = "composite";
    if (type == "highPass") {
        l.params["radius"] = 8;
        l.params["amount"] = 1.0;
        l.blendMode = "overlay";
    } else if (type == "invert") {
        l.params["amount"] = 1.0;
    } else if (type == "gradientMap") {
        l.params["midPos"] = 0.5;
    }
    if (type == "filmGrain") {
        l.params["stockProfile"] = "kodakPortra400";
        l.params["iso"] = 400;
    } else if (type == "waveletNoise") {
        l.params["featureSize"] = 3.0;
        l.params["octaves"] = 3;
        l.opacity = 0.5;
    } else if (type == "gaborNoise") {
        l.params["featureSize"] = 6.0;
        l.params["frequency"] = 0.35;
        l.opacity = 0.5;
    } else if (type == "cellularNoise") {
        l.params["cellSize"] = 8.0;
        l.params["feature"] = "f2f1";
        l.opacity = 0.5;
    } else if (type == "physicalGrain") {
        l.params["grainSize"] = 2.2;
        l.params["sizeVariation"] = 0.25;
        l.params["samples"] = 6;
    } else if (type == "stochastic") {
        l.params["density"] = 0.4;
        l.params["discSizeMin"] = 1.0;
        l.params["discSizeMax"] = 8.0;
        l.opacity = 0.5;
    } else if (type == "spectral") {
        l.params["spectrumType"] = "blue";
        l.params["freqLow"] = 0.05;
        l.params["freqHigh"] = 0.5;
        l.opacity = 0.5;
    } else if (type == "crystal") {
        l.params["grainSize"] = 1.6;
        l.params["layers"] = 6;
        l.params["filling"] = 0.5;
        l.opacity = 0.7;
    } else if (type == "halation") {
        l.params["threshold"] = 0.65;
        l.params["radius"] = 600;
        l.params["strength"] = 0.6;
        l.blendMode = "screen";
    } else if (type == "pointillist") {
        l.params["markType"] = "dot";
        l.params["spacingMin"] = 3;
        l.params["spacingMax"] = 20;
        l.params["colorMode"] = "image";
        l.opacity = 1.0;
    } else if (type == "inkStipple") {
        l.params["blurRadius"] = 0; // pre-blur off by default
        l.params["lift"] = 0.35;
        l.params["minRadius"] = 1.5;
        l.opacity = 1.0;
    } else if (type == "voronoiStipple") {
        l.params["spacing"] = 16;
        l.params["iterations"] = 8;
        l.params["placement"] = "adaptive"; // LBG: count adapts too
        l.opacity = 1.0;
    } else if (type == "blur") {
        l.params["mode"] = "gaussian";
        l.params["radius"] = 6;
        l.opacity = 1.0;
    } else if (type == "saltPepper") {
        l.params["amount"] = 0.03;
        l.params["balance"] = 0.5;
        l.opacity = 1.0;
    }
    layers_.push_back(std::move(l));
    refreshLayerList(static_cast<int>(layers_.size()) - 1);
    rebuildStack();
}

void MainWindow::removeLayer() {
    if (layerPanel_) layerPanel_->setResetAction(QString(), {});
    int row = selectedLayer_;
    if (row < 0 || row >= static_cast<int>(layers_.size())) return;
    layers_.erase(layers_.begin() + row);
    refreshLayerList(std::min(row, static_cast<int>(layers_.size()) - 1));
    rebuildStack();
}

void MainWindow::moveLayer(int delta) {
    int row = selectedLayer_;
    int to = row + delta;
    if (row < 0 || to < 0 || to >= static_cast<int>(layers_.size())) return;
    std::swap(layers_[static_cast<size_t>(row)], layers_[static_cast<size_t>(to)]);
    refreshLayerList(to);
    rebuildStack();
}


void MainWindow::refreshLayerList(int selectRow) {
    selectedLayer_ =
        std::clamp(selectRow, -1, static_cast<int>(layers_.size()) - 1);
    updateFlowDiagram();
    rebuildEditor();
}

void MainWindow::updateFlowDiagram() {
    if (!flow_) return;
    std::vector<FlowDiagram::Item> items;
    if (!baseJson_.empty())
        items.push_back({QStringLiteral("base adjustments"),
                         FlowDiagram::Kind::Inline, false, true});
    for (size_t i = 0; i < layers_.size(); ++i) {
        const UiLayer& l = layers_[i];
        FlowDiagram::Item it;
        it.name = prettyLayerName(l.type);
        it.kind = isAdjustmentType(l.type) ? FlowDiagram::Kind::Adjustment
                  : isTapType(l.type)        ? FlowDiagram::Kind::Tap
                                             : FlowDiagram::Kind::Inline;
        it.checkpoint = l.input == "composite";
        it.enabled = l.enabled;
        it.gated = !l.blendIfDefault();
        it.locked = static_cast<int>(i) == lockedLayer_ && lockedBake_ != nullptr;
        // The lock bakes everything up to and including this layer to a
        // checkpoint on disk, which is worth doing above ANY expensive stack —
        // not just a Voronoi solve. The baking, the automatic discard when
        // something below changes, and the handoff of the baked result are all
        // layer-type agnostic already.
        it.lockable = true;
        it.layerIndex = static_cast<int>(i);
        items.push_back(std::move(it));
    }
    flow_->setItems(std::move(items));
    flow_->setSelectedLayer(selectedLayer_);
}

void MainWindow::rebuildEditor() {
    // Drop the previous editor widgets.
    while (QLayoutItem* it = editorLayout_->takeAt(0)) {
        delete it->widget();
        delete it;
    }
    int row = selectedLayer_;
    if (row < 0 || row >= static_cast<int>(layers_.size())) {
        if (layerPanel_)
            layerPanel_->setTitle(QStringLiteral("LAYER SETTINGS"));
        auto* empty =
            new QLabel(QStringLiteral("Select a layer in Signal Flow."));
        empty->setStyleSheet(QStringLiteral("color:#787878;"));
        empty->setWordWrap(true);
        editorLayout_->addWidget(empty);
        editorLayout_->addStretch(1);
        return;
    }
    UiLayer& l = layers_[static_cast<size_t>(row)];

    // The panel header names the layer, so the model's own controls need no
    // section header of their own and sit at the top where the work happens.
    if (layerPanel_) layerPanel_->setTitle(prettyLayerName(l.type).toUpper());
    if (layerPanel_) layerPanel_->setResetAction(
        QStringLiteral("Reset %1 sliders").arg(prettyLayerName(l.type)), [this] {
            // Keep stock, model options, routing and seed; reset the visible
            // numeric controls to their own (possibly stock-dependent) defaults.
            for (auto* control : editorHost_->findChildren<NumericControl*>()) {
                if (!control->isEnabled()) continue;
                control->setValue(control->spec().def);
                control->valueLive(control->spec().def);
            }
            if (liveEditDebounce_) liveEditDebounce_->stop();
            rebuildStack();
        });

    // Capability table — the single source of truth that replaces the five
    // early returns this function used to have. Grouping mirrors what the
    // engine actually does per layer in processBand(): run the generator,
    // weight its output per pixel, mix it in uniformly, seed its randomness.
    const bool isAdj = isAdjustmentType(l.type);
    const bool replacementStyle = l.type == "pointillist" ||
                                  l.type == "inkStipple" ||
                                  l.type == "voronoiStipple";
    const bool deterministic = l.type == "halation" || l.type == "blur";
    // Input routing IS universal: splitIntoPasses() tests fromComposite for
    // every layer with no adjustment check, so routing an adjustment from the
    // composite really does open a new pass.
    const bool hasInput = true;
    const bool hasBlendMode = !isAdj; // blendMode is unread on the adj path
    const bool hasResponse = !isAdj && !replacementStyle && !deterministic;
    const bool hasSeed = !isAdj && !deterministic;

    auto* box = new QWidget;
    auto* form = new QFormLayout(box);
    form->setContentsMargins(0, 0, 0, 0);
    form->setLabelAlignment(Qt::AlignRight);

    // Descriptor-driven numeric row. The control is built from the model's
    // ParameterSpec (range, precision, step, reset value), shows the exact
    // stored value (the effective default when the key is absent - never
    // pre-rounded or clamped). Drag values feed a throttled draft preview;
    // release commits the final value as one undo edit.
    // `effectiveDefault` overrides the descriptor default for controls whose
    // neutral value depends on other state (a film stock); `absentValue`
    // overrides only what is shown when the key is absent.
    auto addNumeric = [this, &l, form](const QString& label, const char* model,
                                       const char* key, const char* variant = "",
                                       std::optional<double> effectiveDefault = std::nullopt,
                                       std::optional<double> absentValue = std::nullopt,
                                       std::optional<double> shownValue = std::nullopt) {
        const ParameterSpec* found = findParameterSpec(model, key, variant);
        if (!found) {
            qWarning("no ParameterSpec for %s.%s[%s]", model, key, variant);
            return static_cast<NumericControl*>(nullptr);
        }
        ParameterSpec spec = *found;
        if (effectiveDefault) spec.def = *effectiveDefault;
        // `absentValue` is what is SHOWN when the key is not stored (a legacy
        // fallback); Reset still goes to spec.def. `shownValue`, when given,
        // replaces the stored value in the DISPLAY only (the value the engine
        // will actually use); nothing is written until the user commits.
        auto* control = new NumericControl(
            spec, shownValue ? *shownValue
                             : pval(l.params, key, absentValue.value_or(spec.def)));
        auto write = [&l, key, spec](double v) {
            l.params[key] = parameterJsonValue(spec, v);
        };
        connect(control, &NumericControl::valueLive, this,
                [this, write](double v) {
                    write(v);
                    queueLivePreview();
                });
        connect(control, &NumericControl::valueCommitted, this,
                [this, write](double v) {
                    if (liveEditDebounce_) liveEditDebounce_->stop();
                    write(v);
                    rebuildStack();
                });
        form->addRow(label, control);
        return control;
    };

    // Numeric row whose value lives outside l.params (a layer field or a
    // computed component). The control comes from the descriptor; the caller
    // supplies the current value and a writer callback. Live writes are
    // previewed at a bounded rate; release performs the persistent rebuild.
    auto addNumericField = [this, form](const QString& label, const char* model,
                                        const char* key, double value,
                                        std::function<void(double)> onCommit) {
        const ParameterSpec* spec = findParameterSpec(model, key);
        if (!spec) {
            qWarning("no ParameterSpec for %s.%s", model, key);
            return;
        }
        auto* control = new NumericControl(*spec, value);
        connect(control, &NumericControl::valueLive, this,
                [this, onCommit](double v) {
                    onCommit(v);
                    queueLivePreview();
                });
        connect(control, &NumericControl::valueCommitted, this,
                [this, onCommit](double v) {
                    if (liveEditDebounce_) liveEditDebounce_->stop();
                    onCommit(v);
                    rebuildStack();
                });
        form->addRow(label, control);
    };
    // The common Opacity row (adjustment layers show it in their own branch).
    auto addOpacity = [&l, &addNumericField]() {
        addNumericField(QStringLiteral("Opacity"), "layer", "opacity", l.opacity,
                        [&l](double v) { l.opacity = v; });
    };
    // Per-channel grain gain: the descriptor key's last letter picks the channel.
    auto addChannelGain = [&l, &addNumericField](const QString& label,
                                                  const char* key) {
        const char suffix = key[std::strlen("channelGain.")];
        const int c = suffix == 'r' ? 0 : suffix == 'g' ? 1 : 2;
        addNumericField(label, "layer", key, l.chGain[c],
                        [&l, c](double v) { l.chGain[c] = v; });
    };

    if (l.type == "filmGrain") {
        // Resolve current profile defaults so unset params display correctly.
        FilmGrainParams defs;
        defs.stockProfile = l.params.value("stockProfile", std::string("custom"));
        FilmGrain::applyStockProfile(defs);

        auto* stock = new QComboBox;
        for (const char* s : kStockNames) stock->addItem(QString::fromUtf8(s));
        stock->setCurrentText(QString::fromStdString(defs.stockProfile));
        connect(stock, &QComboBox::currentTextChanged, this,
                [this, &l](const QString& s) {
                    l.params["stockProfile"] = s.toStdString();
                    // Let the profile drive its own defaults again.
                    l.params.erase("grainSize");
                    l.params.erase("grainSizePx");
                    l.params.erase("colorSaturation");
                    l.params.erase("amplitude");
                    rebuildStack();
                    QTimer::singleShot(0, this,
                                       [this] { rebuildEditor(); });
                });
        form->addRow(QStringLiteral("Stock"), stock);
        auto* isoControl = addNumeric(QStringLiteral("ISO"), "filmGrain", "iso");
        // Match the engine's source-resolution pitch, including legacy ISO
        // scaling and its 0.75-pixel floor. Merely opening a file/preset never
        // rewrites its values; the first size edit stores an explicit px pitch.
        const int64_t imageWidth = doc_ && doc_->isLoaded() ? doc_->info().width : 0;
        auto pitchFor = [&l, imageWidth](float um) {
            float pitch = um * static_cast<float>(imageWidth) / 36000.0f;
            const float iso = l.params.value("iso", 400.0f);
            pitch *= std::pow(std::max(iso, 25.0f) / 400.0f, 0.15f);
            return std::max(pitch, 0.75f);
        };
        auto roundedPx = [](double value) { return std::round(value * 1000.0) / 1000.0; };
        ParameterSpec pxSpec = *findParameterSpec("filmGrain", "grainSize");
        pxSpec.key = "grainSizePx";
        pxSpec.units = "px";
        pxSpec.min = 0.75;
        pxSpec.def = roundedPx(pitchFor(defs.grainSizeUm));
        pxSpec.max = std::max(64.0, pxSpec.def);
        pxSpec.engineMin = pxSpec.min;
        pxSpec.engineMax = pxSpec.max;
        const double explicitPx = l.params.value("grainSizePx", 0.0);
        const double legacyPx = pitchFor(l.params.value("grainSize", defs.grainSizeUm));
        auto* sizeControl = new NumericControl(pxSpec,
            explicitPx > 0 ? explicitPx : roundedPx(legacyPx));
        sizeControl->setObjectName(QStringLiteral("filmGrainSizePixels"));
        sizeControl->setEnabled(imageWidth > 0 || explicitPx > 0);
        if (!sizeControl->isEnabled())
            sizeControl->setToolTip(QStringLiteral("Open an image to show its grain size in pixels"));
        auto writeSize = [&l](double value) { l.params["grainSizePx"] = value; };
        connect(sizeControl, &NumericControl::valueLive, this, [this, writeSize](double value) {
            writeSize(value); queueLivePreview();
        });
        connect(sizeControl, &NumericControl::valueCommitted, this, [this, writeSize](double value) {
            if (liveEditDebounce_) liveEditDebounce_->stop();
            writeSize(value); rebuildStack();
        });
        auto refreshSize = [&l, sizeControl, pitchFor, roundedPx, defs](double) {
            sizeControl->setDefaultValue(roundedPx(pitchFor(defs.grainSizeUm)));
            if (l.params.value("grainSizePx", 0.0) <= 0)
                sizeControl->setValue(roundedPx(pitchFor(l.params.value("grainSize", defs.grainSizeUm))));
        };
        connect(isoControl, &NumericControl::valueLive, sizeControl, refreshSize);
        connect(isoControl, &NumericControl::valueCommitted, sizeControl, refreshSize);
        form->addRow(QStringLiteral("Grain size (px)"), sizeControl);
        addNumeric(QStringLiteral("Color saturation"), "filmGrain", "colorSaturation", "",
                   floatAsDecimal(defs.colorSaturation));
        addNumeric(QStringLiteral("Amplitude"), "filmGrain", "amplitude", "",
                   floatAsDecimal(defs.amplitude));
    } else if (l.type == "waveletNoise") {
        addNumeric(QStringLiteral("Feature size (px)"), "waveletNoise", "featureSize");
        addNumeric(QStringLiteral("Octaves"), "waveletNoise", "octaves");
        addNumeric(QStringLiteral("Lacunarity"), "waveletNoise", "lacunarity");
        addNumeric(QStringLiteral("Gain"), "waveletNoise", "gain");
        addNumeric(QStringLiteral("Amplitude"), "waveletNoise", "amplitude");
    } else if (l.type == "gaborNoise") {
        addNumeric(QStringLiteral("Feature size (px)"), "gaborNoise", "featureSize");
        addNumeric(QStringLiteral("Stripe frequency"), "gaborNoise", "frequency");
        addNumeric(QStringLiteral("Angle (°)"), "gaborNoise", "angle");
        addNumeric(QStringLiteral("Direction spread"), "gaborNoise", "orientationSpread");
        addNumeric(QStringLiteral("Impulses / cell"), "gaborNoise", "impulses");
        addNumeric(QStringLiteral("Amplitude"), "gaborNoise", "amplitude");
    } else if (l.type == "cellularNoise") {
        // No row set depends on these, so they need no editor rebuild — and
        // so cannot hit the delete-the-emitting-combo trap.
        auto cellStr = [&l](const char* key, const char* def) {
            return QString::fromStdString(l.params.value(key, std::string(def)));
        };
        auto setCellStr = [this, &l](const char* key) {
            return [this, &l, key](const QString& v) {
                l.params[key] = v.toStdString();
                rebuildStack();
            };
        };
        auto* feat = new QComboBox;
        feat->addItems({QStringLiteral("f2f1"), QStringLiteral("f1"),
                        QStringLiteral("f2")});
        feat->setCurrentText(cellStr("feature", "f2f1"));
        feat->setToolTip(QStringLiteral(
            "f2f1: cell walls — the crazed web.\nf1: rounded blobs around "
            "each point.\nf2: softer overlapping pools."));
        connect(feat, &QComboBox::currentTextChanged, this,
                setCellStr("feature"));
        form->addRow(QStringLiteral("Feature"), feat);
        auto* met = new QComboBox;
        met->addItems({QStringLiteral("euclidean"), QStringLiteral("manhattan"),
                       QStringLiteral("chebyshev")});
        met->setCurrentText(cellStr("metric", "euclidean"));
        connect(met, &QComboBox::currentTextChanged, this,
                setCellStr("metric"));
        form->addRow(QStringLiteral("Metric"), met);
        addNumeric(QStringLiteral("Cell size (px)"), "cellularNoise", "cellSize");
        addNumeric(QStringLiteral("Jitter"), "cellularNoise", "jitter");
        addNumeric(QStringLiteral("Amplitude"), "cellularNoise", "amplitude");
    } else if (l.type == "physicalGrain") {
        addNumeric(QStringLiteral("Grain size (µm)"), "physicalGrain", "grainSize");
        addNumeric(QStringLiteral("Size variation"), "physicalGrain", "sizeVariation");
        // Monte Carlo samples per pixel. More is smoother and slower —
        // this is the model's whole cost control.
        addNumeric(QStringLiteral("Samples"), "physicalGrain", "samples");
        addNumeric(QStringLiteral("Softness"), "physicalGrain", "filterSigma");
        addNumeric(QStringLiteral("Amplitude"), "physicalGrain", "amplitude");
    } else if (l.type == "stochastic") {
        addNumeric(QStringLiteral("Density"), "stochastic", "density");
        addNumeric(QStringLiteral("Disc size min (px)"), "stochastic", "discSizeMin");
        addNumeric(QStringLiteral("Disc size max (px)"), "stochastic", "discSizeMax");
        auto* colorNoise = new QCheckBox;
        colorNoise->setChecked(l.params.value("colorNoise", false));
        connect(colorNoise, &QCheckBox::toggled, this, [this, &l](bool on) {
            l.params["colorNoise"] = on;
            rebuildStack();
        });
        form->addRow(QStringLiteral("Color noise"), colorNoise);
        addNumeric(QStringLiteral("Color amount"), "stochastic", "colorNoiseAmount");
        addNumeric(QStringLiteral("Amplitude"), "stochastic", "amplitude");
    } else if (l.type == "spectral") {
        auto* spec = new QComboBox;
        for (const char* s : kSpectrumNames) spec->addItem(QString::fromUtf8(s));
        spec->setCurrentText(QString::fromStdString(
            l.params.value("spectrumType", std::string("blue"))));
        connect(spec, &QComboBox::currentTextChanged, this,
                [this, &l](const QString& s) {
                    l.params["spectrumType"] = s.toStdString();
                    rebuildStack();
                });
        form->addRow(QStringLiteral("Spectrum"), spec);
        addNumeric(QStringLiteral("Custom exponent"), "spectral", "customExponent");
        addNumeric(QStringLiteral("Freq low (cy/px)"), "spectral", "freqLow");
        addNumeric(QStringLiteral("Freq high (cy/px)"), "spectral", "freqHigh");
        addNumeric(QStringLiteral("Anisotropy"), "spectral", "anisotropy");
        addNumeric(QStringLiteral("Angle (°)"), "spectral", "angle");
        auto* toneMod = new QCheckBox;
        toneMod->setChecked(l.params.value("amplitudeModulation", false));
        connect(toneMod, &QCheckBox::toggled, this, [this, &l](bool on) {
            l.params["amplitudeModulation"] = on;
            rebuildStack();
        });
        form->addRow(QStringLiteral("Tone-modulated"), toneMod);
        addNumeric(QStringLiteral("Amplitude"), "spectral", "amplitude");
    } else if (l.type == "crystal") {
        addNumeric(QStringLiteral("Crystal size (px)"), "crystal", "grainSize");
        addNumeric(QStringLiteral("Size variability"), "crystal", "variability");
        addNumeric(QStringLiteral("Emulsion layers"), "crystal", "layers"); // count: written as an integer
        addNumeric(QStringLiteral("Filling"), "crystal", "filling");
        addNumeric(QStringLiteral("Sensitivity (EV)"), "crystal", "sensitivity");
        addNumeric(QStringLiteral("Amplitude"), "crystal", "amplitude");
    } else if (l.type == "pointillist") {
        auto sval = [&l](const char* key, const char* def) {
            return QString::fromStdString(
                l.params.value(key, std::string(def)));
        };
        auto setStr = [this, &l](const char* key) {
            return [this, &l, key](const QString& s) {
                l.params[key] = s.toStdString();
                rebuildStack();
                // Deferred: the editor rebuild deletes the emitting combo.
                QTimer::singleShot(0, this, [this] { rebuildEditor(); });
            };
        };
        auto colorBtn = [this, &l](const char* key, double dr, double dg,
                                   double db) {
            auto* btn = new QPushButton;
            auto current = [&l, key, dr, dg, db] {
                if (l.params.contains(key) && l.params[key].is_array())
                    return QColor::fromRgbF(
                        l.params[key][0].get<double>(),
                        l.params[key][1].get<double>(),
                        l.params[key][2].get<double>());
                return QColor::fromRgbF(dr, dg, db);
            };
            QColor c = current();
            btn->setStyleSheet(QStringLiteral("background-color: %1; "
                                              "min-width: 60px;")
                                   .arg(c.name()));
            connect(btn, &QPushButton::clicked, this,
                    [this, &l, key, btn, current] {
                        QColor picked = pickColor(
                            current(), this);
                        if (!picked.isValid()) return;
                        l.params[key] = json::array({picked.redF(),
                                                     picked.greenF(),
                                                     picked.blueF()});
                        btn->setStyleSheet(
                            QStringLiteral("background-color: %1; "
                                           "min-width: 60px;")
                                .arg(picked.name()));
                        rebuildStack();
                    });
            return btn;
        };

        auto* markCombo = new QComboBox;
        markCombo->addItems({QStringLiteral("dot"), QStringLiteral("square"),
                             QStringLiteral("polygon"), QStringLiteral("line")});
        markCombo->setCurrentText(sval("markType", "dot"));
        connect(markCombo, &QComboBox::currentTextChanged, this,
                setStr("markType"));
        form->addRow(QStringLiteral("Mark type"), markCombo);
        QString mark = sval("markType", "dot");

        addNumeric(QStringLiteral("Size min (px)"), "pointillist", "sizeMin");
        addNumeric(QStringLiteral("Size max (px)"), "pointillist", "sizeMax");
        if (mark == "polygon")
            addNumeric(QStringLiteral("Vertices"), "pointillist", "vertices");
        if (mark != "dot") {
            addNumeric(QStringLiteral("Angle (°)"), "pointillist", "angle");
            addNumeric(QStringLiteral("Angle range (°)"), "pointillist", "angleRange");
        }
        // The legacy single "warp" seeds both bounds while they are absent;
        // Reset still returns to the descriptor default.
        const double legacyWarp = pval(l.params, "warp", 0);
        addNumeric(QStringLiteral("Warp min"), "pointillist", "warpMin", "",
                   std::nullopt, legacyWarp);
        addNumeric(QStringLiteral("Warp max"), "pointillist", "warpMax", "",
                   std::nullopt, legacyWarp);
        if (mark == "line") {
            addNumeric(QStringLiteral("Length min (px)"), "pointillist", "lengthMin");
            addNumeric(QStringLiteral("Length max (px)"), "pointillist", "lengthMax");
            addNumeric(QStringLiteral("Segments"), "pointillist", "segments");
            auto* radial = new QCheckBox;
            radial->setChecked(l.params.value("radial", false));
            connect(radial, &QCheckBox::toggled, this, [this, &l](bool on) {
                l.params["radial"] = on;
                rebuildStack();
            });
            form->addRow(QStringLiteral("Radial direction"), radial);
        }
        addNumeric(QStringLiteral("Spacing min (px)"), "pointillist", "spacingMin");
        addNumeric(QStringLiteral("Spacing max (px)"), "pointillist", "spacingMax");
        auto* invert = new QCheckBox;
        invert->setChecked(l.params.value("invertTone", false));
        connect(invert, &QCheckBox::toggled, this, [this, &l](bool on) {
            l.params["invertTone"] = on;
            rebuildStack();
        });
        form->addRow(QStringLiteral("Invert tone response"), invert);
        addNumeric(QStringLiteral("Phases"), "pointillist", "phases");

        auto* colorCombo = new QComboBox;
        colorCombo->addItems({QStringLiteral("image"), QStringLiteral("fixed"),
                              QStringLiteral("jitter"),
                              QStringLiteral("buckets"),
                              QStringLiteral("primaries")});
        colorCombo->setToolTip(QStringLiteral(
            "primaries: every mark rolls each RGB channel against the local "
            "color — pure-corner dots whose mixture repaints the image."));
        colorCombo->setCurrentText(sval("colorMode", "image"));
        connect(colorCombo, &QComboBox::currentTextChanged, this,
                setStr("colorMode"));
        form->addRow(QStringLiteral("Color mode"), colorCombo);
        if (sval("colorMode", "image") == QStringLiteral("fixed"))
            form->addRow(QStringLiteral("Mark color"),
                         colorBtn("markColor", 0.0, 0.0, 0.0));
        if (sval("colorMode", "image") == QStringLiteral("jitter"))
            addNumeric(QStringLiteral("Jitter"), "pointillist", "jitter");
        if (sval("colorMode", "image") == QStringLiteral("buckets")) {
            addNumeric(QStringLiteral("Hue buckets"), "pointillist", "buckets");
            addNumeric(QStringLiteral("Bucket saturation"), "pointillist", "bucketSaturation");
        }
        form->addRow(QStringLiteral("Background"),
                     colorBtn("background", 1.0, 1.0, 1.0));
        auto* overpaint = new QCheckBox;
        overpaint->setChecked(l.params.value("overpaint", false));
        connect(overpaint, &QCheckBox::toggled, this, [this, &l](bool on) {
            l.params["overpaint"] = on;
            rebuildStack();
        });
        form->addRow(QStringLiteral("Paint over photo"), overpaint);
    } else if (l.type == "inkStipple") {
        // Texturelabs-style chain: each row mirrors one smart filter.
        // The pre-blur is optional — off skips both convolution passes
        // and shrinks the layer's context margin.
        const bool preBlur = pval(l.params, "blurRadius", 0) > 0;
        auto* pb = new QCheckBox;
        pb->setChecked(preBlur);
        pb->setToolTip(QStringLiteral(
            "Smooth the source before thresholding (Texturelabs step 1). "
            "Off skips the blur entirely — faster, crisper dots."));
        connect(pb, &QCheckBox::toggled, this, [this, &l](bool on) {
            l.params["blurRadius"] = on ? 3.0 : 0.0;
            rebuildStack();
            QTimer::singleShot(0, this, [this] { rebuildEditor(); });
        });
        form->addRow(QStringLiteral("Pre-blur"), pb);
        if (preBlur)
            addNumeric(QStringLiteral("Blur radius (px)"), "inkStipple", "blurRadius");
        addNumeric(QStringLiteral("Shadow lift"), "inkStipple", "lift");
        auto svalNoise = [&l](const char* key, const char* def) {
            return QString::fromStdString(l.params.value(key, std::string(def)));
        };
        auto* noiseCombo = new QComboBox;
        noiseCombo->addItems({QStringLiteral("white"), QStringLiteral("blue"),
                              QStringLiteral("pink"), QStringLiteral("value")});
        noiseCombo->setCurrentText(svalNoise("noiseType", "white"));
        connect(noiseCombo, &QComboBox::currentTextChanged, this,
                [this, &l](const QString& s) {
                    l.params["noiseType"] = s.toStdString();
                    rebuildStack();
                    QTimer::singleShot(0, this,
                                       [this] { rebuildEditor(); });
                });
        form->addRow(QStringLiteral("Seed noise"), noiseCombo);
        QString nt = svalNoise("noiseType", "white");
        if (nt == QStringLiteral("pink") || nt == QStringLiteral("value"))
            addNumeric(QStringLiteral("Noise scale (px)"), "inkStipple", "noiseScale");
        addNumeric(QStringLiteral("Noise amount"), "inkStipple", "noiseAmount");
        addNumeric(QStringLiteral("Dot growth (px)"), "inkStipple", "minRadius");
        addNumeric(QStringLiteral("Ripple amount (px)"), "inkStipple", "rippleAmount");
        addNumeric(QStringLiteral("Ripple scale (px)"), "inkStipple", "rippleScale");
        addNumeric(QStringLiteral("Sharpen"), "inkStipple", "sharpen");
        auto svalInk = [&l](const char* key, const char* def) {
            return QString::fromStdString(l.params.value(key, std::string(def)));
        };
        auto* inkModeCombo = new QComboBox;
        inkModeCombo->addItems({QStringLiteral("fixed"), QStringLiteral("image"),
                                QStringLiteral("primaries")});
        inkModeCombo->setToolTip(QStringLiteral(
            "primaries: per-channel Hard Mix — every dot lands on a pure "
            "RGB-cube color (R/G/B/C/M/Y/black/white) and the dot mixture "
            "reconstructs the image, like the Photoshop stack with "
            "non-monochromatic noise."));
        inkModeCombo->setCurrentText(svalInk("inkMode", "fixed"));
        connect(inkModeCombo, &QComboBox::currentTextChanged, this,
                [this, &l](const QString& s) {
                    l.params["inkMode"] = s.toStdString();
                    rebuildStack();
                    QTimer::singleShot(0, this,
                                       [this] { rebuildEditor(); });
                });
        form->addRow(QStringLiteral("Ink color mode"), inkModeCombo);
        auto inkColorBtn = [this, &l](const char* key, double dr, double dg,
                                      double db) {
            auto* btn = new QPushButton;
            auto current = [&l, key, dr, dg, db] {
                if (l.params.contains(key) && l.params[key].is_array())
                    return QColor::fromRgbF(l.params[key][0].get<double>(),
                                            l.params[key][1].get<double>(),
                                            l.params[key][2].get<double>());
                return QColor::fromRgbF(dr, dg, db);
            };
            btn->setStyleSheet(QStringLiteral("background-color: %1; "
                                              "min-width: 60px;")
                                   .arg(current().name()));
            connect(btn, &QPushButton::clicked, this,
                    [this, &l, key, btn, current] {
                        QColor picked = pickColor(
                            current(), this);
                        if (!picked.isValid()) return;
                        l.params[key] = json::array({picked.redF(),
                                                     picked.greenF(),
                                                     picked.blueF()});
                        btn->setStyleSheet(
                            QStringLiteral("background-color: %1; "
                                           "min-width: 60px;")
                                .arg(picked.name()));
                        rebuildStack();
                    });
            return btn;
        };
        if (svalInk("inkMode", "fixed") == QStringLiteral("fixed"))
            form->addRow(QStringLiteral("Ink"),
                         inkColorBtn("ink", 0.0, 0.0, 0.0));
        form->addRow(QStringLiteral("Paper"),
                     inkColorBtn("paper", 1.0, 1.0, 1.0));
        auto* overpaintInk = new QCheckBox;
        overpaintInk->setChecked(l.params.value("overpaint", false));
        connect(overpaintInk, &QCheckBox::toggled, this, [this, &l](bool on) {
            l.params["overpaint"] = on;
            rebuildStack();
        });
        form->addRow(QStringLiteral("Ink over photo"), overpaintInk);
    } else if (l.type == "voronoiStipple") {
        // Secord/Bostock weighted Voronoi: dots relax toward darkness and
        // size themselves by the ink mass their cell captures — spacing
        // and radius carry tone together.
        auto svalP = [&l](const char* key, const char* def) {
            return QString::fromStdString(l.params.value(key, std::string(def)));
        };
        auto* placeCombo = new QComboBox;
        placeCombo->addItems(
            {QStringLiteral("relax"), QStringLiteral("adaptive")});
        placeCombo->setCurrentText(svalP("placement", "relax"));
        placeCombo->setToolTip(QStringLiteral(
            "relax: fixed dot grid settles toward darkness (Secord).\n"
            "adaptive: Linde-Buzo-Gray — overloaded cells split, starved "
            "cells vanish; dot COUNT carries tone beyond size."));
        connect(placeCombo, &QComboBox::currentTextChanged, this,
                [this, &l](const QString& v) {
                    l.params["placement"] = v.toStdString();
                    rebuildStack();
                    QTimer::singleShot(0, this, [this] { rebuildEditor(); });
                });
        form->addRow(QStringLiteral("Placement"), placeCombo);
        addNumeric(QStringLiteral("Spacing (px)"), "voronoiStipple", "spacing");
        if (svalP("placement", "relax") == QStringLiteral("adaptive"))
            addNumeric(QStringLiteral("Hysteresis"), "voronoiStipple", "hysteresis");
        addNumeric(QStringLiteral("Max radius (px)"), "voronoiStipple", "maxRadius");
        addNumeric(QStringLiteral("Relax iterations"), "voronoiStipple", "iterations");
        addNumeric(QStringLiteral("Samples / site"), "voronoiStipple", "samples");
        addNumeric(QStringLiteral("Dot scale"), "voronoiStipple", "dotScale");
        addNumeric(QStringLiteral("Min radius (px)"), "voronoiStipple", "minRadius");
        addNumeric(QStringLiteral("Jitter"), "voronoiStipple", "jitter");
        addNumeric(QStringLiteral("Tone gamma"), "voronoiStipple", "gamma");
        auto* invT = new QCheckBox;
        invT->setChecked(l.params.value("invertTone", false));
        invT->setToolTip(QStringLiteral(
            "Dots seek highlights instead of shadows (white-on-black work)."));
        connect(invT, &QCheckBox::toggled, this, [this, &l](bool on) {
            l.params["invertTone"] = on;
            rebuildStack();
        });
        form->addRow(QStringLiteral("Invert tone"), invT);
        auto svalV = [&l](const char* key, const char* def) {
            return QString::fromStdString(l.params.value(key, std::string(def)));
        };
        auto* vMode = new QComboBox;
        vMode->addItems({QStringLiteral("fixed"), QStringLiteral("image")});
        vMode->setCurrentText(svalV("inkMode", "fixed"));
        vMode->setToolTip(QStringLiteral(
            "image: each dot inherits the photo color under its site."));
        connect(vMode, &QComboBox::currentTextChanged, this,
                [this, &l](const QString& s) {
                    l.params["inkMode"] = s.toStdString();
                    rebuildStack();
                    QTimer::singleShot(0, this, [this] { rebuildEditor(); });
                });
        form->addRow(QStringLiteral("Ink color mode"), vMode);
        auto vColorBtn = [this, &l](const char* key, double dr, double dg,
                                    double db) {
            auto* btn = new QPushButton;
            auto current = [&l, key, dr, dg, db]() {
                if (l.params.contains(key) && l.params[key].is_array())
                    return QColor::fromRgbF(l.params[key][0].get<double>(),
                                            l.params[key][1].get<double>(),
                                            l.params[key][2].get<double>());
                return QColor::fromRgbF(dr, dg, db);
            };
            btn->setStyleSheet(QStringLiteral("background-color: %1; "
                                              "min-width: 60px;")
                                   .arg(current().name()));
            connect(btn, &QPushButton::clicked, this,
                    [this, &l, key, btn, current] {
                        QColor picked = pickColor(
                            current(), this);
                        if (!picked.isValid()) return;
                        l.params[key] = json::array({picked.redF(),
                                                     picked.greenF(),
                                                     picked.blueF()});
                        btn->setStyleSheet(
                            QStringLiteral("background-color: %1; "
                                           "min-width: 60px;")
                                .arg(picked.name()));
                        rebuildStack();
                    });
            return btn;
        };
        if (svalV("inkMode", "fixed") == QStringLiteral("fixed"))
            form->addRow(QStringLiteral("Ink"),
                         vColorBtn("ink", 0.0, 0.0, 0.0));
        form->addRow(QStringLiteral("Paper"),
                     vColorBtn("paper", 1.0, 1.0, 1.0));
        auto* overV = new QCheckBox;
        overV->setChecked(l.params.value("overpaint", false));
        connect(overV, &QCheckBox::toggled, this, [this, &l](bool on) {
            l.params["overpaint"] = on;
            rebuildStack();
        });
        form->addRow(QStringLiteral("Dots over photo"), overV);
    } else if (l.type == "saltPepper") {
        addNumeric(QStringLiteral("Amount"), "saltPepper", "amount");
        addNumeric(QStringLiteral("Salt / pepper balance"), "saltPepper", "balance");
        addNumeric(QStringLiteral("Speck size (px)"), "saltPepper", "size");
        auto* colorful = new QCheckBox;
        colorful->setChecked(l.params.value("colorful", false));
        colorful->setToolTip(QStringLiteral(
            "Roll each RGB channel independently: colored corner specks "
            "instead of black/white."));
        connect(colorful, &QCheckBox::toggled, this, [this, &l](bool on) {
            l.params["colorful"] = on;
            rebuildStack();
        });
        form->addRow(QStringLiteral("Colorful"), colorful);
    } else if (l.type == "blur") {
        auto svalB = [&l](const char* key, const char* def) {
            return QString::fromStdString(l.params.value(key, std::string(def)));
        };
        auto* modeCombo = new QComboBox;
        modeCombo->addItems({QStringLiteral("gaussian"), QStringLiteral("bokeh"),
                             QStringLiteral("motion"), QStringLiteral("spin"),
                             QStringLiteral("zoom"), QStringLiteral("surface"),
                             QStringLiteral("kuwahara")});
        modeCombo->setCurrentText(svalB("mode", "gaussian"));
        modeCombo->setToolTip(QStringLiteral(
            "bokeh: lens discs (boost speculars) · spin/zoom: around the "
            "image center · surface: edge-preserving · kuwahara: painterly "
            "flat patches"));
        connect(modeCombo, &QComboBox::currentTextChanged, this,
                [this, &l](const QString& v) {
                    l.params["mode"] = v.toStdString();
                    rebuildStack();
                    QTimer::singleShot(0, this,
                                       [this] { rebuildEditor(); });
                });
        form->addRow(QStringLiteral("Algorithm"), modeCombo);
        QString bm = svalB("mode", "gaussian");
        QString radLabel = bm == QStringLiteral("spin")
                               ? QStringLiteral("Arc (°)")
                               : bm == QStringLiteral("zoom")
                                     ? QStringLiteral("Reach (%)")
                                     : QStringLiteral("Radius (px)");
        // The radius means (and is bounded) differently per algorithm, so the
        // descriptor VARIANT is the mode; ranges, precision and the integer
        // Kuwahara window all come from it. An unknown stored mode (which the
        // engine rejects anyway) falls back to the gaussian descriptor.
        std::string mode = bm.toStdString();
        if (!findParameterSpec("blur", "radius", mode)) mode = "gaussian";
        // Surface and Kuwahara cap the radius at 16 (Kuwahara also rounds it up
        // to an integer window). A stored value the engine would not use as-is
        // - e.g. 40 carried over from Gaussian - is SHOWN as the effective
        // value; an ordinary in-range value stays exactly as stored.
        std::optional<double> shownRadius;
        if (mode == "surface" || mode == "kuwahara") {
            const double stored = pval(l.params, "radius",
                                       findParameterSpec("blur", "radius", mode)->def);
            const float effective = effectiveBlurRadius(blurModeFromString(mode),
                                                        static_cast<float>(stored));
            if (effective != static_cast<float>(stored)) shownRadius = effective;
        }
        addNumeric(radLabel, "blur", "radius", mode.c_str(), std::nullopt,
                   std::nullopt, shownRadius);
        if (bm == QStringLiteral("motion"))
            addNumeric(QStringLiteral("Angle (°)"), "blur", "angle", "motion");
        if (bm == QStringLiteral("surface"))
            addNumeric(QStringLiteral("Edge threshold"), "blur", "threshold", "surface");
        if (bm == QStringLiteral("bokeh"))
            addNumeric(QStringLiteral("Highlight boost"), "blur", "highlightBoost", "bokeh");
    } else if (l.type == "blackWhite") {
        // Photoshop-style per-hue tonal remapping of everything below this
        // layer. 3 washes a hue to white; -2 crushes it to black.
        addNumeric(QStringLiteral("Reds"), "blackWhite", "reds");
        addNumeric(QStringLiteral("Yellows"), "blackWhite", "yellows");
        addNumeric(QStringLiteral("Greens"), "blackWhite", "greens");
        addNumeric(QStringLiteral("Cyans"), "blackWhite", "cyans");
        addNumeric(QStringLiteral("Blues"), "blackWhite", "blues");
        addNumeric(QStringLiteral("Magentas"), "blackWhite", "magentas");
        addOpacity();
        editorLayout_->addWidget(box);
        editorLayout_->addStretch(1);
        return; // no blend/seed/grain-response rows for adjustments
    } else if (l.type == "highPass") {
        addNumeric(QStringLiteral("Radius (px)"), "highPass", "radius");
        addNumeric(QStringLiteral("Amount"), "highPass", "amount");
    } else if (l.type == "invert") {
        addNumeric(QStringLiteral("Amount"), "invert", "amount");
        addOpacity();
        editorLayout_->addWidget(box);
        editorLayout_->addStretch(1);
        return; // adjustments: no blend/seed/grain-response rows
    } else if (l.type == "hueSat") {
        addNumeric(QStringLiteral("Hue"), "hueSat", "hue");
        addNumeric(QStringLiteral("Saturation"), "hueSat", "saturation");
        addNumeric(QStringLiteral("Vibrancy"), "hueSat", "vibrancy");
        addNumeric(QStringLiteral("Lightness"), "hueSat", "lightness");
        addOpacity();
        editorLayout_->addWidget(box);
        editorLayout_->addStretch(1);
        return;
    } else if (l.type == "gradientMap") {
        // Luma -> 3-stop gradient: the general form of duotone/toning that
        // used to hide inside the stipple layers' ink/paper colors.
        auto colorRow = [this, &l, form](const char* key, double dr, double dg,
                                         double db, const QString& label) {
            auto* btn = new QPushButton;
            btn->setFixedSize(46, 20);
            auto current = [&l, key, dr, dg, db]() {
                if (l.params.contains(key) && l.params[key].is_array())
                    return QColor::fromRgbF(l.params[key][0].get<double>(),
                                            l.params[key][1].get<double>(),
                                            l.params[key][2].get<double>());
                return QColor::fromRgbF(dr, dg, db);
            };
            auto styleIt = [btn](const QColor& c) {
                btn->setStyleSheet(
                    QStringLiteral("background-color: %1; border: 1px solid "
                                   "#4a4a4a; border-radius: 4px;")
                        .arg(c.name()));
            };
            styleIt(current());
            connect(btn, &QPushButton::clicked, this,
                    [this, &l, key, current, styleIt] {
                        QColor picked = pickColor(
                            current(), this);
                        if (!picked.isValid()) return;
                        l.params[key] = json::array(
                            {picked.redF(), picked.greenF(), picked.blueF()});
                        styleIt(picked);
                        rebuildStack();
                    });
            form->addRow(label, btn);
        };
        // Fallbacks match GradientMapParams' engine defaults (black/mid-gray/
        // white, grain/adjust_layers.h) exactly: a layer with these keys
        // absent renders black/gray/white, so the swatch shown before the
        // user ever picks a color must match, not a stylistic warm default.
        colorRow("shadowColor", 0.0, 0.0, 0.0, QStringLiteral("Shadows"));
        colorRow("midColor", 0.5, 0.5, 0.5, QStringLiteral("Midtones"));
        colorRow("highColor", 1.0, 1.0, 1.0, QStringLiteral("Highlights"));
        addNumeric(QStringLiteral("Mid position"), "gradientMap", "midPos");
        addOpacity();
        editorLayout_->addWidget(box);
        editorLayout_->addStretch(1);
        return;
    } else if (l.type == "halation") {
        addNumeric(QStringLiteral("Threshold"), "halation", "threshold");
        addNumeric(QStringLiteral("Radius (µm)"), "halation", "radius");
        addNumeric(QStringLiteral("Strength"), "halation", "strength");
        // tint stored as [r,g,b]; expose as three controls. A missing component
        // falls back to its descriptor default.
        static const char* const kTintKeys[3] = {"tint.r", "tint.g", "tint.b"};
        auto tintDefault = [](int i) {
            const ParameterSpec* s = findParameterSpec("halation", kTintKeys[i]);
            return s ? s->def : 0.0;
        };
        auto tint = [&l, tintDefault](int i) {
            if (l.params.contains("tint") && l.params["tint"].is_array() &&
                l.params["tint"].size() == 3 && l.params["tint"][i].is_number())
                return l.params["tint"][i].get<double>();
            return tintDefault(i);
        };
        auto setTint = [&l, tint](int i) {
            return [&l, tint, i](double v) {
                json t = json::array({tint(0), tint(1), tint(2)});
                t[i] = v;
                l.params["tint"] = t;
            };
        };
        auto addTint = [&tint, &setTint, &addNumericField](const QString& label,
                                                          const char* key) {
            const char suffix = key[std::strlen("tint.")];
            const int i = suffix == 'r' ? 0 : suffix == 'g' ? 1 : 2;
            addNumericField(label, "halation", key, tint(i), setTint(i));
        };
        addTint(QStringLiteral("Tint red"), "tint.r");
        addTint(QStringLiteral("Tint green"), "tint.g");
        addTint(QStringLiteral("Tint blue"), "tint.b");
    }

    // Common controls use the same throttled-live/final-commit contract.
    addOpacity();
    auto* blendCombo = new QComboBox;
    for (const char* b : kBlendNames) blendCombo->addItem(QString::fromUtf8(b));
    blendCombo->setCurrentText(QString::fromStdString(l.blendMode));
    connect(blendCombo, &QComboBox::currentTextChanged, this,
            [this, &l](const QString& s) {
                l.blendMode = s.toStdString();
                rebuildStack();
            });
    form->addRow(QStringLiteral("Blend mode"), blendCombo);

    // Signal routing: what this layer's image context is.
    auto* inputCombo = new QComboBox;
    inputCombo->addItem(QStringLiteral("original image"));
    inputCombo->addItem(QStringLiteral("composite below"));
    inputCombo->setCurrentIndex(l.input == "composite" ? 1 : 0);
    inputCombo->setToolTip(QStringLiteral(
        "original image: parallel tap — this layer renders from the source "
        "photo and its result sums into the chain.\ncomposite below: serial "
        "— everything beneath is rendered first and becomes this layer's "
        "input (stipple the stipple)."));
    connect(inputCombo, &QComboBox::currentIndexChanged, this,
            [this, &l](int idx) {
                l.input = idx == 1 ? "composite" : "original";
                rebuildStack();
                // Deferred: rebuilding the editor deletes the emitting
                // combo; doing that inside its own signal is UB.
                QTimer::singleShot(0, this,
                                   [this] { refreshLayerList(selectedLayer_); });
            });
    form->addRow(QStringLiteral("Input"), inputCombo);

    // Blend If: tonal gating of this layer's contribution.
    auto* bifBox = new QGroupBox(QStringLiteral("BLEND IF"));
    bifBox->setToolTip(QStringLiteral("Double-click a handle to reset"));
    auto* bifForm = new QFormLayout(bifBox);
    auto addBar = [&](const QString& label, double* vals) {
        auto* bar = new BlendIfBar;
        bar->setValues({static_cast<float>(vals[0]), static_cast<float>(vals[1]),
                        static_cast<float>(vals[2]), static_cast<float>(vals[3])});
        auto write = [bar, vals] {
            auto v = bar->values();
            for (int i = 0; i < 4; ++i) vals[i] = v[static_cast<size_t>(i)];
        };
        connect(bar, &BlendIfBar::valuesChanged, this, [this, write] {
            write();
            queueLivePreview();
        });
        connect(bar, &BlendIfBar::valuesCommitted, this, [this, write] {
            if (liveEditDebounce_) liveEditDebounce_->stop();
            write();
            rebuildStack();
        });
        bifForm->addRow(label, bar);
    };
    addBar(QStringLiteral("This layer"), l.blendIfThis);
    addBar(QStringLiteral("Underlying"), l.blendIfUnder);
    form->addRow(bifBox);

    // Grain response: how strongly this layer's grain shows in shadows vs
    // highlights, and per-channel weighting. Only meaningful for additive
    // grain layers — replacement-style stipples would just ghost.
    // (uses the function-scope replacementStyle above)
    if (!replacementStyle) {
    addNumericField(QStringLiteral("Shadow grain"), "layer", "shadows", l.shadows,
                    [&l](double v) { l.shadows = v; });
    addNumericField(QStringLiteral("Highlight grain"), "layer", "highlights",
                    l.highlights, [&l](double v) { l.highlights = v; });
    addChannelGain(QStringLiteral("Red grain"), "channelGain.r");
    addChannelGain(QStringLiteral("Green grain"), "channelGain.g");
    addChannelGain(QStringLiteral("Blue grain"), "channelGain.b");
    }

    // Only models that actually consume a seed get one (highPass and the
    // deterministic layers do not). The editor reads and writes the full
    // uint64 exactly — no double/int narrowing.
    if (layerTypeUsesSeed(l.type))
        form->addRow(QStringLiteral("Seed"),
                     seedEditRow(paramsSeed(l.params), [this, &l](uint64_t v) {
                         l.params["seed"] = v;
                         rebuildStack();
                     }));

    editorLayout_->addWidget(box);
    editorLayout_->addStretch(1);
    // One exit: every layer type finally gets the elide treatment.
    relaxColumnWidth(editorHost_);
}

// The base panels are rebuilt whenever the develop values or the image
// change. The panel STACKS live for the window's lifetime (built in the
// constructor), so Signal Flow / Layer Settings — and any panel the user has
// moved across — survive this refresh untouched: only the base panels below
// are discarded and recreated, each into the column it currently lives in.
void MainWindow::rebuildBaseEditor() {
    static const char* kBaseIds[] = {"output", "raw",   "tone", "hdr",
                                     "levels", "curve", "color"};
    // Where each id lives now: the column whose saved order holds it (a live
    // cross-column move rewrites both orders), falling back to the left.
    const QStringList rightOrder =
        QSettings()
            .value(QStringLiteral("panels/grain-right/order"))
            .toStringList();
    auto homeFor = [&](const QString& id) {
        if (rightStack_->panelById(id)) return rightStack_;
        if (leftStack_->panelById(id)) return leftStack_;
        return rightOrder.contains(id) ? rightStack_ : leftStack_;
    };
    // Snapshot homes BEFORE removing, then drop the old base panels.
    std::vector<std::pair<QString, PanelStack*>> homes;
    for (const char* id : kBaseIds) {
        const QString qid = QLatin1String(id);
        homes.emplace_back(qid, homeFor(qid));
    }
    for (const char* id : kBaseIds) {
        const QString qid = QLatin1String(id);
        leftStack_->removePanel(qid);
        rightStack_->removePanel(qid);
    }
    auto homeOf = [&](const QString& id) {
        for (const auto& h : homes)
            if (h.first == id) return h.second;
        return leftStack_;
    };

    // Helpers reading/writing nested keys of baseJson_ by dotted path
    // ("clarity.amount" is baseJson_["clarity"]["amount"]); the descriptor key
    // IS that path.
    auto splitPath = [](const std::string& dotted) {
        std::vector<std::string> keys;
        size_t start = 0;
        for (;;) {
            size_t dot = dotted.find('.', start);
            keys.push_back(dotted.substr(start, dot == std::string::npos
                                                    ? std::string::npos
                                                    : dot - start));
            if (dot == std::string::npos) break;
            start = dot + 1;
        }
        return keys;
    };
    auto get = [this, splitPath](const std::string& dotted, double def) {
        const json* j = &baseJson_;
        for (const std::string& k : splitPath(dotted)) {
            if (!j->is_object() || !j->contains(k)) return def;
            j = &(*j)[k];
        }
        return j->is_number() ? j->get<double>() : def;
    };
    auto setp = [this, splitPath](const std::string& dotted) {
        std::vector<std::string> keys = splitPath(dotted);
        return [this, keys](double v) {
            json* j = &baseJson_;
            for (size_t i = 0; i + 1 < keys.size(); ++i)
                j = &(*j)[keys[i]];
            (*j)[keys.back()] = v;
        };
    };
    // Descriptor-driven base row: shows the stored value (the descriptor
    // default when absent, never pre-rounded), previews live, and commits
    // once at the end of the gesture.
    auto addBase = [this, &get, &setp](QFormLayout* f, const QString& label,
                                       const char* key) {
        const ParameterSpec* spec = findParameterSpec("base", key);
        if (!spec) {
            qWarning("no ParameterSpec for base.%s", key);
            return;
        }
        ParameterSpec displaySpec = *spec;
        double displayed = get(key, spec->def);
        const bool gamma = std::string_view(key) == "gamma";
        const bool recovery = std::string_view(key) == "hdr.highlight";
        if (gamma) {
            // The display is a literal offset: engine gamma = 1 + offset.
            // Keep stored multipliers untouched until the user actually edits.
            displaySpec.min = -0.8; displaySpec.max = 2; displaySpec.def = 0;
            displayed -= 1.0;
            // Remove subtraction noise only, without changing the stored look.
            displayed = std::round(displayed * 1e12) / 1e12;
        } else if (recovery) {
            // Positive engine values historically mean highlight recovery.
            // Present brightness direction consistently: left darkens, right lifts.
            displayed = -displayed;
        }
        auto* control = new NumericControl(displaySpec, displayed, nullptr, gamma);
        control->setObjectName(QStringLiteral("base_") + QString::fromUtf8(key));
        const auto store = setp(key);
        auto commit = [store, gamma, recovery](double value) {
            if (gamma) value += 1.0;
            else if (recovery) value = -value;
            store(value);
        };
        connect(control, &NumericControl::valueLive, this,
                [this, commit](double v) {
                    commit(v);
                    queueLivePreview();
                });
        connect(control, &NumericControl::valueCommitted, this,
                [this, commit](double v) {
                    if (liveEditDebounce_) liveEditDebounce_->stop();
                    commit(v);
                    rebuildStack();
                });
        f->addRow(label, control);
    };

    // Each movable module is added to its home column (drag a header to
    // reshuffle within a column or across to the other; click to collapse).
    auto addPanel = [&](const QString& id, const QString& title) {
        auto* body = new QWidget;
        auto* panel = homeOf(id)->addPanel(id, title, body);
        panel->setResetAction(QStringLiteral("Reset %1").arg(title.toLower()), [this, id] {
            // Defer rebuilding because the reset button belongs to this panel.
            QTimer::singleShot(0, this, [this, id] {
                if (id == "tone") {
                    for (const char* key : {"gamma", "brightness", "contrast", "highlights", "shadows", "clarity"})
                        baseJson_.erase(key);
                } else if (id == "hdr") baseJson_.erase("hdr");
                else if (id == "levels") baseJson_.erase("levels");
                else if (id == "curve") {
                    for (const char* key : {"curve", "curveLuma", "curveRed", "curveGreen", "curveBlue"})
                        baseJson_.erase(key);
                } else if (id == "color") {
                    for (const char* key : {"whiteBalance", "saturation", "vibrancy"}) baseJson_.erase(key);
                }
                if (liveEditDebounce_) liveEditDebounce_->stop();
                rebuildBaseEditor();
                rebuildStack();
            });
        });
        return body;
    };

    // OUTPUT histogram — the developed result of the base chain; recreated
    // fresh each rebuild in whichever column it currently belongs to.
    outputHist_ = new HistogramPanel;
    homeOf(QStringLiteral("output"))
        ->addPanel(QStringLiteral("output"), QStringLiteral("BASE OUTPUT"),
                   outputHist_);

    if (doc_ &&
        isRawExtension(
            QFileInfo(doc_->path()).suffix().toLower().toStdString())) {
        // RAW DEVELOPMENT is the develop input; it stays in the base column.
        auto* rawBody = new QWidget;
        leftStack_
            ->addPanel(QStringLiteral("raw"),
                       QStringLiteral("RAW DEVELOPMENT"), rawBody)
            ->setCrossColumnLocked(true);
        auto* rrf = new QFormLayout(rawBody);
        auto* hl = new QComboBox;
        hl->addItems({QStringLiteral("Clip"),
                      QStringLiteral("Blend (recover)"),
                      QStringLiteral("Rebuild")});
        int hm = doc_ ? doc_->readerOptions().raw.highlightMode
                      : QSettings().value(QStringLiteral("rawHighlight"), 2).toInt();
        hl->setCurrentIndex(hm == 0 ? 0 : hm == 2 ? 1 : 2);
        hl->setToolTip(QStringLiteral(
            "Recover clipped highlights during RAW development. Blend "
            "reconstructs them from the unclipped channels; Rebuild is more "
            "aggressive. Changing this re-develops the file."));
        QPointer<QComboBox> rawCombo(hl);
        connect(hl, &QComboBox::currentIndexChanged, this, [this, rawCombo](int i) {
            const int m = i == 0 ? 0 : i == 1 ? 2 : 3;
            // Deferred: a long decode or a modal error box must not run
            // inside the combo's own signal.
            QTimer::singleShot(0, this, [this, rawCombo, m] {
                if (redevelopRaw(m) || !rawCombo) return;
                // Failed: show the mode the document really has.
                const int had = doc_ ? doc_->readerOptions().raw.highlightMode : 2;
                QSignalBlocker block(rawCombo);
                rawCombo->setCurrentIndex(had == 0 ? 0 : had == 2 ? 1 : 2);
            });
        });
        rrf->addRow(QStringLiteral("Highlights"), hl);
    }
    auto* toneBody = addPanel(QStringLiteral("tone"), QStringLiteral("TONE"));
    auto* tf = new QFormLayout(toneBody);
    addBase(tf, QStringLiteral("Gamma offset"), "gamma");
    addBase(tf, QStringLiteral("Brightness"), "brightness");
    addBase(tf, QStringLiteral("Contrast"), "contrast");
    addBase(tf, QStringLiteral("Highlights"), "highlights");
    addBase(tf, QStringLiteral("Shadows"), "shadows");
    addBase(tf, QStringLiteral("Clarity"), "clarity.amount");

    // Capture One-style HDR toning: strong highlight recovery / shadow lift
    // plus white and black point shaping, distinct from the fine TONE bells.
    auto* hdrBody = addPanel(QStringLiteral("hdr"), QStringLiteral("HDR"));
    auto* hf = new QFormLayout(hdrBody);
    addBase(hf, QStringLiteral("Highlight"), "hdr.highlight");
    addBase(hf, QStringLiteral("Shadow"), "hdr.shadow");
    addBase(hf, QStringLiteral("White"), "hdr.white");
    addBase(hf, QStringLiteral("Black"), "hdr.black");

    // Histogram-backed Levels editor (RGB + per-channel tabs).
    auto* levelsBody =
        addPanel(QStringLiteral("levels"), QStringLiteral("LEVELS"));
    auto* lvLay = new QVBoxLayout(levelsBody);
    lvLay->setContentsMargins(0, 0, 0, 0);
    levelsW_ = new LevelsWidget;
    levelsW_->setHistograms(histograms_);
    {
        auto readLevels = [this](const json& lv) {
            LevelsWidget::Values v;
            v.inBlack = lv.value("inBlack", 0.0);
            v.inWhite = lv.value("inWhite", 1.0);
            v.gamma = lv.value("gamma", 1.0);
            v.outBlack = lv.value("outBlack", 0.0);
            v.outWhite = lv.value("outWhite", 1.0);
            return v;
        };
        if (baseJson_.contains("levels")) {
            const json& lv = baseJson_["levels"];
            levelsW_->setValues(0, readLevels(lv));
            const char* chKeys[3] = {"red", "green", "blue"};
            for (int c = 0; c < 3; ++c)
                if (lv.contains(chKeys[c]))
                    levelsW_->setValues(c + 1, readLevels(lv[chKeys[c]]));
        }
    }
    auto storeLevels = [this] {
        auto writeLevels = [](json& lv, const LevelsWidget::Values& v) {
            lv["inBlack"] = v.inBlack;
            lv["inWhite"] = v.inWhite;
            lv["gamma"] = v.gamma;
            lv["outBlack"] = v.outBlack;
            lv["outWhite"] = v.outWhite;
        };
        bool any = false;
        json lv = json::object();
        if (!levelsW_->values(0).isIdentity()) {
            writeLevels(lv, levelsW_->values(0));
            any = true;
        }
        const char* chKeys[3] = {"red", "green", "blue"};
        for (int c = 0; c < 3; ++c)
            if (!levelsW_->values(c + 1).isIdentity()) {
                writeLevels(lv[chKeys[c]], levelsW_->values(c + 1));
                any = true;
            }
        if (any)
            baseJson_["levels"] = lv;
        else
            baseJson_.erase("levels");
    };
    connect(levelsW_, &LevelsWidget::valuesChanged, this,
            [this, storeLevels] {
        storeLevels();
        queueLivePreview();
    });
    connect(levelsW_, &LevelsWidget::valuesCommitted, this,
            [this, storeLevels] {
        if (liveEditDebounce_) liveEditDebounce_->stop();
        storeLevels();
        rebuildStack();
    });
    lvLay->addWidget(levelsW_);

    // Histogram-backed Curve editor (RGB/Luma/R/G/B, draggable points).
    auto* curveBody =
        addPanel(QStringLiteral("curve"), QStringLiteral("CURVE"));
    auto* cvLay = new QVBoxLayout(curveBody);
    cvLay->setContentsMargins(0, 0, 0, 0);
    curveW_ = new CurveWidget;
    curveW_->setHistograms(histograms_);
    {
        static const char* curveKeys[5] = {"curve", "curveLuma", "curveRed",
                                           "curveGreen", "curveBlue"};
        for (int ch = 0; ch < 5; ++ch) {
            if (!baseJson_.contains(curveKeys[ch])) continue;
            // Use the same canonical parser the engine uses (core/stack.h)
            // so the editor accepts the object {x, y} form exactly like
            // the pair [x, y] form, instead of indexing the JSON value as
            // a raw array (which throws on the object form).
            std::vector<QPointF> pts;
            for (const CurvePoint& p : curveFromJson(baseJson_[curveKeys[ch]]).points())
                pts.emplace_back(p.x, p.y);
            curveW_->setPoints(ch, pts);
        }
    }
    auto storeCurves = [this] {
        static const char* curveKeys[5] = {"curve", "curveLuma", "curveRed",
                                           "curveGreen", "curveBlue"};
        for (int ch = 0; ch < 5; ++ch) {
            std::vector<QPointF> pts = curveW_->points(ch);
            if (CurveWidget::isIdentity(pts)) {
                baseJson_.erase(curveKeys[ch]);
                continue;
            }
            json arr = json::array();
            for (const QPointF& pt : pts)
                arr.push_back(json::array({pt.x(), pt.y()}));
            baseJson_[curveKeys[ch]] = arr;
        }
    };
    connect(curveW_, &CurveWidget::pointsChanged, this,
            [this, storeCurves] {
        storeCurves();
        queueLivePreview();
    });
    connect(curveW_, &CurveWidget::pointsCommitted, this,
            [this, storeCurves] {
        if (liveEditDebounce_) liveEditDebounce_->stop();
        storeCurves();
        rebuildStack();
    });
    cvLay->addWidget(curveW_);

    auto* colorBody = addPanel(QStringLiteral("color"), QStringLiteral("COLOR"));
    auto* of = new QFormLayout(colorBody);
    addBase(of, QStringLiteral("Temperature"), "whiteBalance.temp");
    addBase(of, QStringLiteral("Tint"), "whiteBalance.tint");
    addBase(of, QStringLiteral("Saturation"), "saturation");
    addBase(of, QStringLiteral("Vibrancy"), "vibrancy");

    leftStack_->applySavedState(); // restore saved order + collapsed flags
    rightStack_->applySavedState();

    // Combos elide instead of holding the columns wider than their panes.
    relaxColumnWidth(leftStack_);
    relaxColumnWidth(rightStack_);

    // Populate the freshly-created Levels / Curve / Output backdrops.
    computeStagedHistograms();
}

void MainWindow::savePanelLayoutDefault() {
    QSettings s;
    s.setValue(QStringLiteral("panels/grain-default/left"),
               leftStack_->panelOrder());
    s.setValue(QStringLiteral("panels/grain-default/right"),
               rightStack_->panelOrder());
    QStringList collapsed;
    for (PanelStack* st : {leftStack_, rightStack_})
        for (const QString& id : st->panelOrder())
            if (auto* p = st->panelById(id))
                if (p->isCollapsed()) collapsed << id;
    s.setValue(QStringLiteral("panels/grain-default/collapsed"), collapsed);
    statusBar()->showMessage(QStringLiteral("Saved current panel layout as the "
                                            "default"),
                             4000);
}

void MainWindow::applyPanelLayout(bool factory) {
    // Factory layout = develop panels on the left in code order, the grain
    // editor on the right, everything expanded.
    const QStringList kLeftDefault = {
        QStringLiteral("output"), QStringLiteral("tone"),
        QStringLiteral("hdr"),    QStringLiteral("levels"),
        QStringLiteral("curve"),  QStringLiteral("color")};
    const QStringList kRightDefault = {QStringLiteral("flow"),
                                       QStringLiteral("layer")};
    const QStringList kAll = kLeftDefault + kRightDefault;
    QSettings s;
    const QStringList left =
        factory ? kLeftDefault
                : s.value(QStringLiteral("panels/grain-default/left"),
                          kLeftDefault)
                      .toStringList();
    const QStringList right =
        factory ? kRightDefault
                : s.value(QStringLiteral("panels/grain-default/right"),
                          kRightDefault)
                      .toStringList();
    const QStringList collapsed =
        factory ? QStringList{}
                : s.value(QStringLiteral("panels/grain-default/collapsed"))
                      .toStringList();
    // Relocate any live panel that isn't in its target column. Panels created
    // once (Signal Flow, Layer Settings, and anything the user moved) are not
    // recreated by rebuildBaseEditor, so they must be moved explicitly.
    for (const QString& id : right)
        if (auto* p = leftStack_->panelById(id))
            leftStack_->moveToOtherColumn(p);
    for (const QString& id : left)
        if (auto* p = rightStack_->panelById(id))
            rightStack_->moveToOtherColumn(p);
    // Written after the moves — moveToOtherColumn persists orders of its own.
    s.setValue(QStringLiteral("panels/grain-base/order"), left);
    s.setValue(QStringLiteral("panels/grain-right/order"), right);
    for (const QString& id : kAll)
        s.setValue(QStringLiteral("panels/grain-base/collapsed/") + id,
                   collapsed.contains(id));
    rebuildBaseEditor(); // refreshes base panels + applies the saved order
}

namespace {
// Render telemetry for perf verification: set GRAIN_RENDER_LOG to a file
// path and every draft/refine the app performs is appended to it.
void renderLog(const char* what, const Viewport::View& v) {
    static const char* path = std::getenv("GRAIN_RENDER_LOG");
    if (!path) return;
    if (FILE* f = std::fopen(path, "a")) {
        std::fprintf(f, "%s x0=%lld y0=%lld step=%d out=%dx%d\n", what,
                     static_cast<long long>(v.x0), static_cast<long long>(v.y0),
                     v.step, v.outW, v.outH);
        std::fclose(f);
    }
}
} // namespace

MainWindow::CachedPreview* MainWindow::cacheFind(const RenderJobKey& key) {
    for (CachedPreview& c : previewCache_)
        if (sameRenderCacheIdentity(c.key, key)) return &c;
    return nullptr;
}

void MainWindow::cacheStore(const RenderJobKey& key, const QImage& img) {
    if (CachedPreview* hit = cacheFind(key)) {
        hit->img = img;
        return;
    }
    previewCache_.push_back({key, img});
    while (previewCache_.size() > 8)
        previewCache_.erase(previewCache_.begin());
}

RenderJobKey MainWindow::renderJobKey(const Viewport::View& view,
                                      RenderQuality quality) const {
    RenderJobKey key;
    key.documentId = doc_ ? doc_->documentId() : 0;
    key.editRevision = stackRev_;
    key.view = {view.x0, view.y0, view.srcW, view.srcH, view.step,
                view.outW, view.outH};
    key.quality = quality;
    key.decoderRevision = doc_ ? doc_->revision() : 0;
    key.requestEpoch = requestEpoch_.load(std::memory_order_relaxed);
    return key;
}

void MainWindow::schedulePreview() {
    // Invalidate callbacks immediately, before the debounce delay can leave
    // an older job temporarily looking current.
    requestEpoch_.fetch_add(1, std::memory_order_relaxed);
    renderGen_.fetch_add(1, std::memory_order_relaxed);
    debounce_->start();
}

void MainWindow::startRender() {
    if (!doc_ || !doc_->isLoaded() || !stack_) {
        setPreviewLight(PreviewLight::Red, QStringLiteral("no image"));
        return;
    }
    if (rendering_) {
        renderPending_ = true;
        return;
    }
    Viewport::View v = viewport_->currentView();
    if (!v.valid()) return;
    // Nothing changed (e.g. panning a fit view against its clamp, or a
    // click that didn't move the image): keep the current preview.
    const uint64_t epoch = requestEpoch_.load(std::memory_order_relaxed);
    if (v == lastReqView_ && stackRev_ == lastReqStackRev_ &&
        epoch == lastReqEpoch_)
        return;
    previewElapsed_.restart();
    previewDurationMs_ = -1;
    lastReqView_ = v;
    lastReqStackRev_ = stackRev_;
    lastReqEpoch_ = epoch;

    const RenderJobKey draftKey = renderJobKey(v, RenderQuality::Draft);
    const RenderJobKey exactKey = renderJobKey(v, RenderQuality::Exact);

    // Pure navigation back to a view we already rendered: serve it from
    // the cache — no re-render.
    bool navRoughOuter = false;
    if (previewEnabled_) {
        CachedPreview* hit = cacheFind(exactKey);
        if (!hit) hit = cacheFind(draftKey);
        if (hit) {
            viewport_->setPreview(hit->img, v);
            shownRev_ = stackRev_;
            if (hit->key.quality == RenderQuality::Exact) {
                // Deliberately leave any in-flight refine running: it can
                // no longer steal the display (view-gated below) but its
                // result still banks into the cache for the next visit.
                setPreviewLight(PreviewLight::Green,
                                QStringLiteral("pixel-perfect (cached)"));
                viewport_->setOverlay({});
                return;
            }
            // Cached draft: show instantly, refine quietly.
            const uint64_t gen2 = renderGen_.fetch_add(1) + 1;
            setPreviewLight(PreviewLight::Amber,
                            QStringLiteral("draft (cached) — refining…"));
            startAccurateRender(v, gen2, exactKey);
            return;
        }
        // Navigation while a current-revision preview is on screen: the
        // paint remap keeps showing it at the new zoom/pan, so skip the
        // draft pass and overlay entirely; refine in the background. Only
        // valid when that preview actually covers the new view — zooming
        // out past its extent must draft first to fill the frame, and
        // zooming IN far past its resolution (fit -> 100%) roughs in a
        // fast draft first instead of leaving a long blurry remap.
        bool navRough = false;
        if (shownRev_ == stackRev_ && viewport_->hasPreview()) {
            const Viewport::View& pv = viewport_->previewView();
            const int64_t ix = std::min(v.x0 + v.srcW, pv.x0 + pv.srcW) -
                               std::max(v.x0, pv.x0);
            const int64_t iy = std::min(v.y0 + v.srcH, pv.y0 + pv.srcH) -
                               std::max(v.y0, pv.y0);
            const double inter = ix > 0 && iy > 0
                                     ? static_cast<double>(ix) *
                                           static_cast<double>(iy)
                                     : 0.0;
            if (inter >= 0.92 * static_cast<double>(v.srcW) *
                             static_cast<double>(v.srcH)) {
                if (pv.step <= v.step * 2) {
                    const uint64_t gen2 = renderGen_.fetch_add(1) + 1;
                    setPreviewLight(PreviewLight::Amber,
                                    QStringLiteral("refining view…"));
                    startAccurateRender(v, gen2, exactKey);
                    return;
                }
                navRough = true; // shown render is far coarser: rough in
            }
        }
        navRoughOuter = navRough;
    }
    const bool navRoughDraft = navRoughOuter;
    rendering_ = true;
    setPreviewLight(PreviewLight::Amber, QStringLiteral("rendering preview…"), 0);

    auto doc = renderDoc();
    auto stack = renderStack();
    const int ch = doc->info().channels;
    const bool enabled = previewEnabled_;
    const uint64_t rev = stackRev_;
    const uint64_t gen = renderGen_.fetch_add(1) + 1;
    renderLog("draft", v);
    const bool draftMode = v.step > 1 || navRoughDraft;
    const RenderJobKey resultKey =
        draftMode ? draftKey : exactKey;
    launchOwnedJob([this, doc, stack, v, ch, gen, rev, enabled, draftMode,
                    resultKey, exactKey] {
        // At reduced zoom the grain is generated on the decimated raster
        // (scaled coordinates), a fast preview approximation; at 100%+ the
        // coordinates are exact and the preview matches export bit-for-bit.
        // renderStackOnCrop handles context margins and multi-pass routing.
        const ImageInfo sourceInfo = doc->info();
        const DecimatedGeometry full(sourceInfo.width, sourceInfo.height,
                                     v.step);
        RenderRegion core{v.x0 / v.step, v.y0 / v.step, v.outW, v.outH,
                          std::max<int64_t>(1, full.width),
                          std::max<int64_t>(1, full.height)};
        core.draft = draftMode;
        core.renderScale = 1.0f / static_cast<float>(v.step);
        core.sourceImageWidth = full.sourceWidth;
        core.sourceImageHeight = full.sourceHeight;
        int grow = enabled ? stackTotalGrow(*stack, core.imageWidth) : 0;
        int bw = v.outW + 2 * grow, bh = v.outH + 2 * grow;
        std::vector<float> big(static_cast<size_t>(bw) * bh * ch);
        doc->crop(v.x0 - static_cast<int64_t>(grow) * v.step,
                  v.y0 - static_cast<int64_t>(grow) * v.step, bw, bh, v.step,
                  big.data());
        // Draft pixels still cross the real source -> working-sRGB boundary.
        // Geometry/renderScale remains approximate; colour does not.
        const ImageInfo draftInfo = doc->info();
        ColorManager draftCm(draftInfo.icc, ch);
        toWorkingEncoded(draftCm, big.data(), bw * bh, ch);
        if (enabled) {
            stack->pointOps.apply(big.data(), bw * bh, ch);
            renderStackOnCrop(big.data(), core, ch, *stack,
                              std::clamp(2 * grow, 256, 1024), 0);
        }
        std::vector<float> buf(static_cast<size_t>(v.outW) * v.outH * ch);
        for (int y = 0; y < v.outH; ++y)
            std::copy_n(big.data() + ((static_cast<size_t>(grow) + y) * bw +
                                      static_cast<size_t>(grow)) * ch,
                        static_cast<size_t>(v.outW) * ch,
                        buf.data() + static_cast<size_t>(y) * v.outW * ch);
        QImage img = toQImage(buf, v.outW, v.outH, ch);
        QMetaObject::invokeMethod(
            this,
            [this, img, v, gen, rev, enabled, draftMode, resultKey, exactKey] {
                rendering_ = false;
                const RenderJobKey current = renderJobKey(
                    viewport_->currentView(), resultKey.quality);
                if (gen == renderGen_.load() &&
                    renderResultIsCurrent(resultKey, current)) {
                    viewport_->setPreview(img, v);
                    if (enabled) shownRev_ = rev;
                    if (enabled)
                        cacheStore(resultKey, img);
                    if (!enabled) {
                        setPreviewLight(
                            PreviewLight::Red,
                            QStringLiteral("preview disabled — original shown "
                                           "(Space to enable)"));
                        viewport_->setOverlay({});
                    } else if (v.step > 1 || draftMode) {
                        // Draft shown; refine to export-exact quietly.
                        setPreviewLight(PreviewLight::Amber,
                                        QStringLiteral("draft — refining…"));
                        viewport_->setOverlay({});
                        startAccurateRender(v, gen, exactKey);
                    } else {
                        setPreviewLight(PreviewLight::Green,
                                        QStringLiteral("pixel-perfect"));
                        viewport_->setOverlay({});
                    }
                }
                if (renderPending_) {
                    renderPending_ = false;
                    startRender();
                }
            },
            Qt::QueuedConnection);
    }, [this, resultKey](const QString& error) {
        QMetaObject::invokeMethod(
            this,
            [this, resultKey, error] {
                rendering_ = false;
                const RenderJobKey current = renderJobKey(
                    viewport_->currentView(), resultKey.quality);
                if (renderResultIsCurrent(resultKey, current))
                    setPreviewLight(PreviewLight::Red, error);
                if (renderPending_) {
                    renderPending_ = false;
                    startRender();
                }
            },
            Qt::QueuedConnection);
    });
}

void MainWindow::startAccurateRender(const Viewport::View& v, uint64_t gen,
                                    const RenderJobKey& key) {
    auto doc = renderDoc();
    auto stack = renderStack();
    if (!doc || !stack) return;
    renderLog("refine", v);
    launchOwnedJob([this, doc, stack, v, gen, key] {
        const auto snapshot = doc->snapshot();
        if (!snapshot) throw std::runtime_error("no source snapshot");
        const ImageInfo info = snapshot->info;
        const int ch = info.channels;
        const int step = v.step;
        const int outW = v.outW, outH = v.outH;
        // Full-resolution extent backing the viewport (clamped at edges).
        const int64_t fw = std::min<int64_t>(static_cast<int64_t>(outW) * step,
                                             info.width - v.x0);
        const int64_t fh = std::min<int64_t>(static_cast<int64_t>(outH) * step,
                                             info.height - v.y0);

        std::vector<float> out(static_cast<size_t>(outW) * outH * ch, 0.0f);
        bool aborted = false;
        QString renderError;
        try {
            if (fw <= 0 || fh <= 0)
                throw std::runtime_error("preview region is outside the image");
            RenderExecutionOptions ro;
            ro.pipeline.progress = [this, gen](int64_t done, int64_t total) {
                if (gen != renderGen_.load())
                    throw std::runtime_error("preview superseded");
                const int pct = static_cast<int>(
                    100 * done / std::max<int64_t>(1, total));
                QMetaObject::invokeMethod(
                    this,
                    [this, gen, pct] {
                        if (gen == renderGen_.load())
                            viewport_->setStatusProgress(pct);
                    },
                    Qt::QueuedConnection);
            };
            // The exact path is the export executor itself. This preserves
            // plan stage IDs/checkpoints and performs whole-image solves once
            // in native coordinates. Each finished row is colour-converted
            // and accumulated directly into the small viewport image.
            out = renderSnapshotPreview(
                snapshot, makeRenderPlan(*stack), *stack,
                Rect64{v.x0, v.y0, fw, fh}, step, ro);
        } catch (const std::exception& e) {
            aborted = true;
            renderError = QString::fromUtf8(e.what());
        }

        if (!aborted && gen == renderGen_.load()) {
            QImage img = toQImage(out, outW, outH, ch);
            QMetaObject::invokeMethod(
                this,
                [this, img, v, gen, key] {
                    const RenderJobKey current = renderJobKey(
                        viewport_->currentView(), RenderQuality::Exact);
                    // Display only if this is still the view on screen —
                    // a newer cache hit may have replaced it without
                    // cancelling this render.
                    if (gen == renderGen_.load() &&
                        renderResultIsCurrent(key, current)) {
                        cacheStore(key, img);
                        viewport_->setPreview(img, v);
                        shownRev_ = key.editRevision;
                        viewport_->setOverlay({});
                        setPreviewLight(
                            PreviewLight::Green,
                            QStringLiteral("pixel-perfect (full-res)"));
                    }
                },
                Qt::QueuedConnection);
        } else if (!renderError.isEmpty() && gen == renderGen_.load()) {
            QMetaObject::invokeMethod(
                this,
                [this, gen, renderError] {
                    if (gen == renderGen_.load())
                        setPreviewLight(PreviewLight::Red, renderError);
                },
                Qt::QueuedConnection);
        }
    }, [this, key](const QString& error) {
        QMetaObject::invokeMethod(
            this,
            [this, key, error] {
                const RenderJobKey current = renderJobKey(
                    viewport_->currentView(), RenderQuality::Exact);
                if (renderResultIsCurrent(key, current))
                    setPreviewLight(PreviewLight::Red, error);
            },
            Qt::QueuedConnection);
    });
}

void MainWindow::exportImage() {
    if (!doc_ || !doc_->isLoaded()) {
        QMessageBox::information(this, QStringLiteral("Export"),
                                 QStringLiteral("Open an image first."));
        return;
    }
    if (exporting_.load()) return;

    // Single dialog with a visible, editable destination (defaults next to
    // the source image) so there is never any doubt where the file goes.
    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("Export"));
    auto* form = new QFormLayout(&dlg);

    QFileInfo src(doc_->path());
    // Default to the directory of the previous export when there is one.
    QString lastDir = QSettings().value(QStringLiteral("lastExportDir")).toString();
    QDir defaultDir = (!lastDir.isEmpty() && QDir(lastDir).exists())
                          ? QDir(lastDir)
                          : src.dir();

    // The filename is built from a configurable token pattern and always
    // resolved to a name that doesn't already exist, so an export never
    // silently overwrites the previous one.
    const QString pattern =
        QSettings()
            .value(QStringLiteral("exportNamePattern"),
                   QStringLiteral("{name}_grain_{seq}"))
            .toString();
    const int seqStart = QSettings().value(QStringLiteral("exportSeq"), 1).toInt();
    int usedSeq = seqStart;
    auto uniquePath = [&](const QDir& dir, const QString& pat,
                          const QString& ext) -> QString {
        const bool hasSeq = pat.contains(QStringLiteral("{seq}"));
        int seq = seqStart;
        QString baseName = expandExportName(pat, seq);
        QString cand = dir.filePath(baseName + QStringLiteral(".") + ext);
        int dedupe = 1;
        while (QFileInfo::exists(cand)) {
            if (hasSeq)
                baseName = expandExportName(pat, ++seq);
            else
                baseName = expandExportName(pat, seq) +
                           QStringLiteral("-%1").arg(++dedupe);
            cand = dir.filePath(baseName + QStringLiteral(".") + ext);
        }
        usedSeq = seq;
        return cand;
    };

    auto* patternEdit = new QLineEdit(pattern);
    patternEdit->setToolTip(QStringLiteral(
        "Filename tokens:  {name} source name · {date} · {time} · {seq} "
        "auto-incrementing number · {grain} applied layers · {hash} settings "
        "fingerprint · {dim} pixel size"));
    auto* pathEdit =
        new QLineEdit(uniquePath(defaultDir, pattern, QStringLiteral("tif")));
    pathEdit->setObjectName(QStringLiteral("exportPath"));
    pathEdit->setMinimumWidth(380);
    auto* browse = new QPushButton(QStringLiteral("Browse…"));
    connect(browse, &QPushButton::clicked, &dlg, [&dlg, pathEdit] {
        QString p = QFileDialog::getSaveFileName(
            &dlg, QStringLiteral("Export to"), pathEdit->text(),
            QStringLiteral("TIFF (*.tif *.tiff);;PNG (*.png)"));
        if (!p.isEmpty()) pathEdit->setText(p);
    });
    // Re-resolve the path whenever the pattern changes, honouring whatever
    // directory / extension is currently in the path field.
    connect(patternEdit, &QLineEdit::editingFinished, &dlg,
            [&, pathEdit, patternEdit] {
                QFileInfo cur(pathEdit->text());
                QDir dir = cur.dir().exists() ? cur.dir() : defaultDir;
                const QString ext = cur.suffix().isEmpty()
                                        ? QStringLiteral("tif")
                                        : cur.suffix();
                pathEdit->setText(
                    uniquePath(dir, patternEdit->text().trimmed(), ext));
            });
    auto* pathRow = new QWidget;
    auto* pathLay = new QHBoxLayout(pathRow);
    pathLay->setContentsMargins(0, 0, 0, 0);
    pathLay->addWidget(pathEdit, 1);
    pathLay->addWidget(browse);
    form->addRow(QStringLiteral("Name pattern"), patternEdit);
    form->addRow(QStringLiteral("Save to"), pathRow);

    auto* depth = new QComboBox;
    depth->addItems({QStringLiteral("16-bit (fine art)"), QStringLiteral("8-bit (web)")});
    auto* dpi = new QSpinBox;
    dpi->setRange(0, 1200);
    dpi->setValue(300);
    dpi->setSpecialValueText(QStringLiteral("none"));
    auto* comp = new QComboBox;
    comp->addItems({QStringLiteral("zip"), QStringLiteral("lzw"), QStringLiteral("none")});
    auto* plate = new QCheckBox(QStringLiteral("Also export grain plate"));
    plate->setObjectName(QStringLiteral("exportGrainPlate"));
    auto* openAfter = new QCheckBox(
        QStringLiteral("Open in default app when done"));
    openAfter->setChecked(
        QSettings().value(QStringLiteral("openAfterExport"), true).toBool());
    auto* colour = new QComboBox;
    colour->addItems({QStringLiteral("RGB"), QStringLiteral("Greyscale")});
    colour->setCurrentIndex(
        QSettings().value(QStringLiteral("exportGray"), false).toBool() ? 1 : 0);
    auto* graySpace = new QComboBox;
    graySpace->addItems({QStringLiteral("Gamma 2.2 (sGray)"),
                         QStringLiteral("Gamma 1.8"), QStringLiteral("Linear")});
    graySpace->setCurrentIndex(
        QSettings().value(QStringLiteral("exportGrayGamma"), 0).toInt());
    graySpace->setEnabled(colour->currentIndex() == 1);
    graySpace->setToolTip(QStringLiteral(
        "Grey working gamma embedded in the single-channel output — the "
        "Photoshop 'Gray Gamma' convention. 16-bit greyscale is ~1/3 the "
        "file size."));
    connect(colour, &QComboBox::currentIndexChanged, graySpace,
            [graySpace](int i) { graySpace->setEnabled(i == 1); });
    form->addRow(QStringLiteral("Colour"), colour);
    form->addRow(QStringLiteral("Grey space"), graySpace);
    form->addRow(QStringLiteral("Bit depth"), depth);
    form->addRow(QStringLiteral("DPI"), dpi);
    form->addRow(QStringLiteral("TIFF compression"), comp);
    form->addRow(plate);
    form->addRow(openAfter);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(bb);
    if (dlg.exec() != QDialog::Accepted) return;

    // No transparency policy exists for a greyscale export of a source
    // that carries alpha: refuse before any destination file is touched,
    // matching openWriter's own refusal so the two can never disagree.
    if (colour->currentIndex() == 1 && doc_->info().channels == 4) {
        QMessageBox::warning(this, QStringLiteral("Export"),
            QStringLiteral(
                "Greyscale export has no transparency policy for this "
                "image's alpha channel.\n\nFlatten against a matte, or "
                "export in colour, before requesting a greyscale file."));
        return;
    }

    QString path = pathEdit->text().trimmed();
    if (path.isEmpty()) return;
    if (QFileInfo(path).suffix().isEmpty()) path += QStringLiteral(".tif");
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix != QStringLiteral("tif") && suffix != QStringLiteral("tiff") &&
        suffix != QStringLiteral("png")) {
        QMessageBox::warning(this, QStringLiteral("Export"),
                             QStringLiteral("Choose a TIFF or PNG filename."));
        return;
    }
    const bool wantPlate = plate->isChecked();
    const QString platePath = grainPlatePath(path);
    QStringList destinations{path};
    if (wantPlate) destinations << platePath;
    QStringList existing;
    for (const QString& destination : destinations) {
        const QFileInfo target(destination);
        if (target.isDir() || (!target.canonicalFilePath().isEmpty() &&
            target.canonicalFilePath() == QFileInfo(doc_->path()).canonicalFilePath())) {
            QMessageBox::warning(this, QStringLiteral("Export"),
                QStringLiteral("Choose an output file separate from the source image:\n%1")
                    .arg(destination));
            return;
        }
        if (target.exists()) existing << QDir::toNativeSeparators(target.absoluteFilePath());
    }
    if (!existing.isEmpty() &&
        QMessageBox::question(this, QStringLiteral("Export"),
            QStringLiteral("Overwrite these existing files?\n\n%1")
                .arg(existing.join(QLatin1Char('\n'))),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
    QSettings().setValue(QStringLiteral("lastExportDir"),
                         QFileInfo(path).absolutePath());
    QSettings().setValue(QStringLiteral("exportNamePattern"),
                         patternEdit->text().trimmed());
    // Advance the sequence counter so the next export proposes a fresh number.
    if (patternEdit->text().contains(QStringLiteral("{seq}")))
        QSettings().setValue(QStringLiteral("exportSeq"), usedSeq + 1);
    QSettings().setValue(QStringLiteral("openAfterExport"),
                         openAfter->isChecked());
    QSettings().setValue(QStringLiteral("exportGray"),
                         colour->currentIndex() == 1);
    QSettings().setValue(QStringLiteral("exportGrayGamma"),
                         graySpace->currentIndex());
    const bool openWhenDone = openAfter->isChecked();

    WriterOptions wopt;
    wopt.bitDepth = depth->currentIndex() == 0 ? 16 : 8;
    wopt.dpi = static_cast<float>(dpi->value());
    wopt.compression = comp->currentText().toStdString();
    wopt.icc = doc_->info().icc;
    wopt.grayscale = colour->currentIndex() == 1;
    const double kGrayGammas[] = {2.2, 1.8, 1.0};
    wopt.grayGamma = kGrayGammas[std::clamp(graySpace->currentIndex(), 0, 2)];

    exporting_.store(true);
    progress_->setVisible(true);
    progress_->setValue(0);
    statusBar()->showMessage(QStringLiteral("Exporting…"));

    auto stack = renderStack();
    auto doc = renderDoc(); // a locked bake exports without re-rendering it
    auto plateStack = stack_; // grain plates always represent the whole look
    launchOwnedJob([this, doc, stack, plateStack, path, platePath, wopt,
                    wantPlate, openWhenDone] {
        QString err;
        try {
            // Export reads the immutable source snapshot through the
            // out-of-core pipeline: exports of any size run in bounded
            // memory regardless of the preview, and a file replaced on
            // disk after loading can never leak into the export.
            auto snap = doc->snapshot();
            if (!snap) throw std::runtime_error("no source snapshot");
            auto reader = openSnapshotReader(std::move(snap));
            const ImageInfo& info = reader->info();
            StagedImageExport stagedImage(path);
            auto writer = openWriter(stagedImage.path().toStdString(), info.width,
                                     info.height, info.channels, wopt);
            ColorManager cm(info.icc, info.channels);
            PipelineOptions opt;
            opt.progress = [this](int64_t done, int64_t total) {
                int p = static_cast<int>(100 * done / std::max<int64_t>(1, total));
                QMetaObject::invokeMethod(
                    this, [this, p] { progress_->setValue(p); },
                    Qt::QueuedConnection);
            };
            applyGrain(*reader, *writer, *stack, cm, opt);
            writer->finish();
            writer.reset();
            std::unique_ptr<StagedImageExport> stagedPlate;
            if (wantPlate) {
                WriterOptions popt = wopt;
                popt.icc.clear();
                stagedPlate = std::make_unique<StagedImageExport>(platePath);
                auto pw = openWriter(stagedPlate->path().toStdString(), info.width,
                                     info.height, 3, popt);
                renderGrainPlate(info.width, info.height, *pw, *plateStack, opt);
                pw->finish();
            }
            // Neither destination changes if rendering either image fails.
            // Each commit is atomic; two files cannot commit as one transaction.
            stagedImage.commit();
            if (stagedPlate) stagedPlate->commit();
        } catch (const std::exception& e) {
            err = QString::fromUtf8(e.what());
        }
        QMetaObject::invokeMethod(
            this,
            [this, err, path, openWhenDone] {
                exporting_.store(false);
                progress_->setVisible(false);
                if (err.isEmpty()) {
                    statusBar()->showMessage(
                        QStringLiteral("Exported %1").arg(path), 10000);
                    if (openWhenDone) {
                        // Straight into the default app; no modal needed.
                        openInDefaultApp(path);
                    } else {
                        QMessageBox done(QMessageBox::Information,
                                         QStringLiteral("Export complete"),
                                         path, QMessageBox::Ok, this);
                        auto* reveal = done.addButton(
                            QStringLiteral("Show in Finder"),
                            QMessageBox::ActionRole);
                        auto* openBtn = done.addButton(
                            QStringLiteral("Open"), QMessageBox::ActionRole);
                        done.exec();
                        if (done.clickedButton() == reveal)
                            revealInFileManager(path);
                        else if (done.clickedButton() == openBtn)
                            openInDefaultApp(path);
                    }
                } else {
                    QMessageBox::warning(this, QStringLiteral("Export failed"), err);
                }
            },
            Qt::QueuedConnection);
    }, [this](const QString& error) {
        QMetaObject::invokeMethod(
            this,
            [this, error] {
                exporting_.store(false);
                progress_->setVisible(false);
                statusBar()->showMessage(
                    QStringLiteral("Export failed: %1").arg(error), 10000);
            },
            Qt::QueuedConnection);
    });
}

QString MainWindow::expandExportName(const QString& pattern, int seq) const {
    const QString src = doc_ ? QFileInfo(doc_->path()).completeBaseName()
                             : QStringLiteral("image");
    const QDateTime now = QDateTime::currentDateTime();
    QString out = pattern;
    out.replace(QStringLiteral("{name}"), src);
    out.replace(QStringLiteral("{date}"),
                now.toString(QStringLiteral("yyyy-MM-dd")));
    out.replace(QStringLiteral("{time}"),
                now.toString(QStringLiteral("HHmmss")));
    out.replace(QStringLiteral("{seq}"),
                QStringLiteral("%1").arg(seq, 3, 10, QLatin1Char('0')));
    if (out.contains(QStringLiteral("{dim}"))) {
        const ImageInfo info = docInfo();
        out.replace(QStringLiteral("{dim}"), QStringLiteral("%1x%2")
                                                 .arg(info.width)
                                                 .arg(info.height));
    }
    // {grain}: a readable fingerprint of what was applied — the enabled
    // layer types joined, deduplicated.
    if (out.contains(QStringLiteral("{grain}"))) {
        QStringList types;
        for (const UiLayer& l : layers_)
            if (l.enabled) types << QString::fromStdString(l.type);
        types.removeDuplicates();
        QString g = types.join(QLatin1Char('-'));
        g.remove(QRegularExpression(QStringLiteral("[^A-Za-z0-9-]")));
        if (g.isEmpty()) g = QStringLiteral("clean");
        if (g.size() > 40) g = g.left(40);
        out.replace(QStringLiteral("{grain}"), g);
    }
    // {hash}: 6-char FNV-1a of the full stack JSON — a stable fingerprint
    // that changes whenever any setting changes.
    if (out.contains(QStringLiteral("{hash}"))) {
        const std::string s = stackJson().dump();
        uint32_t h = 2166136261u;
        for (unsigned char c : s) {
            h ^= c;
            h *= 16777619u;
        }
        out.replace(QStringLiteral("{hash}"),
                    QStringLiteral("%1").arg(h & 0xffffffu, 8, 16,
                                             QLatin1Char('0')));
    }
    // Filesystem hygiene: strip path separators and reserved characters.
    out.remove(QRegularExpression(QStringLiteral("[/\\\\:*?\"<>|]")));
    return out.trimmed();
}

void MainWindow::sendToLaserRasterEngine() {
    if (!doc_ || !doc_->isLoaded()) {
        QMessageBox::information(
            this, QStringLiteral("Send to Laser Raster Engine"),
            QStringLiteral("Open an image first."));
        return;
    }
    if (exporting_.load() || baking_.load()) return;

    // Render the processed result to a temp file named after the source so
    // LRE shows a sensible job title, then hand it over.
    const QString dir =
        QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) +
        QStringLiteral("/to_lre");
    QDir().mkpath(dir);
    const QString base = QFileInfo(doc_->path()).completeBaseName();
    const QString outPath =
        QDir(dir).filePath(base + QStringLiteral("_grain.tif"));

    WriterOptions wopt;
    wopt.bitDepth = 16;
    wopt.compression = "zip";
    wopt.icc = doc_->info().icc;

    exporting_.store(true);
    setPreviewLight(PreviewLight::Amber, QStringLiteral("sending to LRE…"), 0);

    auto stack = renderStack();
    auto doc = renderDoc(); // a locked bake is handed over without re-rendering
    launchOwnedJob([this, doc, stack, outPath, wopt] {
        QString err;
        try {
            auto snap = doc->snapshot();
            if (!snap) throw std::runtime_error("no source snapshot");
            auto reader = openSnapshotReader(std::move(snap));
            const ImageInfo& info = reader->info();
            auto writer = openWriter(outPath.toStdString(), info.width,
                                     info.height, info.channels, wopt);
            ColorManager cm(info.icc, info.channels);
            PipelineOptions opt;
            opt.progress = [this](int64_t done, int64_t total) {
                int p = static_cast<int>(100 * done /
                                         std::max<int64_t>(1, total));
                QMetaObject::invokeMethod(
                    this,
                    [this, p] {
                        setPreviewLight(PreviewLight::Amber,
                                        QStringLiteral("sending to LRE…"), p);
                    },
                    Qt::QueuedConnection);
            };
            applyGrain(*reader, *writer, *stack, cm, opt);
            writer->finish();
        } catch (const std::exception& e) {
            err = QString::fromUtf8(e.what());
        }
        QMetaObject::invokeMethod(
            this,
            [this, err, outPath] {
                exporting_.store(false);
                if (!err.isEmpty()) {
                    setPreviewLight(PreviewLight::Red,
                                    QStringLiteral("send to LRE failed"));
                    statusBar()->showMessage(
                        QStringLiteral("Send to LRE failed: %1").arg(err),
                        8000);
                    return;
                }
                if (openInLaserRasterEngine(outPath)) {
                    setPreviewLight(PreviewLight::Green,
                                    QStringLiteral("sent to LRE"));
                    statusBar()->showMessage(
                        QStringLiteral("Sent to Laser Raster Engine"), 6000);
                } else {
                    setPreviewLight(PreviewLight::Red,
                                    QStringLiteral("LRE not found"));
                    QMessageBox::warning(
                        this, QStringLiteral("Send to Laser Raster Engine"),
                        QStringLiteral(
                            "Couldn't find the Laser Raster Engine app. The "
                            "rendered file is here:\n%1")
                            .arg(outPath));
                }
            },
            Qt::QueuedConnection);
    }, [this](const QString& error) {
        QMetaObject::invokeMethod(
            this,
            [this, error] {
                exporting_.store(false);
                setPreviewLight(PreviewLight::Red,
                                QStringLiteral("send to LRE failed"));
                statusBar()->showMessage(
                    QStringLiteral("Send to LRE failed: %1").arg(error),
                    8000);
            },
            Qt::QueuedConnection);
    });
}

} // namespace grain
