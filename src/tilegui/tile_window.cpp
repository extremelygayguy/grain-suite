#include "tilegui/tile_window.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTimer>
#include <QToolBar>
#include <QUrl>

#include <fstream>
#include <thread>

#include "core/color.h"
#include "core/pipeline.h"
#include "core/stack.h"
#include "gui/style_kit.h"
#include "io/image_io.h"
#include "io/pdf_io.h"
#include "io/resample_reader.h"
#include "screen/plane_writer.h"
#include "tile/marks.h"
#include "tile/sheet_raster.h"
#include "tilegui/poster_viewport.h"

namespace grain {

namespace {

QString droppedImage(const QMimeData* mime) {
    if (!mime->hasUrls()) return {};
    for (const QUrl& url : mime->urls()) {
        const QString p = url.toLocalFile();
        const QString ext = QFileInfo(p).suffix().toLower();
        if (ext == "tif" || ext == "tiff" || ext == "png" || ext == "jpg" ||
            ext == "jpeg" || isRawExtension(ext.toStdString()))
            return p;
    }
    return {};
}

} // namespace

TileWindow::TileWindow() {
    setWindowTitle(QStringLiteral("Tile Studio"));
    resize(1280, 840);
    setAcceptDrops(true);

    viewport_ = new PosterViewport;

    auto* controlScroll = new QScrollArea;
    controlScroll->setWidget(buildControls());
    controlScroll->setWidgetResizable(true);
    controlScroll->setFrameShape(QFrame::NoFrame);

    auto* split = new QSplitter;
    split->addWidget(controlScroll);
    split->addWidget(viewport_);
    split->setStretchFactor(1, 1);
    split->setSizes({340, 940});
    setCentralWidget(split);

    // --- toolbar ---
    auto* tb = addToolBar(QStringLiteral("Main"));
    tb->setMovable(false);
    tb->addAction(QStringLiteral("Open Image…"), this, &TileWindow::openImage);
    tb->addAction(QStringLiteral("Load Grain Preset…"), this,
                  &TileWindow::loadPreset);
    tb->addSeparator();
    tb->addAction(QStringLiteral("Render Preflight"),
                  QKeySequence(QStringLiteral("Ctrl+R")), this,
                  &TileWindow::renderPreflight);
    tb->addAction(QStringLiteral("Export PDF…"),
                  QKeySequence(QStringLiteral("Ctrl+E")), this,
                  &TileWindow::exportPdf);
    tb->addSeparator();
    tb->addWidget(new QLabel(QStringLiteral(" Zoom: ")));
    zoomBox_ = new QComboBox;
    zoomBox_->addItems({QStringLiteral("Fit"), QStringLiteral("50%"),
                        QStringLiteral("100%"), QStringLiteral("200%")});
    connect(zoomBox_, &QComboBox::activated, this, [this](int i) {
        const double zooms[] = {0.0, 0.5, 1.0, 2.0};
        viewport_->setZoom(zooms[i]);
    });
    tb->addWidget(zoomBox_);

    // --- menus ---
    auto* fileMenu = menuBar()->addMenu(QStringLiteral("File"));
    fileMenu->addAction(QStringLiteral("Open Image…"), QKeySequence::Open,
                        this, &TileWindow::openImage);
    fileMenu->addAction(QStringLiteral("Load Grain Preset…"), this,
                        &TileWindow::loadPreset);
    fileMenu->addSeparator();
    fileMenu->addAction(QStringLiteral("Export PDF…"),
                        QKeySequence(QStringLiteral("Ctrl+E")), this,
                        &TileWindow::exportPdf);

    auto* viewMenu = menuBar()->addMenu(QStringLiteral("View"));
    viewMenu->addAction(QStringLiteral("Zoom to 100%"),
                        QKeySequence(QStringLiteral("Ctrl+1")), this, [this] {
                            viewport_->setZoom(1.0);
                            zoomBox_->setCurrentIndex(2);
                        });
    viewMenu->addAction(QStringLiteral("Zoom to Fit && Center"),
                        QKeySequence(QStringLiteral("Ctrl+0")), this, [this] {
                            viewport_->fitAndCenter();
                            zoomBox_->setCurrentIndex(0);
                        });
    viewMenu->addAction(QStringLiteral("Zoom to 200%"),
                        QKeySequence(QStringLiteral("Ctrl+2")), this, [this] {
                            viewport_->setZoom(2.0);
                            zoomBox_->setCurrentIndex(3);
                        });
    viewMenu->addSeparator();
    auto* overlayAct = viewMenu->addAction(QStringLiteral("Sheet Overlay"));
    overlayAct->setCheckable(true);
    overlayAct->setChecked(true);
    overlayAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+G")));
    connect(overlayAct, &QAction::toggled, this,
            [this](bool on) { viewport_->setOverlayVisible(on); });

    auto* settingsMenu = menuBar()->addMenu(QStringLiteral("Settings"));
    auto* openAfter =
        settingsMenu->addAction(QStringLiteral("Open PDF after export"));
    openAfter->setCheckable(true);
    openAfter->setChecked(
        QSettings().value(QStringLiteral("openExportedPdf"), true).toBool());
    connect(openAfter, &QAction::toggled, this, [](bool on) {
        QSettings().setValue(QStringLiteral("openExportedPdf"), on);
    });

    // --- status bar ---
    statusInfo_ = new QLabel(QStringLiteral("No image loaded"));
    progress_ = new QProgressBar;
    progress_->setMaximumWidth(220);
    progress_->setVisible(false);
    statusBar()->addWidget(statusInfo_, 1);
    statusBar()->addPermanentWidget(progress_);
    setLight(Light::Red, QStringLiteral("no image"));

    debounce_ = new QTimer(this);
    debounce_->setSingleShot(true);
    debounce_->setInterval(80);
    connect(debounce_, &QTimer::timeout, this, &TileWindow::updatePreview);
    connect(viewport_, &Viewport::viewChanged, this,
            &TileWindow::schedulePreview);
}

TileWindow::~TileWindow() = default;

// ---------------------------------------------------------------- controls

QWidget* TileWindow::buildControls() {
    auto* host = new QWidget;
    auto* lay = new QVBoxLayout(host);
    lay->setContentsMargins(10, 4, 10, 10);

    const auto onChange = [this] { specChanged(); };

    // --- SHEET ---
    auto* sheetBox = new QGroupBox(QStringLiteral("SHEET"));
    auto* sheetForm = new QFormLayout(sheetBox);
    paperBox_ = new QComboBox;
    paperBox_->addItems({QStringLiteral("A4"), QStringLiteral("Letter"),
                         QStringLiteral("Custom")});
    sheetForm->addRow(QStringLiteral("Paper"), paperBox_);
    paperW_ = new QDoubleSpinBox;
    paperW_->setRange(50, 500);
    paperW_->setValue(210);
    paperW_->setSuffix(QStringLiteral(" mm"));
    paperW_->setEnabled(false);
    paperH_ = new QDoubleSpinBox;
    paperH_->setRange(50, 500);
    paperH_->setValue(297);
    paperH_->setSuffix(QStringLiteral(" mm"));
    paperH_->setEnabled(false);
    sheetForm->addRow(QStringLiteral("Width"), paperW_);
    sheetForm->addRow(QStringLiteral("Height"), paperH_);
    connect(paperBox_, &QComboBox::activated, this, [this](int i) {
        const bool custom = i == 2;
        paperW_->setEnabled(custom);
        paperH_->setEnabled(custom);
        if (i == 0) { paperW_->setValue(210); paperH_->setValue(297); }
        if (i == 1) { paperW_->setValue(215.9); paperH_->setValue(279.4); }
        spec_.sheet.paperW = paperW_->value();
        spec_.sheet.paperH = paperH_->value();
        specChanged();
    });
    const auto paperEdited = [this](double) {
        spec_.sheet.paperW = paperW_->value();
        spec_.sheet.paperH = paperH_->value();
        specChanged();
    };
    connect(paperW_, &QDoubleSpinBox::valueChanged, this, paperEdited);
    connect(paperH_, &QDoubleSpinBox::valueChanged, this, paperEdited);

    auto* landscape = new QCheckBox(QStringLiteral("Landscape"));
    connect(landscape, &QCheckBox::toggled, this, [this, onChange](bool on) {
        spec_.sheet.landscape = on;
        onChange();
    });
    sheetForm->addRow(QStringLiteral(""), landscape);
    sheetForm->addRow(
        QStringLiteral("Printer margin"),
        sliderRow(0, 10, 2, spec_.sheet.hardwareMargin, 4.23,
                  [this](double v) { spec_.sheet.hardwareMargin = v; specChanged(); }));
    sheetForm->addRow(
        QStringLiteral("Extra margin"),
        sliderRow(0, 30, 1, 0, 0,
                  [this](double v) { spec_.sheet.extraMargin = v; specChanged(); }));
    lay->addWidget(sheetBox);

    // --- POSTER ---
    auto* posterBox = new QGroupBox(QStringLiteral("POSTER"));
    auto* posterForm = new QFormLayout(posterBox);
    auto* modeBox = new QComboBox;
    modeBox->addItems({QStringLiteral("Sheet grid"),
                       QStringLiteral("Physical size"),
                       QStringLiteral("Source scale")});
    posterForm->addRow(QStringLiteral("Sizing"), modeBox);

    modeStack_ = new QStackedWidget;
    { // grid page
        auto* page = new QWidget;
        auto* f = new QFormLayout(page);
        f->setContentsMargins(0, 0, 0, 0);
        auto* cols = new QSpinBox;
        cols->setRange(1, 20);
        cols->setValue(spec_.gridCols);
        auto* rows = new QSpinBox;
        rows->setRange(1, 20);
        rows->setValue(spec_.gridRows);
        connect(cols, &QSpinBox::valueChanged, this,
                [this](int v) { spec_.gridCols = v; specChanged(); });
        connect(rows, &QSpinBox::valueChanged, this,
                [this](int v) { spec_.gridRows = v; specChanged(); });
        f->addRow(QStringLiteral("Sheets across"), cols);
        f->addRow(QStringLiteral("Sheets down"), rows);
        modeStack_->addWidget(page);
    }
    { // size page
        auto* page = new QWidget;
        auto* f = new QFormLayout(page);
        f->setContentsMargins(0, 0, 0, 0);
        auto* w = new QDoubleSpinBox;
        w->setRange(50, 5000);
        w->setValue(400);
        w->setSuffix(QStringLiteral(" mm"));
        auto* h = new QDoubleSpinBox;
        h->setRange(50, 5000);
        h->setValue(600);
        h->setSuffix(QStringLiteral(" mm"));
        spec_.targetW = 400;
        spec_.targetH = 600;
        connect(w, &QDoubleSpinBox::valueChanged, this,
                [this](double v) { spec_.targetW = v; specChanged(); });
        connect(h, &QDoubleSpinBox::valueChanged, this,
                [this](double v) { spec_.targetH = v; specChanged(); });
        f->addRow(QStringLiteral("Artwork width"), w);
        f->addRow(QStringLiteral("Artwork height"), h);
        modeStack_->addWidget(page);
    }
    { // scale page
        auto* page = new QWidget;
        auto* f = new QFormLayout(page);
        f->setContentsMargins(0, 0, 0, 0);
        f->addRow(QStringLiteral("Print px / source px"),
                  sliderRow(0.25, 8, 2, 1.0, 1.0, [this](double v) {
                      spec_.scale = v;
                      specChanged();
                  }));
        modeStack_->addWidget(page);
    }
    posterForm->addRow(modeStack_);
    connect(modeBox, &QComboBox::activated, this, [this](int i) {
        spec_.mode = i == 0   ? tile::SizeMode::Grid
                     : i == 1 ? tile::SizeMode::Size
                              : tile::SizeMode::Scale;
        modeStack_->setCurrentIndex(i);
        specChanged();
    });

    posterForm->addRow(
        QStringLiteral("Overlap"),
        sliderRow(0, 30, 1, spec_.overlap, 10,
                  [this](double v) { spec_.overlap = v; specChanged(); }));
    posterForm->addRow(
        QStringLiteral("Outer margin"),
        sliderRow(0, 50, 1, 0, 0,
                  [this](double v) { spec_.outerMargin = v; specChanged(); }));
    auto* orderBox = new QComboBox;
    orderBox->addItems({QStringLiteral("Rows first"),
                        QStringLiteral("Columns first"),
                        QStringLiteral("Serpentine")});
    connect(orderBox, &QComboBox::activated, this, [this](int i) {
        spec_.order = i == 0   ? tile::SheetOrder::RowMajor
                      : i == 1 ? tile::SheetOrder::ColumnMajor
                               : tile::SheetOrder::Serpentine;
        specChanged();
    });
    posterForm->addRow(QStringLiteral("Page order"), orderBox);
    auto* dpiBox = new QComboBox;
    dpiBox->addItems({QStringLiteral("300 dpi"), QStringLiteral("600 dpi"),
                      QStringLiteral("1200 dpi")});
    dpiBox->setCurrentIndex(1);
    connect(dpiBox, &QComboBox::activated, this, [this](int i) {
        spec_.dpi = i == 0 ? 300 : i == 1 ? 600 : 1200;
        sp_.dpi = spec_.dpi;
        specChanged();
    });
    posterForm->addRow(QStringLiteral("Resolution"), dpiBox);

    auto* trim = new QCheckBox(QStringLiteral("Trim cut lines"));
    trim->setChecked(true);
    auto* reg = new QCheckBox(QStringLiteral("Registration crosses"));
    reg->setChecked(true);
    auto* labels = new QCheckBox(QStringLiteral("Sheet labels"));
    labels->setChecked(true);
    connect(trim, &QCheckBox::toggled, this,
            [this](bool on) { spec_.trimMarks = on; specChanged(); });
    connect(reg, &QCheckBox::toggled, this,
            [this](bool on) { spec_.regMarks = on; specChanged(); });
    connect(labels, &QCheckBox::toggled, this,
            [this](bool on) { spec_.labels = on; specChanged(); });
    posterForm->addRow(QStringLiteral("Marks"), trim);
    posterForm->addRow(QStringLiteral(""), reg);
    posterForm->addRow(QStringLiteral(""), labels);
    lay->addWidget(posterBox);

    // --- SCREEN ---
    auto* screenBox = new QGroupBox(QStringLiteral("SCREEN"));
    auto* screenForm = new QFormLayout(screenBox);
    auto* typeBox = new QComboBox;
    typeBox->addItems({QStringLiteral("Blue noise (stochastic)"),
                       QStringLiteral("Clustered dot (halftone)"),
                       QStringLiteral("Error diffusion"),
                       QStringLiteral("Threshold (stack is the screen)"),
                       QStringLiteral("Continuous gray (printer dithers)")});
    screenForm->addRow(QStringLiteral("Screen"), typeBox);
    lpiRow_ = sliderRow(40, 200, 0, sp_.lpi, 106,
                        [this](double v) { sp_.lpi = static_cast<float>(v);
                                           specChanged(); });
    angleRow_ = sliderRow(0, 90, 0, sp_.angleDeg, 45,
                          [this](double v) { sp_.angleDeg =
                                                 static_cast<float>(v);
                                             specChanged(); });
    thresholdRow_ = sliderRow(0.05, 0.95, 2, sp_.threshold, 0.5,
                              [this](double v) { sp_.threshold =
                                                     static_cast<float>(v);
                                                 specChanged(); });
    screenForm->addRow(QStringLiteral("Frequency (lpi)"), lpiRow_);
    screenForm->addRow(QStringLiteral("Angle"), angleRow_);
    screenForm->addRow(QStringLiteral("Threshold"), thresholdRow_);
    screenForm->addRow(
        QStringLiteral("Highlight cutoff"),
        sliderRow(0, 0.2, 2, 0, 0, [this](double v) {
            sp_.highlightCutoff = static_cast<float>(v);
            specChanged();
        }));
    const auto syncScreenRows = [this](int i) {
        lpiRow_->setEnabled(i == 1);
        angleRow_->setEnabled(i == 1);
        thresholdRow_->setEnabled(i == 3);
    };
    syncScreenRows(0);
    connect(typeBox, &QComboBox::activated, this, [this, syncScreenRows](int i) {
        grayMode_ = i == 4;
        sp_.type = i == 1   ? screen::ScreenType::ClusteredDot
                   : i == 2 ? screen::ScreenType::ErrorDiffusion
                   : i == 3 ? screen::ScreenType::Threshold
                            : screen::ScreenType::BlueNoise;
        syncScreenRows(i);
        specChanged();
    });
    lay->addWidget(screenBox);

    // --- GRAIN ---
    auto* grainBox = new QGroupBox(QStringLiteral("GRAIN STACK"));
    auto* grainLay = new QVBoxLayout(grainBox);
    presetLabel_ = new QLabel(QStringLiteral("None — image prints as-is"));
    presetLabel_->setWordWrap(true);
    grainLay->addWidget(presetLabel_);
    auto* btnRow = new QWidget;
    auto* btnLay = new QHBoxLayout(btnRow);
    btnLay->setContentsMargins(0, 0, 0, 0);
    auto* loadBtn = new QPushButton(QStringLiteral("Load Preset…"));
    auto* clearBtn = new QPushButton(QStringLiteral("Clear"));
    connect(loadBtn, &QPushButton::clicked, this, &TileWindow::loadPreset);
    connect(clearBtn, &QPushButton::clicked, this, &TileWindow::clearPreset);
    btnLay->addWidget(loadBtn);
    btnLay->addWidget(clearBtn);
    btnLay->addStretch(1);
    grainLay->addWidget(btnRow);
    auto* hint = new QLabel(
        QStringLiteral("Presets are authored in Grain Studio; grain is "
                       "rendered at print resolution, continuous across "
                       "sheets."));
    hint->setWordWrap(true);
    hint->setStyleSheet(QStringLiteral("color: #8a8a8a; font-size: 11px;"));
    grainLay->addWidget(hint);
    lay->addWidget(grainBox);

    lay->addStretch(1);
    return host;
}

// ---------------------------------------------------------------- actions

void TileWindow::openImage() {
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("Open Image"), QString(),
        QStringLiteral("Images (*.tif *.tiff *.png *.jpg *.jpeg *.dng *.nef "
                       "*.cr2 *.cr3 *.arw *.raf *.orf *.rw2)"));
    if (!path.isEmpty()) openImagePath(path);
}

bool TileWindow::openImagePath(const QString& path) {
    QApplication::setOverrideCursor(Qt::WaitCursor);
    try {
        auto reader = openReader(path.toStdString());
        const ImageInfo& info = reader->info();
        srcW_ = info.width;
        srcH_ = info.height;
        // Grayscale draft thumb, nearest-decimated while streaming.
        const int64_t longSide = std::max(info.width, info.height);
        const int step =
            static_cast<int>(std::max<int64_t>(1, longSide / 1600));
        const int tw = static_cast<int>(info.width / step);
        const int th = static_cast<int>(info.height / step);
        thumb_ = QImage(tw, th, QImage::Format_Grayscale8);
        std::vector<float> row(static_cast<size_t>(info.width) *
                               info.channels);
        for (int64_t y = 0, ty = 0; y < info.height; ++y) {
            reader->readRows(1, row.data());
            if (y % step != 0 || ty >= th) continue;
            uchar* dst = thumb_.scanLine(static_cast<int>(ty++));
            for (int x = 0; x < tw; ++x) {
                const float* p =
                    row.data() +
                    static_cast<size_t>(x) * step * info.channels;
                float g;
                if (info.channels == 1) {
                    g = p[0];
                } else {
                    g = linearToSrgb(luma(srgbToLinear(p[0]),
                                          srgbToLinear(p[1]),
                                          srgbToLinear(p[2])));
                }
                dst[x] = static_cast<uchar>(
                    std::clamp(g, 0.0f, 1.0f) * 255.0f + 0.5f);
            }
        }
        imagePath_ = path;
        QApplication::restoreOverrideCursor();
    } catch (const std::exception& e) {
        QApplication::restoreOverrideCursor();
        QMessageBox::warning(this, QStringLiteral("Open failed"),
                             QString::fromUtf8(e.what()));
        return false;
    }
    ++paramRev_; // any previous result is for another image
    resolveLayout();
    if (layoutValid_) {
        viewport_->setImageSize(lo_.planeW, lo_.planeH);
        viewport_->fitAndCenter();
        zoomBox_->setCurrentIndex(0);
    }
    schedulePreview();
    return true;
}

void TileWindow::loadPreset() {
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("Load Grain Preset"), QString(),
        QStringLiteral("Grain presets (*.json)"));
    if (path.isEmpty()) return;
    try {
        // Parse now so errors surface immediately.
        GrainStack stack = loadStackFromFile(path.toStdString());
        std::ifstream f(path.toStdString());
        presetText_.assign(std::istreambuf_iterator<char>(f),
                           std::istreambuf_iterator<char>());
        presetPath_ = path;
        presetLabel_->setText(
            QStringLiteral("%1 — %2 layer(s)")
                .arg(QFileInfo(path).fileName())
                .arg(stack.layers.size()));
    } catch (const std::exception& e) {
        QMessageBox::warning(this, QStringLiteral("Preset error"),
                             QString::fromUtf8(e.what()));
        return;
    }
    specChanged();
}

void TileWindow::clearPreset() {
    if (presetText_.empty()) return;
    presetText_.clear();
    presetPath_.clear();
    presetLabel_->setText(QStringLiteral("None — image prints as-is"));
    specChanged();
}

// ------------------------------------------------------------------ model

void TileWindow::specChanged() {
    ++paramRev_;
    resolveLayout();
    schedulePreview();
}

void TileWindow::resolveLayout() {
    if (srcW_ <= 0) {
        layoutValid_ = false;
        return;
    }
    try {
        const int64_t oldW = layoutValid_ ? lo_.planeW : -1;
        const int64_t oldH = layoutValid_ ? lo_.planeH : -1;
        lo_ = tile::solveLayout(spec_, srcW_, srcH_);
        layoutValid_ = true;
        statusInfo_->setText(QString::fromStdString(tile::layoutReport(lo_)));
        viewport_->setLayout(lo_);
        if (lo_.planeW != oldW || lo_.planeH != oldH)
            viewport_->setImageSize(lo_.planeW, lo_.planeH);
    } catch (const std::exception& e) {
        layoutValid_ = false;
        viewport_->clearLayout();
        statusInfo_->setText(QStringLiteral("Layout: %1")
                                 .arg(QString::fromUtf8(e.what())));
        setLight(Light::Red, QStringLiteral("layout error"));
    }
}

void TileWindow::schedulePreview() { debounce_->start(); }

void TileWindow::updatePreview() {
    if (!layoutValid_) return;
    const Viewport::View v = viewport_->currentView();
    if (!v.valid()) return;
    if (resultCurrent()) {
        viewport_->setPreview(exactView(), v);
        setLight(Light::Green,
                 grayMode_ ? QStringLiteral("preflight: exact gray plane")
                          : QStringLiteral("preflight: pixel-exact dots"));
    } else {
        viewport_->setPreview(draftView(), v);
        if (!rendering_)
            setLight(Light::Amber,
                     QStringLiteral("draft — ⌘R renders the exact preflight"));
    }
}

QImage TileWindow::draftView() const {
    const Viewport::View v = viewport_->currentView();
    QImage img(v.outW, v.outH, QImage::Format_Grayscale8);
    img.fill(255);
    if (!thumb_.isNull() && lo_.artRect.w > 0) {
        QPainter p(&img);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        const double s = 1.0 / v.step;
        QRectF target((lo_.artRect.x - v.x0) * s, (lo_.artRect.y - v.y0) * s,
                      lo_.artRect.w * s, lo_.artRect.h * s);
        p.drawImage(target, thumb_);
    }
    return img;
}

QImage TileWindow::exactView() const {
    const Viewport::View v = viewport_->currentView();
    QImage img(v.outW, v.outH, QImage::Format_Grayscale8);
    img.fill(255);
    const int64_t step = v.step;
    for (int oy = 0; oy < v.outH; ++oy) {
        uchar* dst = img.scanLine(oy);
        const int64_t y0 = v.y0 + static_cast<int64_t>(oy) * step;
        const int64_t y1 = std::min<int64_t>(y0 + step, lo_.planeH);
        for (int ox = 0; ox < v.outW; ++ox) {
            const int64_t x0 = v.x0 + static_cast<int64_t>(ox) * step;
            const int64_t x1 = std::min<int64_t>(x0 + step, lo_.planeW);
            if (x0 >= lo_.planeW || y0 >= lo_.planeH) continue;
            double sum = 0.0;
            int64_t n = 0;
            for (int64_t y = y0; y < y1; ++y)
                for (int64_t x = x0; x < x1; ++x, ++n)
                    sum += resultGray_
                               ? (*gray8_)[static_cast<size_t>(y) *
                                               lo_.planeW +
                                           x] /
                                     255.0
                               : (bits_->ink(x, y) ? 0.0 : 1.0);
            dst[ox] = n ? static_cast<uchar>(sum / n * 255.0 + 0.5) : 255;
        }
    }
    return img;
}

void TileWindow::setLight(Light l, const QString& text) {
    const StatusLight sl = l == Light::Green   ? StatusLight::Green
                           : l == Light::Amber ? StatusLight::Amber
                                               : StatusLight::Red;
    viewport_->setStatus(statusColor(sl), text);
}

// ----------------------------------------------------------------- render

void TileWindow::renderPreflight() {
    if (imagePath_.isEmpty() || !layoutValid_ || rendering_) return;
    rendering_ = true;
    setLight(Light::Amber, QStringLiteral("rendering preflight…"));
    progress_->setVisible(true);
    progress_->setRange(0, 1000);
    progress_->setValue(0);

    // Snapshot everything the worker needs.
    const std::string path = imagePath_.toStdString();
    const std::string preset = presetText_;
    const tile::PosterLayout lo = lo_;
    const screen::ScreenParams sp = sp_;
    const bool gray = grayMode_;
    const uint64_t rev = paramRev_;

    std::thread([this, path, preset, lo, sp, gray, rev] {
        try {
            GrainStack stack;
            if (!preset.empty()) stack = loadStackFromJson(preset);
            auto src = openReader(path);
            const ImageInfo srcInfo = src->info();
            auto resampled = std::make_unique<ResampleReader>(
                std::move(src), lo.artRect.w, lo.artRect.h);
            ColorManager cm(srcInfo.icc, srcInfo.channels);

            auto bits = std::make_shared<screen::BitPlane>();
            auto gray8 = std::make_shared<std::vector<uint8_t>>();
            std::unique_ptr<screen::PlaneScreener> screener;
            screen::PlaneWriter::RowSink sink;
            if (gray) {
                gray8->assign(
                    static_cast<size_t>(lo.planeW) * lo.planeH, 255);
                int64_t y = 0;
                auto* g = gray8.get();
                const int64_t w = lo.planeW;
                sink = [g, w, y](const float* row, int64_t count) mutable {
                    for (int64_t r = 0; r < count; ++r, ++y) {
                        uint8_t* dst =
                            g->data() + static_cast<size_t>(y) * w;
                        for (int64_t x = 0; x < w; ++x)
                            dst[x] = static_cast<uint8_t>(
                                std::clamp(row[r * w + x], 0.0f, 1.0f) *
                                    255.0f +
                                0.5f);
                    }
                };
            } else {
                screener = std::make_unique<screen::PlaneScreener>(
                    lo.planeW, lo.planeH, sp, *bits);
                auto* sc = screener.get();
                sink = [sc](const float* row, int64_t count) {
                    sc->pushRows(row, count);
                };
            }
            screen::PlaneWriter pw(lo.planeW, lo.planeH, lo.artRect,
                                   srcInfo.channels, std::move(sink));
            PipelineOptions opt;
            opt.progress = [this](int64_t done, int64_t total) {
                const int v = static_cast<int>(1000 * done /
                                               std::max<int64_t>(1, total));
                QMetaObject::invokeMethod(
                    this, [this, v] { progress_->setValue(v); },
                    Qt::QueuedConnection);
            };
            applyGrain(*resampled, pw, stack, cm, opt);
            pw.finish();

            QMetaObject::invokeMethod(
                this,
                [this, bits, gray8, gray, rev] {
                    rendering_ = false;
                    progress_->setVisible(false);
                    bits_ = gray ? nullptr : bits;
                    gray8_ = gray ? gray8 : nullptr;
                    resultGray_ = gray;
                    resultRev_ = rev;
                    updatePreview();
                    if (pendingExport_ && resultCurrent()) {
                        pendingExport_ = false;
                        exportPdf();
                    } else if (!resultCurrent()) {
                        // Parameters moved while rendering; back to draft.
                        setLight(Light::Amber,
                                 QStringLiteral(
                                     "draft — settings changed during render"));
                    }
                    emit preflightFinished(resultCurrent());
                },
                Qt::QueuedConnection);
        } catch (const std::exception& e) {
            const QString msg = QString::fromUtf8(e.what());
            QMetaObject::invokeMethod(
                this,
                [this, msg] {
                    rendering_ = false;
                    pendingExport_ = false;
                    progress_->setVisible(false);
                    setLight(Light::Red, QStringLiteral("render failed"));
                    QMessageBox::warning(
                        this, QStringLiteral("Preflight failed"), msg);
                    emit preflightFinished(false);
                },
                Qt::QueuedConnection);
        }
    }).detach();
}

// ----------------------------------------------------------------- export

void TileWindow::exportPdf() {
    if (imagePath_.isEmpty() || !layoutValid_) return;
    if (!resultCurrent()) {
        // Render first, then export lands automatically.
        pendingExport_ = true;
        renderPreflight();
        return;
    }
    const QString defName =
        QFileInfo(imagePath_).completeBaseName() + QStringLiteral("_poster.pdf");
    const QString defDir =
        QSettings().value(QStringLiteral("lastExportDir")).toString();
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("Export PDF"),
        (defDir.isEmpty() ? QFileInfo(imagePath_).absolutePath() : defDir) +
            QStringLiteral("/") + defName,
        QStringLiteral("PDF (*.pdf)"));
    if (path.isEmpty()) return;
    QSettings().setValue(QStringLiteral("lastExportDir"),
                         QFileInfo(path).absolutePath());
    if (exportPdfTo(path) &&
        QSettings().value(QStringLiteral("openExportedPdf"), true).toBool())
        QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

bool TileWindow::exportPdfTo(const QString& path) {
    if (!layoutValid_ || !resultCurrent()) return false;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    try {
        tile::MarkOptions marks;
        marks.trim = spec_.trimMarks;
        marks.reg = spec_.regMarks;
        marks.label = spec_.labels;
        marks.totalPages = static_cast<int>(lo_.sheets.size());
        PdfWriter pdf(path.toStdString());
        screen::BitPlane sheetBits;
        std::vector<uint8_t> sheetGray;
        for (const tile::SheetTile& t : lo_.sheets) {
            PdfImagePage page;
            page.pageWmm = lo_.paperWmm;
            page.pageHmm = lo_.paperHmm;
            page.imgXmm = page.imgYmm = lo_.contentOriginMm;
            page.imgWmm =
                tile::pxToMm(static_cast<double>(lo_.sheetPxW), lo_.dpi);
            page.imgHmm =
                tile::pxToMm(static_cast<double>(lo_.sheetPxH), lo_.dpi);
            page.w = lo_.sheetPxW;
            page.h = lo_.sheetPxH;
            if (!resultGray_) {
                tile::extractSheetBits(*bits_, lo_, t, marks, sheetBits);
                page.data = sheetBits.bits.data();
                page.strideBytes = sheetBits.stride;
                page.bitsPerComponent = 1;
            } else {
                sheetGray.assign(
                    static_cast<size_t>(lo_.sheetPxW) * lo_.sheetPxH, 255);
                for (int64_t y = 0; y < t.plane.h; ++y)
                    std::memcpy(
                        sheetGray.data() +
                            static_cast<size_t>(y) * lo_.sheetPxW,
                        gray8_->data() +
                            static_cast<size_t>(t.plane.y + y) * lo_.planeW +
                            t.plane.x,
                        static_cast<size_t>(t.plane.w));
                const auto setter = [&](int64_t x, int64_t y) {
                    if (x >= 0 && y >= 0 && x < lo_.sheetPxW &&
                        y < lo_.sheetPxH)
                        sheetGray[static_cast<size_t>(y) * lo_.sheetPxW + x] =
                            0;
                };
                tile::drawSheetMarks(lo_, t, marks, setter);
                page.data = sheetGray.data();
                page.strideBytes = lo_.sheetPxW;
                page.bitsPerComponent = 8;
            }
            pdf.addImagePage(page);
        }
        pdf.finish();
        QApplication::restoreOverrideCursor();
        statusBar()->showMessage(
            QStringLiteral("Exported %1 (%2 pages)")
                .arg(path)
                .arg(lo_.sheets.size()),
            6000);
        return true;
    } catch (const std::exception& e) {
        QApplication::restoreOverrideCursor();
        QMessageBox::warning(this, QStringLiteral("Export failed"),
                             QString::fromUtf8(e.what()));
        return false;
    }
}

// ------------------------------------------------------------- drag & drop

void TileWindow::dragEnterEvent(QDragEnterEvent* e) {
    if (!droppedImage(e->mimeData()).isEmpty()) e->acceptProposedAction();
}

void TileWindow::dropEvent(QDropEvent* e) {
    const QString p = droppedImage(e->mimeData());
    if (!p.isEmpty()) openImagePath(p);
}

} // namespace grain
