#include "tilegui/tile_window.h"

#include <QApplication>
#include <QCheckBox>
#include <QAbstractSpinBox>
#include <QComboBox>
#include <QLineEdit>
#include <QPushButton>
#include <QDir>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QTableWidget>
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
#include <QColorDialog>
#include <QColorSpace>
#include <QImageReader>
#include <QPainter>
#ifdef TILESTUDIO_HAS_QTPDF
#include <QPdfDocument>
#endif
#include <QProgressBar>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSlider>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTabBar>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QUrl>

#include <fstream>
#include <cmath>
#include <iterator>
#include <nlohmann/json.hpp>
#include <optional>
#include <thread>

#include "core/parallel.h"
#include "gui/curve_widget.h"
#include "gui/levels_widget.h"
#include "gui/panel_stack.h"
#include "gui/style_kit.h"
#include "io/image_io.h"
#include "io/mem_reader.h"
#include "io/pdf_io.h"
#include "io/print_cups.h"
#include "io/resample_reader.h"
#include "screen/plane_writer.h"
#include "screen/transfer.h"
#include "tile/marks.h"
#include "tile/layout_optimizer.h"
#include "tile/sheet_raster.h"
#include "tilegui/calibration_window.h"
#include "tilegui/poster_viewport.h"
#include "tilegui/print_settings_form.h"
#include "tilegui/units.h"

namespace grain {

namespace {

using nlohmann::json;

class LayoutPreview : public QWidget {
public:
    explicit LayoutPreview(const QImage& image) : image_(image) {
        setMinimumSize(280, 260);
    }
    void setLayout(const tile::PosterLayout& layout) {
        layout_ = layout;
        update();
    }
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(), QColor("#161616"));
        if (layout_.planeW <= 0 || layout_.planeH <= 0) return;
        const QRectF bounds = QRectF(rect()).adjusted(16, 16, -16, -16);
        const double scale = std::min(bounds.width() / layout_.planeW,
                                      bounds.height() / layout_.planeH);
        const QPointF origin(bounds.center().x() - layout_.planeW * scale / 2,
                              bounds.center().y() - layout_.planeH * scale / 2);
        const auto map = [&](const tile::Rect64& r) {
            return QRectF(origin.x() + r.x * scale, origin.y() + r.y * scale,
                           r.w * scale, r.h * scale);
        };
        p.fillRect(QRectF(origin, QSizeF(layout_.planeW * scale,
                                          layout_.planeH * scale)), Qt::white);
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawImage(map(layout_.artRect), image_);
        p.setPen(QPen(grain::accent(), 1));
        for (const auto& sheet : layout_.sheets) p.drawRect(map(sheet.plane));
    }
private:
    QImage image_;
    tile::PosterLayout layout_;
};

// QScrollArea does not propagate its content's minimum width to a splitter.
// With horizontal scrolling disabled it can therefore hide the right edge
// of an otherwise correctly laid-out form. Keep the splitter's width floor
// tied to the content, including changes after rebuilding or expanding it.
class ControlScrollArea : public QScrollArea {
protected:
    bool event(QEvent* e) override {
        const bool result = QScrollArea::event(e);
        if (e->type() == QEvent::LayoutRequest ||
            e->type() == QEvent::Show || e->type() == QEvent::StyleChange)
            updateWidthFloor();
        return result;
    }

    bool eventFilter(QObject* watched, QEvent* e) override {
        const bool result = QScrollArea::eventFilter(watched, e);
        if (watched == widget() &&
            (e->type() == QEvent::LayoutRequest || e->type() == QEvent::Resize))
            updateWidthFloor();
        return result;
    }

private:
    void updateWidthFloor() {
        if (!widget()) return;
        const int contentWidth = std::max(widget()->minimumSizeHint().width(),
                                          widget()->minimumWidth());
        // Reserve the scrollbar even when it is hidden so opening panels
        // cannot steal horizontal space from their controls.
        const int floor = std::max(260, contentWidth + 2 * frameWidth() +
                                           verticalScrollBar()->sizeHint().width());
        if (minimumWidth() != floor) setMinimumWidth(floor);
    }
};

// ---------------------------------------------------------------- units
//
// The Unit enum and the mm<->display conversions live in tilegui/units.h so
// the control-panel fields (here) and the viewport rulers (poster_viewport)
// share one table. Fractional inches additionally get a spinbox that
// displays and parses "1 3/8" and snaps to sixteenths.

// QDoubleSpinBox whose value is decimal inches but whose text is a
// carpenter's fraction ("1 3/8"), snapped to sixteenths.
class FractionSpinBox : public QDoubleSpinBox {
public:
    explicit FractionSpinBox(QWidget* parent = nullptr)
        : QDoubleSpinBox(parent) {
        setDecimals(4);
        setSingleStep(1.0 / 16.0);
        setSuffix(QStringLiteral(" in"));
    }

    QString textFromValue(double v) const override {
        const int sixteenths =
            static_cast<int>(std::round(std::abs(v) * 16.0));
        const int whole = sixteenths / 16;
        int num = sixteenths % 16, den = 16;
        while (num != 0 && num % 2 == 0) {
            num /= 2;
            den /= 2;
        }
        QString s = v < 0 ? QStringLiteral("-") : QString();
        if (num == 0) return s + QString::number(whole);
        if (whole == 0) return s + QStringLiteral("%1/%2").arg(num).arg(den);
        return s + QStringLiteral("%1 %2/%3").arg(whole).arg(num).arg(den);
    }

    double valueFromText(const QString& text) const override {
        QString t = text;
        t.remove(suffix());
        t = t.trimmed();
        static const QRegularExpression rx(QStringLiteral(
            R"(^\s*(?:(\d+)\s+)?(\d+)\s*/\s*(\d+)\s*$)"));
        const QRegularExpressionMatch m = rx.match(t);
        if (m.hasMatch()) {
            const double whole = m.captured(1).isEmpty()
                                     ? 0.0
                                     : m.captured(1).toDouble();
            const double den = m.captured(3).toDouble();
            return whole +
                   (den > 0 ? m.captured(2).toDouble() / den : 0.0);
        }
        return t.toDouble(); // plain decimal entry still accepted
    }

    QValidator::State validate(QString&, int&) const override {
        return QValidator::Acceptable; // parsed leniently on commit
    }
};

// label + slider + unit-aware spinbox + reset, mirroring the style-kit
// sliderRow but converting between display units and engine mm.
QWidget* dimensionRow(Unit u, double minMm, double maxMm, double valueMm,
                      double defMm,
                      const std::function<void(double)>& onChangeMm,
                      QDoubleSpinBox** outSpin = nullptr) {
    auto* host = new QWidget;
    auto* lay = new QHBoxLayout(host);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(4);
    auto* slider = new QSlider(Qt::Horizontal);
    slider->setRange(0, 1000);
    QDoubleSpinBox* spin = u == Unit::InchFraction
                               ? new FractionSpinBox
                               : new QDoubleSpinBox;
    const double minU = mmToUnit(minMm, u), maxU = mmToUnit(maxMm, u);
    spin->setRange(minU, maxU);
    if (u != Unit::InchFraction) {
        spin->setDecimals(unitDecimals(u));
        spin->setSingleStep(std::pow(0.1, unitDecimals(u)) * 10.0);
        spin->setSuffix(unitSuffix(u));
    }
    spin->setValue(mmToUnit(valueMm, u));
    const auto toSlider = [minU, maxU](double v) {
        return static_cast<int>((v - minU) / (maxU - minU) * 1000.0 + 0.5);
    };
    slider->setValue(toSlider(spin->value()));
    QObject::connect(slider, &QSlider::valueChanged, spin, [=](int s) {
        double v = minU + (maxU - minU) * s / 1000.0;
        if (u == Unit::InchFraction) v = std::round(v * 16.0) / 16.0;
        if (std::abs(v - spin->value()) > 1e-9) spin->setValue(v);
    });
    QObject::connect(spin, &QDoubleSpinBox::valueChanged, slider,
                     [=](double v) {
                         QSignalBlocker block(slider);
                         slider->setValue(toSlider(v));
                         onChangeMm(unitToMm(v, u));
                     });
    auto* reset = new QToolButton;
    reset->setText(QStringLiteral("↺"));
    reset->setToolTip(QStringLiteral("Reset"));
    reset->setAutoRaise(true);
    QObject::connect(reset, &QToolButton::clicked, spin, [spin, defMm, u] {
        spin->setValue(mmToUnit(defMm, u));
    });
    lay->addWidget(slider, 1);
    lay->addWidget(spin);
    lay->addWidget(reset);
    if (outSpin) *outSpin = spin;
    return host;
}

// Unit-aware plain spinbox (no slider) for larger dimensions.
QDoubleSpinBox* dimensionSpin(Unit u, double minMm, double maxMm,
                              double valueMm,
                              const std::function<void(double)>& onChangeMm) {
    QDoubleSpinBox* spin = u == Unit::InchFraction
                               ? new FractionSpinBox
                               : new QDoubleSpinBox;
    spin->setRange(mmToUnit(minMm, u), mmToUnit(maxMm, u));
    if (u != Unit::InchFraction) {
        spin->setDecimals(unitDecimals(u));
        spin->setSuffix(unitSuffix(u));
    }
    spin->setValue(mmToUnit(valueMm, u));
    QObject::connect(spin, &QDoubleSpinBox::valueChanged, spin,
                     [u, onChangeMm](double v) { onChangeMm(unitToMm(v, u)); });
    return spin;
}

// SCREEN combo order <-> engine type (gray mode is the last combo entry).
// Pink/brown/value noise are parked for now: the engine and tests keep
// them alive, but they are not exposed here or in the CLI.
constexpr screen::ScreenType kScreenTypes[] = {
    screen::ScreenType::BlueNoise, screen::ScreenType::WhiteNoise,
    screen::ScreenType::ClusteredDot, screen::ScreenType::ErrorDiffusion,
    screen::ScreenType::Threshold,
};
constexpr int kScreenCount = 5;
constexpr int kGrayIdx = kScreenCount;

int screenIndexFor(screen::ScreenType t, bool grayMode) {
    if (grayMode) return kGrayIdx;
    for (int i = 0; i < kScreenCount; ++i)
        if (kScreenTypes[i] == t) return i;
    return 0;
}

// Formats the engine streams natively vs. ones imported through Qt (HEIC
// via the OS codecs, PDF pages rasterized via QtPdf). Qt imports decode
// once into the in-memory 16-bit cache; renders then read the cache
// through MemReader exactly like camera RAW does.
bool isQtImportFormat(const QString& ext) {
    return ext == QStringLiteral("heic") || ext == QStringLiteral("heif")
#ifdef TILESTUDIO_HAS_QTPDF
           || ext == QStringLiteral("pdf")
#endif
        ;
}

bool isImageFile(const QString& p) {
    const QString ext = QFileInfo(p).suffix().toLower();
    return ext == "tif" || ext == "tiff" || ext == "png" || ext == "jpg" ||
           ext == "jpeg" || isQtImportFormat(ext) ||
           isRawExtension(ext.toStdString());
}

std::shared_ptr<std::vector<uint16_t>> decodeViaQt(const QString& path,
                                                   ImageInfo& info) {
    QImage img;
    const QString ext = QFileInfo(path).suffix().toLower();
#ifdef TILESTUDIO_HAS_QTPDF
    if (ext == QStringLiteral("pdf")) {
        QPdfDocument doc;
        if (doc.load(path) != QPdfDocument::Error::None ||
            doc.pageCount() < 1)
            throw std::runtime_error("cannot open PDF");
        // Rasterize page 1 at 600 dpi, capped at ~250 MP.
        const QSizeF pts = doc.pagePointSize(0);
        double scale = 600.0 / 72.0;
        const double mp = pts.width() * pts.height() * scale * scale;
        if (mp > 250e6) scale *= std::sqrt(250e6 / mp);
        const QSize px(std::max(1, static_cast<int>(pts.width() * scale)),
                       std::max(1, static_cast<int>(pts.height() * scale)));
        const QImage page = doc.render(0, px);
        if (page.isNull()) throw std::runtime_error("PDF render failed");
        img = QImage(page.size(), QImage::Format_RGB32);
        img.fill(Qt::white); // PDFs can be transparent; paper is white
        QPainter p(&img);
        p.drawImage(0, 0, page);
    } else
#endif
    {
        QImageReader r(path);
        r.setAutoTransform(true); // honor EXIF orientation
        img = r.read();
        if (img.isNull())
            throw std::runtime_error(
                (QStringLiteral("cannot decode %1: %2")
                     .arg(path, r.errorString()))
                    .toStdString());
    }
    // Carry the embedded profile (HEICs are often Display P3) into the
    // gray conversion.
    const QByteArray icc = img.colorSpace().iccProfile();
    img.convertTo(QImage::Format_RGBX64);
    if (img.isNull()) throw std::runtime_error("image conversion failed");

    info = ImageInfo{};
    info.width = img.width();
    info.height = img.height();
    info.channels = 3;
    info.bitDepth = 16;
    info.icc.assign(icc.begin(), icc.end());
    auto cache = std::make_shared<std::vector<uint16_t>>(
        static_cast<size_t>(info.width) * info.height * 3);
    for (int64_t y = 0; y < info.height; ++y) {
        const quint16* src =
            reinterpret_cast<const quint16*>(img.constScanLine(
                static_cast<int>(y)));
        uint16_t* dst =
            cache->data() + static_cast<size_t>(y) * info.width * 3;
        for (int64_t x = 0; x < info.width; ++x) {
            dst[x * 3] = src[x * 4];
            dst[x * 3 + 1] = src[x * 4 + 1];
            dst[x * 3 + 2] = src[x * 4 + 2];
        }
    }
    return cache;
}

QStringList droppedFiles(const QMimeData* mime) {
    QStringList out;
    if (!mime->hasUrls()) return out;
    for (const QUrl& url : mime->urls()) {
        const QString p = url.toLocalFile();
        if (isImageFile(p) || QFileInfo(p).suffix().toLower() == "json")
            out << p;
    }
    return out;
}

// ---------------------------------------------------------------- pipeline

// The purely gray render: source -> working gray (ICC, intent) ->
// resample -> tone LUT -> 8-bit plane -> screen (or gray store). Free
// function so the interactive preflight and the batch exporter share it.
struct PlaneResult {
    std::shared_ptr<screen::BitPlane> bits;
    std::shared_ptr<std::vector<uint8_t>> gray8;
};

PlaneResult renderPlane(const std::string& path,
                        std::shared_ptr<std::vector<uint16_t>> cache,
                        const ImageInfo& cacheInfo,
                        const tile::PosterLayout& lo,
                        const screen::ScreenParams& sp,
                        const screen::GraySpace& gs,
                        const screen::ToneParams& tone, bool gray,
                        const std::function<void(int)>& progressPermille) {
    std::unique_ptr<ImageReader> src =
        cache ? std::make_unique<MemReader>(cache, cacheInfo)
              : openReader(path);
    auto grayRd = std::make_unique<screen::GrayReader>(std::move(src), gs);
    auto resampled = std::make_unique<ResampleReader>(
        std::move(grayRd), lo.artRect.w, lo.artRect.h);

    PlaneResult res;
    res.bits = std::make_shared<screen::BitPlane>();
    res.gray8 = std::make_shared<std::vector<uint8_t>>();
    std::unique_ptr<screen::PlaneScreener> screener;
    screen::PlaneWriter::RowSink sink;
    if (gray) {
        res.gray8->assign(static_cast<size_t>(lo.planeW) * lo.planeH, 255);
        int64_t y = 0;
        auto* g = res.gray8.get();
        const int64_t w = lo.planeW;
        sink = [g, w, y](const uint8_t* rows, int64_t count) mutable {
            std::memcpy(g->data() + static_cast<size_t>(y) * w, rows,
                        static_cast<size_t>(count) * w);
            y += count;
        };
        res.bits.reset();
    } else {
        screener = std::make_unique<screen::PlaneScreener>(
            lo.planeW, lo.planeH, sp, *res.bits);
        auto* sc = screener.get();
        sink = [sc](const uint8_t* rows, int64_t count) {
            sc->pushRows(rows, count);
        };
        res.gray8.reset();
    }
    screen::PlaneWriter pw(lo.planeW, lo.planeH, lo.artRect,
                           screen::buildToneLut(tone), std::move(sink));
    constexpr int kBand = 512;
    std::vector<float> buf(static_cast<size_t>(kBand) * lo.artRect.w);
    for (int64_t done = 0; done < lo.artRect.h;) {
        const int n =
            static_cast<int>(std::min<int64_t>(kBand, lo.artRect.h - done));
        resampled->readRows(n, buf.data());
        pw.writeRows(n, buf.data());
        done += n;
        if (progressPermille)
            progressPermille(static_cast<int>(1000 * done / lo.artRect.h));
    }
    pw.finish();
    return res;
}

// Sheet extraction + marks + PDF, from a finished plane.
void writePosterPdf(const tile::PosterLayout& lo,
                    const tile::PosterSpec& spec, double grayGamma,
                    const screen::BitPlane* bits,
                    const std::vector<uint8_t>* gray8, const QString& path) {
    tile::MarkOptions marks;
    marks.trim = spec.trimMarks;
    marks.reg = spec.regMarks;
    marks.label = spec.labels;
    marks.totalPages = static_cast<int>(lo.sheets.size());
    PdfWriter pdf(path.toStdString());
    screen::BitPlane sheetBits;
    std::vector<uint8_t> sheetGray;
    for (const tile::SheetTile& t : lo.sheets) {
        PdfImagePage page;
        page.pageWmm = lo.paperWmm;
        page.pageHmm = lo.paperHmm;
        page.imgXmm = lo.contentOriginXmm;
        page.imgYmm = lo.contentOriginYmm;
        page.imgWmm = tile::pxToMm(static_cast<double>(lo.sheetPxW), lo.dpi);
        page.imgHmm = tile::pxToMm(static_cast<double>(lo.sheetPxH), lo.dpi);
        page.w = lo.sheetPxW;
        page.h = lo.sheetPxH;
        if (bits) {
            tile::extractSheetBits(*bits, lo, t, marks, sheetBits);
            page.data = sheetBits.bits.data();
            page.strideBytes = sheetBits.stride;
            page.bitsPerComponent = 1;
        } else {
            sheetGray.assign(
                static_cast<size_t>(lo.sheetPxW) * lo.sheetPxH, 255);
            for (int64_t y = 0; y < t.plane.h; ++y)
                std::memcpy(sheetGray.data() +
                                static_cast<size_t>(y) * lo.sheetPxW,
                            gray8->data() +
                                static_cast<size_t>(t.plane.y + y) *
                                    lo.planeW +
                                t.plane.x,
                            static_cast<size_t>(t.plane.w));
            const auto setter = [&](int64_t x, int64_t y) {
                if (x >= 0 && y >= 0 && x < lo.sheetPxW && y < lo.sheetPxH)
                    sheetGray[static_cast<size_t>(y) * lo.sheetPxW + x] = 0;
            };
            tile::drawSheetMarks(lo, t, marks, setter);
            page.data = sheetGray.data();
            page.strideBytes = lo.sheetPxW;
            page.bitsPerComponent = 8;
            page.calGrayGamma = grayGamma;
        }
        pdf.addImagePage(page);
    }
    pdf.finish();
}

// ------------------------------------------------------- preset (de)serial

json settingsToJson(const tile::PosterSpec& spec,
                    const screen::ScreenParams& sp,
                    const screen::GraySpace& gs,
                    const screen::ToneParams& tone, bool grayMode) {
    json j;
    j["tileStudioLayout"] = 1;
    j["sheet"] = {{"paperW", spec.sheet.paperW},
                  {"paperH", spec.sheet.paperH},
                  {"landscape", spec.sheet.landscape},
                  {"hardwareMargin", spec.sheet.hardwareMargin},
                  {"marginLeft", spec.marginLeft},
                  {"marginRight", spec.marginRight},
                  {"marginTop", spec.marginTop},
                  {"marginBottom", spec.marginBottom}};
    j["poster"] = {{"mode", static_cast<int>(spec.mode)},
                   {"gridCols", spec.gridCols},
                   {"gridRows", spec.gridRows},
                   {"targetW", spec.targetW},
                   {"targetH", spec.targetH},
                   {"scale", spec.scale},
                   {"overlap", spec.overlap},
                   {"order", static_cast<int>(spec.order)},
                   {"dpi", spec.dpi},
                   {"trimMarks", spec.trimMarks},
                   {"regMarks", spec.regMarks},
                   {"labels", spec.labels}};
    j["color"] = {{"gamma", gs.gamma},
                  {"intent", gs.intent},
                  {"blackPointComp", gs.blackPointComp}};
    json curvePts = json::array();
    for (const CurvePoint& p : tone.curve.points())
        curvePts.push_back({p.x, p.y});
    j["tone"] = {{"levels",
                  {{"inBlack", tone.levels.inBlack},
                   {"inWhite", tone.levels.inWhite},
                   {"gamma", tone.levels.gamma},
                   {"outBlack", tone.levels.outBlack},
                   {"outWhite", tone.levels.outWhite}}},
                 {"curve", curvePts}};
    j["screen"] = {{"type", static_cast<int>(sp.type)},
                   {"grayMode", grayMode},
                   {"threshold", sp.threshold},
                   {"lpi", sp.lpi},
                   {"angle", sp.angleDeg},
                   {"dotSize", sp.dotSize},
                   {"seed", sp.seed},
                   {"blueMix", sp.blueMix},
                   {"highlightCutoff", sp.highlightCutoff}};
    return j;
}

void settingsFromJson(const json& j, tile::PosterSpec& spec,
                      screen::ScreenParams& sp, screen::GraySpace& gs,
                      screen::ToneParams& tone, bool& grayMode) {
    if (!j.contains("tileStudioLayout"))
        throw std::runtime_error("not a Laser Raster Engine layout preset");
    const json& sh = j.at("sheet");
    spec.sheet.paperW = sh.value("paperW", 210.0);
    spec.sheet.paperH = sh.value("paperH", 297.0);
    spec.sheet.landscape = sh.value("landscape", false);
    spec.sheet.hardwareMargin = sh.value("hardwareMargin", 4.32);
    // Legacy presets carried one uniform extra margin.
    const double legacy = sh.value("extraMargin", 0.0);
    spec.marginLeft = sh.value("marginLeft", legacy);
    spec.marginRight = sh.value("marginRight", legacy);
    spec.marginTop = sh.value("marginTop", legacy);
    spec.marginBottom = sh.value("marginBottom", legacy);
    const json& po = j.at("poster");
    spec.mode = static_cast<tile::SizeMode>(po.value("mode", 0));
    spec.gridCols = po.value("gridCols", 2);
    spec.gridRows = po.value("gridRows", 2);
    spec.targetW = po.value("targetW", 400.0);
    spec.targetH = po.value("targetH", 600.0);
    spec.scale = po.value("scale", 1.0);
    spec.overlap = po.value("overlap", 10.0);
    spec.order = static_cast<tile::SheetOrder>(po.value("order", 0));
    spec.dpi = po.value("dpi", 600);
    spec.trimMarks = po.value("trimMarks", true);
    spec.regMarks = po.value("regMarks", true);
    spec.labels = po.value("labels", true);
    const json& co = j.at("color");
    gs.gamma = co.value("gamma", 2.2);
    gs.intent = co.value("intent", 1);
    gs.blackPointComp = co.value("blackPointComp", true);
    const json& to = j.at("tone");
    const json& lv = to.at("levels");
    tone.levels.inBlack = lv.value("inBlack", 0.0f);
    tone.levels.inWhite = lv.value("inWhite", 1.0f);
    tone.levels.gamma = lv.value("gamma", 1.0f);
    tone.levels.outBlack = lv.value("outBlack", 0.0f);
    tone.levels.outWhite = lv.value("outWhite", 1.0f);
    std::vector<CurvePoint> pts;
    for (const json& p : to.value("curve", json::array()))
        pts.push_back({p.at(0).get<float>(), p.at(1).get<float>()});
    tone.curve = pts.empty() ? Curve() : Curve(std::move(pts));
    const json& sc = j.at("screen");
    sp.type = static_cast<screen::ScreenType>(sc.value("type", 1));
    // Pink/brown/value are parked: presets referencing them fall back to
    // blue noise until they return.
    if (sp.type == screen::ScreenType::PinkNoise ||
        sp.type == screen::ScreenType::BrownNoise ||
        sp.type == screen::ScreenType::ValueNoise)
        sp.type = screen::ScreenType::BlueNoise;
    grayMode = sc.value("grayMode", false);
    sp.threshold = sc.value("threshold", 0.5f);
    sp.lpi = sc.value("lpi", 106.0f);
    sp.angleDeg = sc.value("angle", 45.0f);
    sp.dotSize = sc.value("dotSize", 1);
    sp.seed = sc.value("seed", 1u);
    sp.blueMix = sc.value("blueMix", 0.0f);
    sp.highlightCutoff = sc.value("highlightCutoff", 0.0f);
    sp.dpi = spec.dpi;
    sp.grayGamma = static_cast<float>(gs.gamma);
}

// Every field bindProfile() looks at, flattened into one comparable string.
// Deliberately includes the SOFT fields (paper, hardware margin, gray gamma)
// as well as the hard ones: they do not decide the status but they do change
// the sentences the status pill shows, so a change in one still has to
// re-resolve. Nothing else in ProfileBinding exists.
std::string bindingKey(const screen::ProfileBinding& b) {
    std::string k = b.queue;
    k += '\x1f';
    k += b.mediaType;
    k += '\x1f';
    k += b.quality;
    k += '\x1f';
    k += b.source;
    k += '\x1f';
    k += std::to_string(b.dpi);
    k += '\x1f';
    k += std::to_string(static_cast<int>(b.screen));
    k += '\x1f';
    k += std::to_string(b.dotSize);
    k += '\x1f';
    k += std::to_string(b.lpi);
    k += '\x1f';
    k += std::to_string(b.angleDeg);
    k += '\x1f';
    k += std::to_string(b.paperW);
    k += '\x1f';
    k += std::to_string(b.paperH);
    k += '\x1f';
    k += std::to_string(b.hardwareMargin);
    k += '\x1f';
    k += std::to_string(b.grayGamma);
    return k;
}

} // namespace

TileWindow::TileWindow() {
    setWindowTitle(QStringLiteral("Laser Raster Engine"));
    resize(1280, 840);
    setAcceptDrops(true);

    // Default layout: 2 x 2 sheets, A4 landscape.
    spec_.gridCols = 2;
    spec_.gridRows = 2;
    spec_.sheet.landscape = true;
    spec_.targetW = 400;
    spec_.targetH = 600;

    viewport_ = new PosterViewport;

    // Document tabs above the viewport: one job per open image.
    docTabs_ = new QTabBar;
    docTabs_->setDocumentMode(true);
    docTabs_->setDrawBase(false);
    docTabs_->setExpanding(false);
    docTabs_->setTabsClosable(true);
    docTabs_->setUsesScrollButtons(true);
    docTabs_->setElideMode(Qt::ElideMiddle);
    docTabs_->setVisible(false);
    connect(docTabs_, &QTabBar::currentChanged, this, [this](int i) {
        if (loadingJob_ || i < 0 || i == cur_ ||
            i >= static_cast<int>(jobs_.size()))
            return;
        if (undoTimer_->isActive()) { // commit the pending edit to THIS job
            undoTimer_->stop();       // before switching, or it is lost from
            commitUndoState();        // its undo history
        }
        stashJob();
        loadJob(i);
    });
    connect(docTabs_, &QTabBar::tabCloseRequested, this,
            [this](int i) { closeJob(i); });

    auto* center = new QWidget;
    auto* centerLay = new QVBoxLayout(center);
    centerLay->setContentsMargins(0, 0, 0, 0);
    centerLay->setSpacing(0);
    centerLay->addWidget(docTabs_);
    centerLay->addWidget(viewport_, 1);

    loadPrintSettings(); // OUTPUT panel reads these; do it before buildControls
    // The calibration binding depends on the print settings just loaded and
    // on the screen params set above, and the OUTPUT panel's CALIBRATION row
    // reads the result — so resolve it here, before the first buildControls().
    // autoBindProfile touches no widget for exactly this reason.
    calApply_ =
        QSettings().value(QStringLiteral("cal/apply"), true).toBool();
    autoBindProfile();
    optimizeAct_ = new QAction(QStringLiteral("Optimize layout"), this);
    optimizeAct_->setEnabled(false);
    optimizeAct_->setToolTip(QStringLiteral(
        "Find a better fit using up to the current sheet count, without shrinking or cropping the image."));
    connect(optimizeAct_, &QAction::triggered, this,
            [this] { optimizeLayout(false); });
    compareLayoutsAct_ = new QAction(QStringLiteral("Compare layouts…"), this);
    compareLayoutsAct_->setEnabled(false);
    connect(compareLayoutsAct_, &QAction::triggered, this,
            [this] { optimizeLayout(true); });

    controlScroll_ = new ControlScrollArea;
    controlScroll_->setWidget(buildControls());
    controlScroll_->setWidgetResizable(true);
    controlScroll_->setFrameShape(QFrame::NoFrame);
    // The content determines the minimum usable width; the preview takes
    // the remaining space. Long combo text can still elide within a field.
    controlScroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto* split = new QSplitter;
    split->addWidget(controlScroll_);
    split->addWidget(center);
    split->setStretchFactor(0, 0);      // panel holds its width
    split->setStretchFactor(1, 1);      // viewport takes the slack
    split->setCollapsible(0, false);    // never collapse the controls
    split->setSizes({300, 980});
    setCentralWidget(split);

    // Actions are shared between menus and toolbar so each shortcut has
    // one owner and enabled/check states remain consistent.
    auto* openAct = new QAction(QStringLiteral("Open images…"), this);
    openAct->setShortcut(QKeySequence::Open);
    connect(openAct, &QAction::triggered, this, &TileWindow::openImages);
    auto* liveAct = new QAction(QStringLiteral("Auto-update preview"), this);
    liveAct->setCheckable(true);
    liveAct->setChecked(true);
    liveAct->setShortcut(Qt::Key_Space);
    liveAct->setToolTip(QStringLiteral("Update the preview after each change (Space)."));
    connect(liveAct, &QAction::toggled, this, [this](bool on) {
        autoPreflight_ = on;
        if (on) renderDebounce_->start();
        else updatePreview();
    });
    auto* refreshAct = new QAction(QStringLiteral("Update preview"), this);
    refreshAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+R")));
    connect(refreshAct, &QAction::triggered, this, &TileWindow::renderPreflight);
    auto* exportAct = new QAction(QStringLiteral("Export PDF…"), this);
    exportAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+E")));
    connect(exportAct, &QAction::triggered, this, &TileWindow::exportPdf);
    auto* exportAllAct = new QAction(QStringLiteral("Export all PDFs…"), this);
    exportAllAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+E")));
    connect(exportAllAct, &QAction::triggered, this, &TileWindow::exportAllPdfs);
    auto* printAct = new QAction(QStringLiteral("Print…"), this);
    printAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+P")));
    connect(printAct, &QAction::triggered, this, &TileWindow::printPoster);
    auto* calibrateAct = new QAction(QStringLiteral("Calibrate printer…"), this);
    calibrateAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+K")));
    calibrateAct->setToolTip(QStringLiteral(
        "Create a printer calibration by matching printed patches on screen."));
    connect(calibrateAct, &QAction::triggered, this, &TileWindow::openCalibration);

    auto* tb = addToolBar(QStringLiteral("Main"));
    tb->setMovable(false);
    tb->addAction(openAct);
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
    auto* previewButton = new QToolButton;
    previewButton->setText(QStringLiteral("Preview"));
    previewButton->setPopupMode(QToolButton::InstantPopup);
    auto* previewMenu = new QMenu(previewButton);
    previewMenu->addAction(liveAct);
    previewMenu->addAction(refreshAct);
    previewButton->setMenu(previewMenu);
    tb->addWidget(previewButton);
    auto* spacer = new QWidget;
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    tb->addWidget(spacer);
    auto* exportButton = new QToolButton;
    exportButton->setDefaultAction(exportAct);
    exportButton->setPopupMode(QToolButton::MenuButtonPopup);
    auto* exportMenu = new QMenu(exportButton);
    exportMenu->addAction(exportAllAct);
    exportButton->setMenu(exportMenu);
    tb->addWidget(exportButton);
    tb->addAction(printAct);

    auto* fileMenu = menuBar()->addMenu(QStringLiteral("File"));
    auto* editMenu = menuBar()->addMenu(QStringLiteral("Edit"));
    auto* layoutMenu = menuBar()->addMenu(QStringLiteral("Layout"));
    auto* viewMenu = menuBar()->addMenu(QStringLiteral("View"));
    auto* calMenu = menuBar()->addMenu(QStringLiteral("Printer"));
    auto* settingsMenu = menuBar()->addMenu(QStringLiteral("Settings"));
    fileMenu->addAction(openAct);
    fileMenu->addSeparator();
    fileMenu->addAction(exportAct);
    fileMenu->addAction(exportAllAct);
    fileMenu->addSeparator();
    fileMenu->addAction(printAct);

    editMenu->addAction(QStringLiteral("Undo"), QKeySequence::Undo, this,
                        &TileWindow::undo);
    editMenu->addAction(QStringLiteral("Redo"), QKeySequence::Redo, this,
                        &TileWindow::redo);

    layoutMenu->addAction(optimizeAct_);
    layoutMenu->addAction(compareLayoutsAct_);
    layoutMenu->addSeparator();
    layoutMenu->addAction(QStringLiteral("Load layout preset…"), this,
                           &TileWindow::loadLayoutPreset);
    layoutMenu->addAction(QStringLiteral("Save layout preset…"), QKeySequence::Save,
                           this, &TileWindow::saveLayoutPreset);
    layoutMenu->addSeparator();
    layoutMenu->addAction(QStringLiteral("Apply settings to all images"), this,
                           &TileWindow::applySettingsToAll);

    calMenu->addAction(calibrateAct);
    calMenu->addAction(QStringLiteral("Load Printer Profile…"), this, [this] {
        const QString dir = QString::fromStdString(screen::userProfileDir());
        const QString path = QFileDialog::getOpenFileName(
            this, QStringLiteral("Load Printer Profile"), dir,
            QStringLiteral("Laser Raster Engine printer profiles (*.json)"));
        if (!path.isEmpty()) applyProfileFile(path);
    });
    calMenu->addAction(QStringLiteral("Revert to Previous Profile"), this,
                       [this] {
                           // The one-click undo for "I approved a bad round":
                           // every save keeps the last approved table, so the
                           // recovery needs no file dialog and no reprint.
                           if (calProfilePath_.isEmpty()) {
                               statusBar()->showMessage(
                                   QStringLiteral("No printer profile is "
                                                  "applied"),
                                   5000);
                               return;
                           }
                           try {
                               screen::PrinterProfile p = screen::loadProfile(
                                   calProfilePath_.toStdString());
                               if (p.lutPrevious.empty()) {
                                   statusBar()->showMessage(
                                       QStringLiteral("This profile has no "
                                                      "previous transfer to "
                                                      "revert to"),
                                       6000);
                                   return;
                               }
                               std::swap(p.transfer.lut, p.lutPrevious);
                               screen::saveProfile(
                                   p, calProfilePath_.toStdString());
                               applyProfileFile(calProfilePath_);
                           } catch (const std::exception& e) {
                               QMessageBox::warning(
                                   this, QStringLiteral("Printer profile"),
                                   QString::fromUtf8(e.what()));
                           }
                       });
    calMenu->addSeparator();
    // The global off switch (§8.8 recovery (g)). Same checkable-action +
    // QSettings shape as "Show Printable Area Border" below.
    auto* applyAct =
        calMenu->addAction(QStringLiteral("Apply calibration"));
    applyAct->setCheckable(true);
    applyAct->setChecked(calApply_);
    applyAct->setToolTip(QStringLiteral(
        "Apply the calibration for these print settings."));
    connect(applyAct, &QAction::toggled, this, [this](bool on) {
        calApply_ = on;
        QSettings().setValue(QStringLiteral("cal/apply"), on);
        refreshCalibrationRow();
        specChanged();  // the LUT is a render input: re-preflight
    });

    viewMenu->addAction(liveAct);
    viewMenu->addAction(refreshAct);
    viewMenu->addSeparator();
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

    auto* printableAct =
        viewMenu->addAction(QStringLiteral("Show Printable Area Border"));
    printableAct->setCheckable(true);
    printableAct->setChecked(
        QSettings().value(QStringLiteral("showPrintable"), true).toBool());
    printableAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+B")));
    printableAct->setToolTip(QStringLiteral(
        "Outline the maximum printable area (paper minus the printer's "
        "fixed hardware margin)."));
    viewport_->setPrintableBorderVisible(printableAct->isChecked());
    connect(printableAct, &QAction::toggled, this, [this](bool on) {
        QSettings().setValue(QStringLiteral("showPrintable"), on);
        viewport_->setPrintableBorderVisible(on);
    });
    // Guide/border color, default the design-kit amber.
    const QString savedColor =
        QSettings()
            .value(QStringLiteral("guideColor"), QStringLiteral("#f5811f"))
            .toString();
    viewport_->setGuideColor(QColor(savedColor));
    viewMenu->addAction(QStringLiteral("Guide Color…"), this, [this] {
        const QColor c = QColorDialog::getColor(
            viewport_->guideColor(), this,
            QStringLiteral("Printable Border & Guide Color"));
        if (c.isValid()) {
            QSettings().setValue(QStringLiteral("guideColor"), c.name());
            viewport_->setGuideColor(c);
        }
    });

    auto* openAfter =
        settingsMenu->addAction(QStringLiteral("Open PDF after export"));
    openAfter->setCheckable(true);
    openAfter->setChecked(
        QSettings().value(QStringLiteral("openExportedPdf"), true).toBool());
    connect(openAfter, &QAction::toggled, this, [](bool on) {
        QSettings().setValue(QStringLiteral("openExportedPdf"), on);
    });
    auto* reopen =
        settingsMenu->addAction(QStringLiteral("Reopen images at launch"));
    reopen->setCheckable(true);
    reopen->setChecked(
        QSettings().value(QStringLiteral("reopenSession"), true).toBool());
    connect(reopen, &QAction::toggled, this, [](bool on) {
        QSettings().setValue(QStringLiteral("reopenSession"), on);
    });

    // --- status bar ---
    statusInfo_ = new QLabel(QStringLiteral("No image loaded"));
    statusInfo_->setStyleSheet(
        QStringLiteral("font-family:'DIN Engschrift Std';font-size:13px;"));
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

    // Live preflight: after edits settle, re-render the exact screen. If
    // a render is already in flight, check back shortly; the completion
    // handler also re-arms this when its result landed stale.
    renderDebounce_ = new QTimer(this);
    renderDebounce_->setSingleShot(true);
    renderDebounce_->setInterval(250);
    connect(renderDebounce_, &QTimer::timeout, this, [this] {
        if (!autoPreflight_ || exporting_ || !layoutValid_ ||
            imagePath_.isEmpty())
            return;
        if (resultCurrent()) return;
        if (rendering_) {
            renderDebounce_->start();
            return;
        }
        renderPreflight();
    });

    // Undo coalescing: one entry per settled burst of edits.
    undoTimer_ = new QTimer(this);
    undoTimer_->setSingleShot(true);
    undoTimer_->setInterval(350);
    connect(undoTimer_, &QTimer::timeout, this,
            &TileWindow::commitUndoState);

    // Margin handles on the poster drive the same setter as the fields.
    connect(viewport_, &PosterViewport::marginDragged, this,
            &TileWindow::setMarginMm);
    connect(viewport_, &PosterViewport::marginDragFinished, this, [this] {
        if (undoTimer_->isActive()) { undoTimer_->stop(); commitUndoState(); }
    });
}

TileWindow::~TileWindow() {
    // Destroy the calibration wizard HERE, while this object is still whole.
    //
    // Left to Qt, the wizard dies later: ~TileWindow finishes, then the
    // ~QWidget base calls deleteChildren(), and only then does the wizard's
    // ~QWidget emit destroyed(). By that point every TileWindow member —
    // renderDebounce_, undoTimer_, the panel pointers — has already been
    // destroyed, yet the connections from openCalibration() are still live,
    // because QObject disconnects in ~QObject which has not run either. Any
    // wizard signal arriving in that window reaches a handler that touches
    // dead members: specChanged() alone starts two timers through raw
    // pointers. That is a real crash, seen as a SIGSEGV inside QTimer::start
    // reached from QObject::destroyed during deleteChildren().
    //
    // Deleting it first makes the whole class of bug unreachable rather than
    // guarding one instance of it: the wizard's signals all fire now, while
    // every member they touch is alive, and afterwards there is no wizard
    // left for deleteChildren() to find.
    delete calWindow_.data();
}

// ---------------------------------------------------------------- controls

QWidget* TileWindow::buildControls() {
    auto* host = new QWidget;
    auto* lay = new QVBoxLayout(host);
    lay->setContentsMargins(10, 4, 10, 10);

    // Display units: every physical control below renders in this unit
    // (the engine stays mm). Changing it rebuilds the panel — deferred,
    // because rebuilding synchronously would delete the emitting combo
    // inside its own signal.
    unit_ = std::clamp(
        QSettings().value(QStringLiteral("units"), 0).toInt(), 0,
        kUnitCount - 1);
    const Unit u = static_cast<Unit>(unit_);

    // Tool groups live in a reorderable, collapsible instrument stack (drag a
    // header to reshuffle, click it to collapse). addPanel returns the empty
    // body widget each group's form attaches to; the panel paints the header.
    auto* stack = new PanelStack(QStringLiteral("panels/lre"));
    auto addPanel = [stack](const QString& id, const QString& title) {
        auto* body = new QWidget;
        stack->addPanel(id, title, body);
        return body;
    };

    // --- SHEET ---
    auto* sheetBox = addPanel(QStringLiteral("sheet"), QStringLiteral("SHEET"));
    auto* sheetForm = new QFormLayout(sheetBox);
    auto* unitsBox = new QComboBox;
    unitsBox->addItems({QStringLiteral("Millimetres"),
                        QStringLiteral("Centimetres"),
                        QStringLiteral("Inches (decimal)"),
                        QStringLiteral("Feet (decimal)"),
                        QStringLiteral("Inches (fractional)")});
    unitsBox->setCurrentIndex(unit_);
    connect(unitsBox, &QComboBox::activated, this, [this](int i) {
        QSettings().setValue(QStringLiteral("units"), i);
        unit_ = i;
        viewport_->setUnit(i);
        QTimer::singleShot(0, this, [this] { rebuildControls(); });
    });
    sheetForm->addRow(QStringLiteral("Units"), unitsBox);

    paperBox_ = new QComboBox;
    paperBox_->addItems({QStringLiteral("A4"), QStringLiteral("Letter"),
                         QStringLiteral("Custom")});
    const bool isA4 =
        spec_.sheet.paperW == 210.0 && spec_.sheet.paperH == 297.0;
    const bool isLetter =
        spec_.sheet.paperW == 215.9 && spec_.sheet.paperH == 279.4;
    paperBox_->setCurrentIndex(isA4 ? 0 : isLetter ? 1 : 2);
    sheetForm->addRow(QStringLiteral("Paper"), paperBox_);
    paperW_ = dimensionSpin(u, 50, 1000, spec_.sheet.paperW,
                            [this](double mm) {
                                spec_.sheet.paperW = mm;
                                specChanged();
                            });
    paperW_->setEnabled(!isA4 && !isLetter);
    paperH_ = dimensionSpin(u, 50, 1000, spec_.sheet.paperH,
                            [this](double mm) {
                                spec_.sheet.paperH = mm;
                                specChanged();
                            });
    paperH_->setEnabled(!isA4 && !isLetter);
    sheetForm->addRow(QStringLiteral("Width"), paperW_);
    sheetForm->addRow(QStringLiteral("Height"), paperH_);
    connect(paperBox_, &QComboBox::activated, this, [this, u](int i) {
        const bool custom = i == 2;
        paperW_->setEnabled(custom);
        paperH_->setEnabled(custom);
        // Setting the spins fires their mm-callbacks, which update spec_.
        if (i == 0) {
            paperW_->setValue(mmToUnit(210, u));
            paperH_->setValue(mmToUnit(297, u));
        }
        if (i == 1) {
            paperW_->setValue(mmToUnit(215.9, u));
            paperH_->setValue(mmToUnit(279.4, u));
        }
    });

    auto* landscape = new QCheckBox(QStringLiteral("Landscape"));
    landscape->setChecked(spec_.sheet.landscape);
    connect(landscape, &QCheckBox::toggled, this, [this](bool on) {
        spec_.sheet.landscape = on;
        specChanged();
    });
    sheetForm->addRow(QStringLiteral(""), landscape);
    sheetForm->addRow(QStringLiteral("Printer margin"),
                      dimensionRow(u, 0, 10, spec_.sheet.hardwareMargin,
                                   4.32, [this](double mm) {
                                       spec_.sheet.hardwareMargin = mm;
                                       specChanged();
                                   }));

    // --- MARGINS (per edge, added inside the printer's border) ---
    // Editable by field, by slider, or by dragging the handles on the
    // poster. Link toggles keep pairs matched (both on = all four).
    auto* marginBox = addPanel(QStringLiteral("margins"), QStringLiteral("MARGINS"));
    auto* marginForm = new QFormLayout(marginBox);
    const auto marginRow = [this, u](int edge) {
        QDoubleSpinBox* sp = nullptr;
        const double v[4] = {spec_.marginLeft, spec_.marginRight,
                             spec_.marginTop, spec_.marginBottom};
        QWidget* row = dimensionRow(
            u, 0, 100, v[edge], 0, // max matches setMarginMm's 100mm clamp
            [this, edge](double mm) { setMarginMm(edge, mm); }, &sp);
        marginSpin_[edge] = sp;
        return row;
    };
    marginForm->addRow(QStringLiteral("Left"), marginRow(0));
    marginForm->addRow(QStringLiteral("Right"), marginRow(1));
    marginForm->addRow(QStringLiteral("Top"), marginRow(2));
    marginForm->addRow(QStringLiteral("Bottom"), marginRow(3));
    auto* linkLR = new QCheckBox(QStringLiteral("Link left / right"));
    auto* linkTB = new QCheckBox(QStringLiteral("Link top / bottom"));
    linkLR->setChecked(linkLR_);
    linkTB->setChecked(linkTB_);
    connect(linkLR, &QCheckBox::toggled, this, [this](bool on) {
        linkLR_ = on;
        if (on) setMarginMm(0, spec_.marginLeft); // equalize now
    });
    connect(linkTB, &QCheckBox::toggled, this, [this](bool on) {
        linkTB_ = on;
        if (on) setMarginMm(2, spec_.marginTop);
    });
    marginForm->addRow(QStringLiteral(""), linkLR);
    marginForm->addRow(QStringLiteral(""), linkTB);
    auto* linkHint = new QLabel(QStringLiteral(
        "Drag the orange handles to adjust margins. Enable both links to keep all margins equal."));
    linkHint->setWordWrap(true);
    linkHint->setStyleSheet(QStringLiteral("color:#8a8a8a;font-size:11px;"));
    marginForm->addRow(linkHint);

    // --- POSTER ---
    auto* posterBox = addPanel(QStringLiteral("poster"), QStringLiteral("POSTER"));
    auto* posterForm = new QFormLayout(posterBox);
    auto* modeBox = new QComboBox;
    modeBox->addItems({QStringLiteral("Sheet grid"),
                       QStringLiteral("Physical size"),
                       QStringLiteral("Source scale")});
    modeBox->setCurrentIndex(static_cast<int>(spec_.mode));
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
        f->addRow(QStringLiteral("Artwork width"),
                  dimensionSpin(u, 50, 5000, spec_.targetW,
                                [this](double mm) {
                                    spec_.targetW = mm;
                                    specChanged();
                                }));
        f->addRow(QStringLiteral("Artwork height"),
                  dimensionSpin(u, 50, 5000, spec_.targetH,
                                [this](double mm) {
                                    spec_.targetH = mm;
                                    specChanged();
                                }));
        modeStack_->addWidget(page);
    }
    { // scale page
        auto* page = new QWidget;
        auto* f = new QFormLayout(page);
        f->setContentsMargins(0, 0, 0, 0);
        f->addRow(QStringLiteral("Print px / source px"),
                  sliderRow(0.25, 8, 2, spec_.scale, 1.0, [this](double v) {
                      spec_.scale = v;
                      specChanged();
                  }));
        modeStack_->addWidget(page);
    }
    modeStack_->setCurrentIndex(static_cast<int>(spec_.mode));
    posterForm->addRow(modeStack_);
    auto* optimizeButton = new QToolButton;
    optimizeButton->setDefaultAction(optimizeAct_);
    optimizeButton->setPopupMode(QToolButton::MenuButtonPopup);
    auto* optimizeMenu = new QMenu(optimizeButton);
    optimizeMenu->addAction(compareLayoutsAct_);
    optimizeButton->setMenu(optimizeMenu);
    posterForm->addRow(optimizeButton);
    connect(modeBox, &QComboBox::activated, this, [this](int i) {
        spec_.mode = i == 0   ? tile::SizeMode::Grid
                     : i == 1 ? tile::SizeMode::Size
                              : tile::SizeMode::Scale;
        modeStack_->setCurrentIndex(i);
        specChanged();
    });

    posterForm->addRow(QStringLiteral("Overlap"),
                       dimensionRow(u, 0, 30, spec_.overlap, 10,
                                    [this](double mm) {
                                        spec_.overlap = mm;
                                        specChanged();
                                    }));
    auto* orderBox = new QComboBox;
    orderBox->addItems({QStringLiteral("Rows first"),
                        QStringLiteral("Columns first"),
                        QStringLiteral("Serpentine")});
    orderBox->setCurrentIndex(static_cast<int>(spec_.order));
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
    dpiBox->setCurrentIndex(spec_.dpi <= 300 ? 0 : spec_.dpi <= 600 ? 1 : 2);
    connect(dpiBox, &QComboBox::activated, this, [this](int i) {
        spec_.dpi = i == 0 ? 300 : i == 1 ? 600 : 1200;
        sp_.dpi = spec_.dpi;
        specChanged();
    });
    posterForm->addRow(QStringLiteral("Resolution"), dpiBox);

    auto* trim = new QCheckBox(QStringLiteral("Trim cut lines"));
    trim->setChecked(spec_.trimMarks);
    auto* reg = new QCheckBox(QStringLiteral("Registration crosses"));
    reg->setChecked(spec_.regMarks);
    auto* labels = new QCheckBox(QStringLiteral("Sheet labels"));
    labels->setChecked(spec_.labels);
    connect(trim, &QCheckBox::toggled, this,
            [this](bool on) { spec_.trimMarks = on; specChanged(); });
    connect(reg, &QCheckBox::toggled, this,
            [this](bool on) { spec_.regMarks = on; specChanged(); });
    connect(labels, &QCheckBox::toggled, this,
            [this](bool on) { spec_.labels = on; specChanged(); });
    posterForm->addRow(QStringLiteral("Marks"), trim);
    posterForm->addRow(QStringLiteral(""), reg);
    posterForm->addRow(QStringLiteral(""), labels);

    // --- COLOR (source -> gray working space) ---
    // Rendering intent + BPC are parked: measured no-ops for matrix-
    // profile sources (sRGB/P3/camera — i.e. everything), since LCMS
    // falls back to relative colorimetric and both black points are 0.
    // The engine still takes them (GraySpace) if LUT-profile sources
    // ever matter.
    auto* colorBox = addPanel(QStringLiteral("color"), QStringLiteral("COLOR → GRAY"));
    auto* colorForm = new QFormLayout(colorBox);
    auto* gammaBox = new QComboBox;
    gammaBox->addItems({QStringLiteral("Gray Gamma 1.0 (linear)"),
                        QStringLiteral("Gray Gamma 1.8"),
                        QStringLiteral("Gray Gamma 2.2"),
                        QStringLiteral("Gray Gamma 2.4")});
    gammaBox->setCurrentIndex(gs_.gamma <= 1.0   ? 0
                              : gs_.gamma <= 1.8 ? 1
                              : gs_.gamma <= 2.2 ? 2
                                                 : 3);
    connect(gammaBox, &QComboBox::activated, this, [this](int i) {
        const double gammas[] = {1.0, 1.8, 2.2, 2.4};
        gs_.gamma = gammas[i];
        sp_.grayGamma = static_cast<float>(gs_.gamma);
        specChanged();
    });
    colorForm->addRow(QStringLiteral("Working space"), gammaBox);
    gammaBox->setToolTip(QStringLiteral(
        "Sets the grayscale gamma. Untagged grayscale images are interpreted "
        "using this setting."));

    // --- TONE (16-bit adjustments before the 8-bit screen quantize) ---
    auto* toneBox = addPanel(QStringLiteral("tone"), QStringLiteral("TONE"));
    auto* toneLay = new QVBoxLayout(toneBox);
    levels_ = new LevelsWidget;
    levels_->setMonochrome();
    {
        LevelsWidget::Values v;
        v.inBlack = tone_.levels.inBlack;
        v.inWhite = tone_.levels.inWhite;
        v.gamma = tone_.levels.gamma;
        v.outBlack = tone_.levels.outBlack;
        v.outWhite = tone_.levels.outWhite;
        levels_->setValues(0, v);
    }
    connect(levels_, &LevelsWidget::valuesChanged, this, [this] {
        const LevelsWidget::Values v = levels_->values(0);
        tone_.levels.inBlack = static_cast<float>(v.inBlack);
        tone_.levels.inWhite = static_cast<float>(v.inWhite);
        tone_.levels.gamma = static_cast<float>(v.gamma);
        tone_.levels.outBlack = static_cast<float>(v.outBlack);
        tone_.levels.outWhite = static_cast<float>(v.outWhite);
        specChanged();
    });
    toneLay->addWidget(levels_);
    curve_ = new CurveWidget;
    curve_->setMonochrome();
    if (!tone_.curve.empty()) {
        std::vector<QPointF> pts;
        for (const CurvePoint& p : tone_.curve.points())
            pts.emplace_back(p.x, p.y);
        curve_->setPoints(0, pts);
    }
    connect(curve_, &CurveWidget::pointsChanged, this, [this] {
        const std::vector<QPointF> pts = curve_->points(0);
        if (CurveWidget::isIdentity(pts)) {
            tone_.curve = Curve();
        } else {
            std::vector<CurvePoint> cp;
            cp.reserve(pts.size());
            for (const QPointF& p : pts)
                cp.push_back({static_cast<float>(p.x()),
                              static_cast<float>(p.y())});
            tone_.curve = Curve(std::move(cp));
        }
        specChanged();
    });
    toneLay->addWidget(curve_);

    // --- SCREEN ---
    auto* screenBox = addPanel(QStringLiteral("screen"), QStringLiteral("SCREEN"));
    auto* screenForm = new QFormLayout(screenBox);
    screenForm_ = screenForm;
    auto* typeBox = new QComboBox;
    typeBox->addItems({QStringLiteral("Blue noise (stochastic)"),
                       QStringLiteral("White noise"),
                       QStringLiteral("Clustered dot (halftone)"),
                       QStringLiteral("Error diffusion"),
                       QStringLiteral("Threshold (pre-dithered art)"),
                       QStringLiteral("Continuous gray (printer dithers)")});
    const int screenIdx = screenIndexFor(sp_.type, grayMode_);
    typeBox->setCurrentIndex(screenIdx);
    screenForm->addRow(QStringLiteral("Screen"), typeBox);
    lpiRow_ = sliderRow(40, 200, 0, sp_.lpi, 106, [this](double v) {
        sp_.lpi = static_cast<float>(v);
        specChanged();
    });
    angleRow_ = sliderRow(0, 90, 0, sp_.angleDeg, 45, [this](double v) {
        sp_.angleDeg = static_cast<float>(v);
        specChanged();
    });
    thresholdRow_ =
        sliderRow(0.05, 0.95, 2, sp_.threshold, 0.5, [this](double v) {
            sp_.threshold = static_cast<float>(v);
            specChanged();
        });
    dotRow_ = sliderRow(1, 6, 0, sp_.dotSize, 1, [this](double v) {
        sp_.dotSize = static_cast<int>(v + 0.5);
        specChanged();
    });
    dotRow_->setToolTip(
        QStringLiteral("Larger dots may print more reliably. Check the result on your printer."));
    // Seed: locked to a repeatable pattern by default; unlock to re-roll
    // or type one in.
    auto* seedRow = new QWidget;
    auto* seedLay = new QHBoxLayout(seedRow);
    seedLay->setContentsMargins(0, 0, 0, 0);
    seedLay->setSpacing(4);
    auto* seedSpin = new QSpinBox;
    seedSpin->setRange(1, 2000000000);
    seedSpin->setValue(static_cast<int>(sp_.seed));
    seedSpin->setEnabled(false);
    auto* lockBtn = new QToolButton;
    lockBtn->setCheckable(true);
    lockBtn->setChecked(true);
    lockBtn->setText(QStringLiteral("🔒"));
    lockBtn->setToolTip(
        QStringLiteral("Lock the seed to keep the same dot pattern."));
    auto* diceBtn = new QToolButton;
    diceBtn->setText(QStringLiteral("🎲"));
    diceBtn->setToolTip(QStringLiteral("Randomize the dot pattern"));
    diceBtn->setEnabled(false);
    connect(lockBtn, &QToolButton::toggled, this,
            [lockBtn, seedSpin, diceBtn](bool locked) {
                lockBtn->setText(locked ? QStringLiteral("🔒")
                                        : QStringLiteral("🔓"));
                seedSpin->setEnabled(!locked);
                diceBtn->setEnabled(!locked);
            });
    connect(seedSpin, &QSpinBox::valueChanged, this, [this](int v) {
        sp_.seed = static_cast<uint32_t>(v);
        specChanged();
    });
    connect(diceBtn, &QToolButton::clicked, this, [seedSpin] {
        seedSpin->setValue(
            QRandomGenerator::global()->bounded(1, 2000000000));
    });
    seedLay->addWidget(lockBtn);
    seedLay->addWidget(seedSpin, 1);
    seedLay->addWidget(diceBtn);

    screenForm->addRow(QStringLiteral("Frequency (lpi)"), lpiRow_);
    screenForm->addRow(QStringLiteral("Angle"), angleRow_);
    screenForm->addRow(QStringLiteral("Dot size (px)"), dotRow_);
    screenForm->addRow(QStringLiteral("Seed"), seedRow);
    screenForm->addRow(QStringLiteral("Threshold"), thresholdRow_);
    screenForm->addRow(QStringLiteral("Highlight cutoff"),
                       sliderRow(0, 0.2, 2, sp_.highlightCutoff, 0,
                                 [this](double v) {
                                     sp_.highlightCutoff =
                                         static_cast<float>(v);
                                     specChanged();
                                 }));
    auto* screenHint = new QLabel;
    screenHint->setWordWrap(true);
    screenHint->setStyleSheet(
        QStringLiteral("color: #8a8a8a; font-size: 11px;"));
    screenForm->addRow(screenHint);
    // Each screen shows exactly its own parameters, plus a line saying
    // what character the screen has.
    const auto syncScreenRows = [this, screenHint, seedRow](int i) {
        const bool mask = i <= 1;
        screenForm_->setRowVisible(lpiRow_, i == 2);
        screenForm_->setRowVisible(angleRow_, i == 2);
        screenForm_->setRowVisible(dotRow_, mask || i == 3);
        screenForm_->setRowVisible(seedRow, mask);
        screenForm_->setRowVisible(thresholdRow_, i == 4);
        static const char* kHints[] = {
            "Evenly distributed dots.",
            "Randomly distributed dots.",
            "Halftone dots controlled by frequency and angle.",
            "Distributes dots to reproduce image tones.",
            "Converts to black and white at the selected threshold.",
            "Sends grayscale output for the printer to screen.",
        };
        screenHint->setText(QString::fromUtf8(kHints[i]));
    };
    syncScreenRows(screenIdx);
    connect(typeBox, &QComboBox::activated, this,
            [this, syncScreenRows](int i) {
                grayMode_ = i == kGrayIdx;
                if (!grayMode_) sp_.type = kScreenTypes[i];
                syncScreenRows(i);
                specChanged();
            });
    // --- OUTPUT (direct print submission; settings persist app-wide) ---
    stack->addPanel(QStringLiteral("output"), QStringLiteral("OUTPUT"),
                    buildOutputGroup());

    stack->applySavedState(); // restore saved order + collapsed flags
    lay->addWidget(stack);
    lay->addStretch(1);

    // A combo's minimum size hint is based on its full text (the printer
    // queue name is ~250px), so even a short minimumContentsLength leaves it
    // forcing the whole column — and thus the panel — wider than the
    // splitter allows, clipping every field. Give the combos an Ignored
    // horizontal policy so the layout owns their width: they fill the column
    // and elide, shrinking to a small floor rather than pushing it wider.
    // Spin boxes keep their natural width (they never overflowed and want
    // room for their value + " mm" suffix); fields still grow to fill.
    for (QComboBox* cb : host->findChildren<QComboBox*>()) {
        cb->setSizeAdjustPolicy(
            QComboBox::AdjustToMinimumContentsLengthWithIcon);
        cb->setMinimumContentsLength(4);
        cb->setSizePolicy(QSizePolicy::Ignored,
                          cb->sizePolicy().verticalPolicy());
        cb->setMinimumWidth(52);
    }
    for (QFormLayout* fl : host->findChildren<QFormLayout*>()) {
        fl->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        fl->setRowWrapPolicy(QFormLayout::WrapLongRows);
        // The panel and host already provide the inset. Avoid a third ring
        // of padding; let longer rows put the field below its label when
        // the divider is pulled inward.
        fl->setContentsMargins(0, 0, 0, 0);
    }

    // The levels histogram and tone curve ship with a 260px minimum width
    // (fine for Grain Studio's wider panel). Here that minimum would hold
    // the whole control column wider than its own width whenever the column
    // is narrow, clipping every field above them. Let them fall to a compact
    // floor and grow to fill upward, so the column can shrink to its own
    // minimum without any content overflowing.
    if (levels_) levels_->setMinimumWidth(140);
    if (curve_) curve_->setMinimumWidth(140);
    return host;
}

void TileWindow::rebuildControls() {
    if (QWidget* old = controlScroll_->takeWidget()) old->deleteLater();
    controlScroll_->setWidget(buildControls());
    updateLayoutStatus();
}

// ------------------------------------------------------ output / print panel

// The OUTPUT module: printer, quality, media, source, copies, sheets, and a
// Print button — all live in the control column, no print-time popup. Every
// value is mirrored into a window member and written to QSettings on change,
// so it survives image switches, tab switches, unit rebuilds, and app
// restarts. A RIP's whole reason to exist is that you dial the output in
// once and it stays put.
QWidget* TileWindow::buildOutputGroup() {
    auto* box = new QWidget; // header is drawn by the enclosing panel
    auto* form = new QFormLayout(box);

    // The printer/quality/media/source/copies/sheets block is a widget of
    // its own (print_settings_form.h) because the calibration wizard prints
    // through the SAME settings — reusing the component instead of growing a
    // second print dialog that could drift out of step. It is bound to the
    // same members and the same QSettings keys in both places.
    outputForm_ = makePrintSettingsForm(PrintSettingsForm::Mode::Poster, box);
    form->addRow(outputForm_);

    auto* printBtn = new QPushButton(QStringLiteral("Print"));
    connect(printBtn, &QPushButton::clicked, this, &TileWindow::printPoster);
    form->addRow(printBtn);

    // CALIBRATION. The measured transfer belongs beside the print settings it
    // is keyed on, because that binding is the whole reason it can be wrong:
    // the pill says in one glance whether the correction in force was measured
    // on the queue/media/screen now selected. The row is a status display plus
    // the two things a user needs without opening the wizard — the global off
    // switch and a way in.
    calPill_ = new QLabel;
    calPill_->setWordWrap(true);
    form->addRow(QStringLiteral("Calibration"), calPill_.data());

    auto* calRow = new QWidget;
    auto* calLay = new QHBoxLayout(calRow);
    calLay->setContentsMargins(0, 0, 0, 0);
    calToggleBtn_ = new QPushButton;
    calToggleBtn_->setCheckable(true);
    calToggleBtn_->setChecked(calApply_);
    calToggleBtn_->setToolTip(QStringLiteral(
        "Apply the calibration for these print settings."));
    connect(calToggleBtn_, &QPushButton::toggled, this, [this](bool on) {
        if (on == calApply_) return;
        calApply_ = on;
        QSettings().setValue(QStringLiteral("cal/apply"), on);
        refreshCalibrationRow();
        specChanged();
    });
    calLay->addWidget(calToggleBtn_);
    auto* calOpenBtn = new QPushButton(QStringLiteral("Calibrate…"));
    connect(calOpenBtn, &QPushButton::clicked, this,
            &TileWindow::openCalibration);
    calLay->addWidget(calOpenBtn);
    calLay->addStretch(1);
    form->addRow(calRow);
    refreshCalibrationRow();

    return box;
}

// The CALIBRATION row's two widgets, refreshed from the binding. Guarded by
// QPointer for the same reason as outputForm_: rebuildControls()
// deleteLater()s the whole control tree on every unit change, preset load,
// undo and tab switch, and autoBindProfile() also runs from the constructor
// before any of it exists.
void TileWindow::refreshCalibrationRow() {
    if (calToggleBtn_) {
        QSignalBlocker block(calToggleBtn_);
        calToggleBtn_->setChecked(calApply_);
        calToggleBtn_->setText(calApply_ ? QStringLiteral("On")
                                        : QStringLiteral("Off"));
    }
    if (!calPill_) return;
    if (calLut_.empty()) {
        calPill_->setToolTip(QString());
        setStatusLight(calPill_, StatusLight::Amber,
                       QStringLiteral("No matching calibration"));
        return;
    }
    const QString name = QFileInfo(calProfilePath_).completeBaseName();
    if (!calApply_) {
        setStatusLight(calPill_, StatusLight::Red,
                       QStringLiteral("%1 — off").arg(name));
        return;
    }
    switch (calBind_.status) {
        case screen::BindStatus::Exact:
            setStatusLight(calPill_, StatusLight::Green, name);
            break;
        case screen::BindStatus::Tolerated:
            setStatusLight(
                calPill_, StatusLight::Amber,
                QStringLiteral("%1 — applied, with differences").arg(name));
            break;
        default:
            // Not applied: screenParamsFor() gates on exactly this status, so
            // the pill and the render can never disagree.
            setStatusLight(calPill_, StatusLight::Red,
                           QStringLiteral("%1 — not applied").arg(name));
            break;
    }
    calPill_->setToolTip(QString::fromStdString(calBind_.summary));
}

// One place defines how a form is wired to this window's print state, so the
// OUTPUT panel and every wizard page are guaranteed to be views onto the
// same store rather than three copies drifting apart.
PrintSettingsForm* TileWindow::makePrintSettingsForm(
    PrintSettingsForm::Mode mode, QWidget* parent) {
    const PrintSettingsForm::Model model{
        &printQueue_, &printQuality_, &printMedia_, &printSource_,
        &printCopies_, &printSheets_, &printCaps_};
    auto* form = new PrintSettingsForm(
        model, mode, cachedPrinters(), [this] { reloadPrintCaps(); },
        [this] { savePrintSettings(); }, parent);
    // Queue / media / quality / source are four of the profile binding's hard
    // fields, so any edit here can gain or lose a correction. Re-render only
    // when the effective LUT actually moved — an edit that changes neither
    // must not cost a preflight.
    connect(form, &PrintSettingsForm::changed, this, [this] {
        const std::vector<float> before = calLut_;
        const float beforeCut = calCutoff_;
        autoBindProfile();
        if (calLut_ != before || calCutoff_ != beforeCut) specChanged();
    });
    return form;
}

const std::vector<PrinterInfo>& TileWindow::cachedPrinters() {
    if (!printerCacheValid_) {
        printerCache_ = listPrinters(); // one lpstat fork per session
        printerCacheValid_ = true;
    }
    return printerCache_;
}

void TileWindow::loadPrintSettings() {
    QSettings s;
    printQueue_ = s.value(QStringLiteral("print/queue")).toString();
    printQuality_ = s.value(QStringLiteral("print/quality")).toString();
    printMedia_ = s.value(QStringLiteral("print/media")).toString();
    printSource_ = s.value(QStringLiteral("print/source")).toString();
    printCopies_ = s.value(QStringLiteral("print/copies"), 1).toInt();
    // Sheets range is inherently per-image, so it is session-only.
    if (printQueue_.isEmpty()) { // first run: adopt the system default queue
        const std::vector<PrinterInfo>& printers = cachedPrinters();
        for (const PrinterInfo& p : printers)
            if (p.isDefault) {
                printQueue_ = QString::fromStdString(p.name);
                break;
            }
        if (printQueue_.isEmpty() && !printers.empty())
            printQueue_ = QString::fromStdString(printers.front().name);
    }
}

void TileWindow::savePrintSettings() {
    QSettings s;
    s.setValue(QStringLiteral("print/queue"), printQueue_);
    s.setValue(QStringLiteral("print/quality"), printQuality_);
    s.setValue(QStringLiteral("print/media"), printMedia_);
    s.setValue(QStringLiteral("print/source"), printSource_);
    s.setValue(QStringLiteral("print/copies"), printCopies_);
}

void TileWindow::reloadPrintCaps() {
    printCaps_ = printQueue_.isEmpty()
                     ? PrinterCaps{}
                     : queryPrinterCaps(printQueue_.toStdString());
    // Clamp saved choices to what this queue offers; a value the new queue
    // lacks falls back to that queue's default so we never submit garbage.
    auto clamp = [this](QString& val, const char* key) {
        const PrintOption* o = printCaps_.find(key);
        if (!o) return; // key absent on this queue: keep, combo disables
        for (const std::string& c : o->choices)
            if (QString::fromStdString(c) == val) return;
        val = QString::fromStdString(o->dflt);
    };
    clamp(printQuality_, "cupsPrintQuality");
    clamp(printMedia_, "MediaType");
    clamp(printSource_, "InputSlot");
}

void TileWindow::refreshOutputChoices() {
    // Delegated to the form, which owns the combos. The QPointer can be null
    // for two legitimate reasons: reloadPrintCaps() runs from the
    // constructor before the first buildControls(), and rebuildControls()
    // deleteLater()s the whole control tree on every unit change, preset
    // load, undo and tab switch. Any other live form (the wizard's) keeps
    // itself in step through PrintSettingsForm's own peer notification.
    if (outputForm_) outputForm_->refreshChoices();
}

// ------------------------------------------------------- printer calibration

// The ONE place the measured transfer enters a render. Everything downstream
// consumes the rendered result, so this function plus the two call sites in
// renderPreflight() and the batch snapshot are the complete injection surface
// — which is what keeps the LUT out of undo, out of Job, and out of a layout
// preset (see the member comments in tile_window.h).
screen::ScreenParams TileWindow::screenParamsFor(
    const screen::ScreenParams& base) const {
    screen::ScreenParams sp = base;
    // A correction measured on another printer, paper or screen is worse than
    // none: dot gain is a perimeter effect, so it does not transfer. Only the
    // two statuses that say "this profile describes these settings" apply.
    if (calApply_ && !calLut_.empty() &&
        (calBind_.status == screen::BindStatus::Exact ||
         calBind_.status == screen::BindStatus::Tolerated)) {
        sp.lut = calLut_;
        sp.highlightCutoff = calCutoff_;
    }
    return sp;
}

screen::ScreenParams TileWindow::liveScreenParams() const {
    return screenParamsFor(sp_);
}

// Re-resolve the stored profile against the live printer/paper/screen. Runs
// from the constructor, from every PrintSettingsForm::changed() and whenever a
// key screen field moves — the same "settings changed -> re-resolve -> clamp"
// shape as reloadPrintCaps(). Deliberately touches NO widget except through
// refreshCalibrationRow()'s own QPointer guards, because the first call
// happens before the control tree exists.
void TileWindow::autoBindProfile() {
    const screen::ProfileBinding live = screen::ProfileBinding::fromLive(
        sp_, spec_.sheet, printQueue_.toStdString(),
        printMedia_.toStdString(), printQuality_.toStdString(),
        printSource_.toStdString());
    const std::string key = bindingKey(live);
    if (key == calKey_) return;  // nothing bindProfile looks at has moved
    calKey_ = key;
    // findProfileFor returns APPROVED hits only, and never a Mismatched or
    // Unusable one, so a half-finished calibration session cannot start
    // correcting artwork behind the user's back (§12 invariant 8).
    std::optional<screen::ProfileHit> hit;
    try {
        hit = screen::findProfileFor(live);
    } catch (const std::exception&) {
        hit.reset();  // an unreadable store is uncalibrated, never fatal
    }
    if (hit) {
        calLut_ = hit->profile.transfer.lut;
        calCutoff_ =
            static_cast<float>(hit->profile.transfer.recommendedCutoff);
        calBind_ = hit->bind;
        calProfilePath_ = QString::fromStdString(hit->path);
    } else {
        calLut_.clear();
        calCutoff_ = 0.0f;
        calBind_ = screen::BindResult{};
        calProfilePath_.clear();
    }
    refreshCalibrationRow();
}

// Load a profile the user named explicitly. Explicit beats discovery: the
// file is applied even when its binding only tolerates the live settings, and
// the status pill says which — but a profile for a different screen type is
// still refused, because a monotone LUT on a fixed-threshold screen only
// relocates one cut point.
bool TileWindow::applyProfileFile(const QString& path) {
    try {
        const screen::PrinterProfile p =
            screen::loadProfile(path.toStdString());
        const screen::ProfileBinding live = screen::ProfileBinding::fromLive(
            sp_, spec_.sheet, printQueue_.toStdString(),
            printMedia_.toStdString(), printQuality_.toStdString(),
            printSource_.toStdString());
        const screen::BindResult b = screen::bindProfile(p.binding, live);
        if (b.status == screen::BindStatus::Unusable)
            throw std::runtime_error(b.summary);
        if (p.transfer.lut.empty())
            throw std::runtime_error(
                "this profile has no measurement rounds, so it carries no "
                "correction");
        calLut_ = p.transfer.lut;
        calCutoff_ = static_cast<float>(p.transfer.recommendedCutoff);
        calBind_ = b;
        calProfilePath_ = path;
        refreshCalibrationRow();
        specChanged();  // the LUT is a render input
        QString msg = QStringLiteral("Applied printer profile %1")
                          .arg(QFileInfo(path).fileName());
        if (b.status != screen::BindStatus::Exact)
            msg += QStringLiteral(" — %1").arg(
                QString::fromStdString(b.summary));
        statusBar()->showMessage(msg, 8000);
        return true;
    } catch (const std::exception& e) {
        QMessageBox::warning(this, QStringLiteral("Printer profile"),
                             QString::fromUtf8(e.what()));
        return false;
    }
}

void TileWindow::openCalibration() {
    // A closed wizard is WA_DeleteOnClose, so calWindow_ stays non-null until
    // the deferred delete runs. Re-showing that one would hand back a finished
    // session, so a hidden wizard is destroyed here and now instead. (Deleting
    // an object with a DeferredDelete event pending is safe: ~QObject removes
    // its own posted events.)
    if (calWindow_ && calWindow_->isHidden()) delete calWindow_.data();
    if (calWindow_) {  // already open: raise it, never a second session
        calWindow_->show();
        calWindow_->raise();
        calWindow_->activateWindow();
        return;
    }
    auto* win = new CalibrationWindow(this);
    calWindow_ = win;

    // Park the live preflight for the duration. A visual match is the one
    // task in this app where a background render is actively harmful: it
    // takes every core for seconds at a time while the user is nulling a
    // patch by eye, and its completion handler repaints the poster viewport.
    // Restored on destruction, not on close, so an Esc and a Cmd-W agree.
    const bool wasAuto = autoPreflight_;
    autoPreflight_ = false;
    // QPointer, not renderDebounce_ directly: ~QWidget deletes children BEFORE
    // ~QObject disconnects, so quitting the app with the wizard open fires this
    // handler while TileWindow's own children are already gone. Writing the
    // bool is safe (the storage outlives every destructor); touching a deleted
    // timer is not.
    const QPointer<QTimer> timer = renderDebounce_;
    connect(win, &QObject::destroyed, this, [this, wasAuto, timer] {
        autoPreflight_ = wasAuto;
        if (autoPreflight_ && timer) timer->start();
    });

    connect(win, &CalibrationWindow::transferApplied, this,
            [this](const std::vector<float>& lut, float cutoff,
                   const QString& profilePath) {
                // Re-resolve from disk first, so the pill reports exactly what
                // it would report after a restart. An APPROVED profile is
                // found there and this is a no-op; one the user chose not to
                // auto-apply is deliberately NOT found, and is installed for
                // this session only — accepting in the wizard is an explicit
                // act, so it applies now even though nothing will apply it
                // again tomorrow.
                calKey_.clear();  // force the re-read: the key has not moved
                autoBindProfile();
                if (calLut_.empty()) {
                    calLut_ = lut;
                    calCutoff_ = cutoff;
                    calProfilePath_ = profilePath;
                    calBind_ = screen::BindResult{
                        screen::BindStatus::Exact,
                        {},
                        "Applied for this session only."};
                    refreshCalibrationRow();
                }
                specChanged();
            });
    connect(win, &CalibrationWindow::transferCleared, this, [this] {
        calLut_.clear();
        calCutoff_ = 0.0f;
        calBind_ = screen::BindResult{};
        calProfilePath_.clear();
        refreshCalibrationRow();
        specChanged();
    });

    win->show();
    win->raise();
}

// CI / self-test hook (app_main --calibrate-target): construct the wizard and
// write its round-1 target sheet. Exercises the wizard's own render path — the
// one thing tile_tests cannot reach, because it links no Qt.
bool TileWindow::writeCalibrationTargetTo(const QString& path) {
    openCalibration();
    if (!calWindow_) return false;
    // printTargetSheet is a private slot; moc registers it, so invoking it by
    // name needs no extra API on the wizard. It writes the sheet to the
    // wizard's temp path and only submits when a queue is actually selected.
    if (!QMetaObject::invokeMethod(calWindow_.data(), "printTargetSheet"))
        return false;
    const QString tmp =
        QDir::tempPath() + QStringLiteral("/lre_cal.pdf");  // §8.4
    if (!QFileInfo::exists(tmp) || QFileInfo(tmp).size() == 0) return false;
    QFile::remove(path);
    const bool ok = QFile::copy(tmp, path);
    // Close it here rather than leaving it to teardown, so the hook exercises
    // the ordinary open -> use -> close path the user takes.
    if (calWindow_) calWindow_->close();
    return ok;
}

// ------------------------------------------------------------ job plumbing

TileWindow::Job* TileWindow::currentJob() {
    return (cur_ >= 0 && cur_ < static_cast<int>(jobs_.size()))
               ? jobs_[static_cast<size_t>(cur_)].get()
               : nullptr;
}

TileWindow::Job* TileWindow::jobById(uint64_t id) {
    for (auto& j : jobs_)
        if (j->id == id) return j.get();
    return nullptr;
}

void TileWindow::stashJob() {
    Job* j = currentJob();
    if (!j) return;
    j->path = imagePath_;
    j->srcW = srcW_;
    j->srcH = srcH_;
    j->thumb = thumb_;
    j->cache = srcCache_;
    j->cacheInfo = srcCacheInfo_;
    j->spec = spec_;
    j->sp = sp_;
    j->gs = gs_;
    j->tone = tone_;
    j->grayMode = grayMode_;
    j->layoutValid = layoutValid_;
    j->lo = lo_;
    j->bits = bits_;
    j->gray8 = gray8_;
    j->resultGray = resultGray_;
    j->paramRev = paramRev_;
    j->resultRev = resultRev_;
}

void TileWindow::loadJob(int index) {
    if (index < 0 || index >= static_cast<int>(jobs_.size())) return;
    loadingJob_ = true;
    cur_ = index;
    const Job& j = *jobs_[static_cast<size_t>(index)];
    curJobId_ = j.id;
    imagePath_ = j.path;
    srcW_ = j.srcW;
    srcH_ = j.srcH;
    thumb_ = j.thumb;
    srcCache_ = j.cache;
    srcCacheInfo_ = j.cacheInfo;
    spec_ = j.spec;
    sp_ = j.sp;
    gs_ = j.gs;
    tone_ = j.tone;
    grayMode_ = j.grayMode;
    layoutValid_ = j.layoutValid;
    lo_ = j.lo;
    bits_ = j.bits;
    gray8_ = j.gray8;
    resultGray_ = j.resultGray;
    paramRev_ = j.paramRev;
    resultRev_ = j.resultRev;

    rebuildControls();
    computeHistogram();
    resolveLayout();
    if (layoutValid_) {
        viewport_->setImageSize(lo_.planeW, lo_.planeH);
        viewport_->fitAndCenter();
        zoomBox_->setCurrentIndex(0);
    }
    {
        const QSignalBlocker b(docTabs_);
        docTabs_->setCurrentIndex(index);
    }
    loadingJob_ = false;
    saveSession(); // remember the active tab
    if (Job* j = currentJob()) { // undo baseline = the loaded state
        j->committed = captureSnapshot();
        j->committedInit = true;
    }
    schedulePreview();
    if (autoPreflight_) renderDebounce_->start();
}

void TileWindow::closeJob(int index) {
    if (index < 0 || index >= static_cast<int>(jobs_.size())) return;
    if (exporting_) return; // batch is walking the job list
    if (index == cur_) stashJob();
    {
        const QSignalBlocker b(docTabs_);
        docTabs_->removeTab(index);
    }
    jobs_.erase(jobs_.begin() + index);
    if (jobs_.empty()) {
        cur_ = -1;
        curJobId_ = 0;
        resetToEmpty();
        saveSession();
        return;
    }
    if (index < cur_) {
        --cur_;
        const QSignalBlocker b(docTabs_);
        docTabs_->setCurrentIndex(cur_);
    } else if (index == cur_) {
        cur_ = -1;
        loadJob(std::min(index, static_cast<int>(jobs_.size()) - 1));
    }
    docTabs_->setVisible(!jobs_.empty());
    saveSession();
}

void TileWindow::saveSession() {
    QStringList paths;
    for (const auto& j : jobs_) paths << j->path;
    // The current job's path lives in the members between stashes.
    if (cur_ >= 0 && cur_ < paths.size()) paths[cur_] = imagePath_;
    QSettings s;
    s.setValue(QStringLiteral("session/openImages"), paths);
    s.setValue(QStringLiteral("session/currentIndex"), cur_);
}

void TileWindow::restoreSession() {
    if (!QSettings()
             .value(QStringLiteral("reopenSession"), true)
             .toBool())
        return;
    const QStringList paths =
        QSettings()
            .value(QStringLiteral("session/openImages"))
            .toStringList();
    for (const QString& p : paths)
        if (QFileInfo::exists(p)) openImagePath(p);
    const int idx =
        QSettings().value(QStringLiteral("session/currentIndex"), -1).toInt();
    if (idx >= 0 && idx < static_cast<int>(jobs_.size()) && idx != cur_) {
        stashJob();
        loadJob(idx);
    }
}

void TileWindow::resetToEmpty() {
    imagePath_.clear();
    srcW_ = srcH_ = 0;
    thumb_ = QImage();
    srcCache_.reset();
    bits_.reset();
    gray8_.reset();
    layoutValid_ = false;
    optimizeAct_->setEnabled(false);
    compareLayoutsAct_->setEnabled(false);
    paramRev_ = 1;
    resultRev_ = 0;
    docTabs_->setVisible(false);
    viewport_->clearLayout();
    viewport_->setImageSize(0, 0);
    rebuildControls();
    computeHistogram();
    statusInfo_->setText(QStringLiteral("No image loaded"));
    setLight(Light::Red, QStringLiteral("no image"));
}

// ---------------------------------------------------------------- actions

void TileWindow::optimizeLayout(bool compare) {
    if (!layoutValid_ || exporting_) return;
    const auto options = tile::optimizeLayouts(spec_, srcW_, srcH_);
    if (options.empty()) return;
    int selected = 0;
    const int oldPages = static_cast<int>(lo_.sheets.size());
    if (compare) {
        QDialog dialog(this);
        dialog.setWindowTitle(QStringLiteral("Compare layouts"));
        dialog.resize(940, 520);
        auto* root = new QVBoxLayout(&dialog);
        auto* note = new QLabel(QStringLiteral(
            "Up to %1 sheets. The image won’t shrink. Margins and overlap stay the same.").arg(oldPages));
        note->setWordWrap(true);
        root->addWidget(note);
        auto* content = new QHBoxLayout;
        auto* table = new QTableWidget(static_cast<int>(options.size()), 5);
        table->setHorizontalHeaderLabels({QStringLiteral("Layout"), QStringLiteral("Sheets"),
            QStringLiteral("Paper"), QStringLiteral("Image size"), QStringLiteral("Paper use")});
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setSelectionMode(QAbstractItemView::SingleSelection);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->verticalHeader()->hide();
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        table->setMinimumWidth(520);
        table->setToolTip(QStringLiteral("Paper use is image area divided by the total area of all sheets."));
        for (int i = 0; i < static_cast<int>(options.size()); ++i) {
            const auto& option = options[static_cast<size_t>(i)];
            QString label = QStringLiteral("%1 × %2").arg(option.layout.cols).arg(option.layout.rows);
            if (option.current) label += QStringLiteral(" · Current");
            if (i == 0) label += QStringLiteral(" · Best use");
            const QStringList cells{label, QString::number(option.layout.sheets.size()),
                option.spec.sheet.landscape ? QStringLiteral("Landscape") : QStringLiteral("Portrait"),
                option.imageScale < 1.005 ? QStringLiteral("Same size")
                    : QStringLiteral("+%1%").arg((option.imageScale - 1) * 100, 0, 'f', 0),
                QStringLiteral("%1%").arg(option.paperUse * 100, 0, 'f', 1)};
            for (int c = 0; c < cells.size(); ++c)
                table->setItem(i, c, new QTableWidgetItem(cells[c]));
        }
        content->addWidget(table, 3);
        auto* previewColumn = new QVBoxLayout;
        auto* preview = new LayoutPreview(thumb_);
        auto* dimensions = new QLabel;
        dimensions->setWordWrap(true);
        previewColumn->addWidget(preview, 1);
        previewColumn->addWidget(dimensions);
        content->addLayout(previewColumn, 2);
        root->addLayout(content, 1);
        const auto showOption = [&](int row) {
            if (row < 0) return;
            const auto& option = options[static_cast<size_t>(row)];
            preview->setLayout(option.layout);
            const Unit unit = static_cast<Unit>(unit_);
            const auto length = [unit](double mm) {
                if (unit == Unit::InchFraction) {
                    FractionSpinBox formatter;
                    return formatter.textFromValue(mmToUnit(mm, unit));
                }
                return QString::number(mmToUnit(mm, unit), 'f', unitDecimals(unit));
            };
            dimensions->setText(QStringLiteral("Image: %1 × %2%3\nGrid: %4 across × %5 down")
                .arg(length(option.layout.artWmm), length(option.layout.artHmm), unitSuffix(unit))
                .arg(option.layout.cols).arg(option.layout.rows));
        };
        connect(table, &QTableWidget::currentCellChanged, &dialog,
                [showOption](int row, int, int, int) { showOption(row); });
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("Apply layout"));
        connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        root->addWidget(buttons);
        table->selectRow(0);
        showOption(0);
        if (dialog.exec() != QDialog::Accepted) return;
        selected = table->currentRow();
        if (selected < 0) return;
    }
    const auto& chosen = options[static_cast<size_t>(selected)];
    if (chosen.current) {
        statusBar()->showMessage(selected == 0
            ? QStringLiteral("Current layout already makes the best paper use without shrinking the image.")
            : QStringLiteral("Current layout kept."), 7000);
        return;
    }
    // Keep this discrete action separate from any pending slider edit.
    undoTimer_->stop();
    commitUndoState();
    spec_ = chosen.spec;
    rebuildControls();
    specChanged();
    undoTimer_->stop();
    commitUndoState();
    viewport_->fitAndCenter();
    zoomBox_->setCurrentIndex(0);
    statusBar()->showMessage(QStringLiteral("%1 → %2 sheets · %3% paper use · Undo to restore")
        .arg(oldPages).arg(chosen.layout.sheets.size()).arg(chosen.paperUse * 100, 0, 'f', 1), 8000);
}

void TileWindow::openImages() {
    const QStringList paths = QFileDialog::getOpenFileNames(
        this, QStringLiteral("Open Images"), QString(),
        QStringLiteral("Images (*.tif *.tiff *.png *.jpg *.jpeg *.heic "
                       "*.heif *.pdf *.dng *.nef *.cr2 *.cr3 *.arw *.raf "
                       "*.orf *.rw2)"));
    for (const QString& p : paths) openImagePath(p);
}

bool TileWindow::openImagePath(const QString& path) {
    if (exporting_) return false;
    stashJob();
    QApplication::setOverrideCursor(Qt::WaitCursor);
    // New job: inherits the current settings (spec_/sp_/gs_/tone_ stay as
    // they are); only per-image state is replaced below.
    QImage thumb;
    std::shared_ptr<std::vector<uint16_t>> cache;
    ImageInfo cacheInfo;
    int64_t srcW = 0, srcH = 0;
    try {
        const QString extIn = QFileInfo(path).suffix().toLower();
        std::unique_ptr<ImageReader> reader;
        if (isQtImportFormat(extIn)) {
            cache = decodeViaQt(path, cacheInfo);
            reader = std::make_unique<MemReader>(cache, cacheInfo);
        } else {
            reader = openReader(path.toStdString());
        }
        const ImageInfo& info = reader->info();
        srcW = info.width;
        srcH = info.height;
        const int64_t longSide = std::max(info.width, info.height);
        const int step =
            static_cast<int>(std::max<int64_t>(1, longSide / 1600));
        const int tw = static_cast<int>(info.width / step);
        const int th = static_cast<int>(info.height / step);
        thumb = QImage(tw, th, QImage::Format_Grayscale8);
        // Cache slow-to-decode sources (camera RAW) while we stream for
        // the thumbnail, so preflight renders skip the decode entirely.
        const QString ext = QFileInfo(path).suffix().toLower();
        const size_t samples = static_cast<size_t>(info.width) *
                               info.height * info.channels;
        const bool cacheSource =
            !cache && isRawExtension(ext.toStdString()) &&
            samples * sizeof(uint16_t) <= (3UL << 30) / 2; // ~1.5 GB cap
        if (cacheSource)
            cache = std::make_shared<std::vector<uint16_t>>(samples);
        cacheInfo = info;
        // Thumb pixels go through the same source -> working-gray
        // conversion as the render (the cache stays pre-conversion, so
        // intent/gamma changes re-render correctly from it).
        const screen::GrayConverter conv(info.icc, info.channels, gs_);
        std::vector<float> row(static_cast<size_t>(info.width) *
                               info.channels);
        std::vector<float> rowGray(static_cast<size_t>(info.width));
        const size_t rowN = static_cast<size_t>(info.width) * info.channels;
        for (int64_t y = 0, ty = 0; y < info.height; ++y) {
            reader->readRows(1, row.data());
            if (cacheSource) { // Qt imports arrive with the cache filled
                uint16_t* c = cache->data() + static_cast<size_t>(y) * rowN;
                for (size_t i = 0; i < rowN; ++i)
                    c[i] = static_cast<uint16_t>(
                        std::clamp(row[i], 0.0f, 1.0f) * 65535.0f + 0.5f);
            }
            if (y % step != 0 || ty >= th) continue;
            conv.toGray(row.data(), rowGray.data(), info.width);
            uchar* dst = thumb.scanLine(static_cast<int>(ty++));
            for (int x = 0; x < tw; ++x) {
                const float g = std::clamp(
                    rowGray[static_cast<size_t>(x) * step], 0.0f, 1.0f);
                dst[x] = static_cast<uchar>(g * 255.0f + 0.5f);
            }
        }
        QApplication::restoreOverrideCursor();
    } catch (const std::exception& e) {
        QApplication::restoreOverrideCursor();
        QMessageBox::warning(this, QStringLiteral("Open failed"),
                             QString::fromUtf8(e.what()));
        return false;
    }

    // Adopt as current-job state.
    imagePath_ = path;
    srcW_ = srcW;
    srcH_ = srcH;
    thumb_ = thumb;
    srcCache_ = cache;
    srcCacheInfo_ = cacheInfo;
    bits_.reset();
    gray8_.reset();
    paramRev_ = 1;
    resultRev_ = 0;

    auto job = std::make_unique<Job>();
    job->id = nextJobId_++;
    curJobId_ = job->id;
    jobs_.push_back(std::move(job));
    cur_ = static_cast<int>(jobs_.size()) - 1;
    stashJob();

    {
        const QSignalBlocker b(docTabs_);
        const int idx = docTabs_->addTab(QFileInfo(path).fileName());
        docTabs_->setTabToolTip(idx, path);
        // Replace Fusion's jarring bright close-X with a muted × that lights
        // orange on hover. Resolve the index by button identity at click
        // time, so it survives the reshuffle when other tabs are closed.
        auto* close = new QToolButton(docTabs_);
        close->setText(QStringLiteral("✕"));
        close->setAutoRaise(true);
        close->setFocusPolicy(Qt::NoFocus);
        close->setFixedSize(15, 15);
        close->setStyleSheet(QStringLiteral(
            "QToolButton{border:none;border-radius:7px;color:#7a7a7f;"
            "font-size:11px;padding:0;}"
            "QToolButton:hover{color:#f5811f;background:#3a3a3a;}"));
        connect(close, &QToolButton::clicked, this, [this, close] {
            for (int i = 0; i < docTabs_->count(); ++i)
                if (docTabs_->tabButton(i, QTabBar::RightSide) == close) {
                    closeJob(i);
                    return;
                }
        });
        docTabs_->setTabButton(idx, QTabBar::RightSide, close);
        docTabs_->setCurrentIndex(idx);
    }
    docTabs_->setVisible(true);
    saveSession();

    computeHistogram();
    resolveLayout();
    if (layoutValid_) {
        viewport_->setImageSize(lo_.planeW, lo_.planeH);
        viewport_->fitAndCenter();
        zoomBox_->setCurrentIndex(0);
    }
    if (Job* j = currentJob()) { // fresh job: undo baseline = opened state
        j->committed = captureSnapshot();
        j->committedInit = true;
    }
    schedulePreview();
    if (autoPreflight_) renderDebounce_->start();
    return true;
}

void TileWindow::applySettingsToAll() {
    if (jobs_.size() < 2) return;
    stashJob();
    int applied = 0;
    for (auto& j : jobs_) {
        if (j->id == curJobId_) continue;
        j->spec = spec_;
        j->sp = sp_;
        j->gs = gs_;
        j->tone = tone_;
        j->grayMode = grayMode_;
        ++j->paramRev; // previous result no longer matches
        try {
            j->lo = tile::solveLayout(j->spec, j->srcW, j->srcH);
            j->layoutValid = true;
        } catch (const std::exception&) {
            j->layoutValid = false;
        }
        ++applied;
    }
    statusBar()->showMessage(
        QStringLiteral("Applied current settings to %1 other image(s)")
            .arg(applied),
        5000);
}

void TileWindow::saveLayoutPreset() {
    const QString defDir =
        QSettings().value(QStringLiteral("lastPresetDir")).toString();
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("Save Layout Preset"),
        defDir + QStringLiteral("/layout.json"),
        QStringLiteral("Laser Raster Engine layouts (*.json)"));
    if (path.isEmpty()) return;
    QSettings().setValue(QStringLiteral("lastPresetDir"),
                         QFileInfo(path).absolutePath());
    try {
        const json j = settingsToJson(spec_, sp_, gs_, tone_, grayMode_);
        std::ofstream f(path.toStdString());
        f << j.dump(2) << "\n";
        if (!f) throw std::runtime_error("write failed");
        statusBar()->showMessage(
            QStringLiteral("Saved layout preset %1").arg(path), 5000);
    } catch (const std::exception& e) {
        QMessageBox::warning(this, QStringLiteral("Save failed"),
                             QString::fromUtf8(e.what()));
    }
}

void TileWindow::loadLayoutPreset() {
    const QString defDir =
        QSettings().value(QStringLiteral("lastPresetDir")).toString();
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("Load Layout Preset"), defDir,
        QStringLiteral("Laser Raster Engine layouts (*.json)"));
    if (!path.isEmpty()) loadLayoutPresetFile(path);
}

bool TileWindow::loadLayoutPresetFile(const QString& path) {
    try {
        std::ifstream f(path.toStdString());
        if (!f) throw std::runtime_error("cannot open " + path.toStdString());
        // Every dropped .json arrives here (app_main.cpp deliver()), and a
        // printer profile is a .json too. Peek for its magic key and route it
        // rather than throwing "not a Laser Raster Engine layout preset" at a
        // file that is perfectly valid — just a different kind of thing.
        const std::string text((std::istreambuf_iterator<char>(f)),
                               std::istreambuf_iterator<char>());
        if (screen::looksLikePrinterProfile(text)) return applyProfileFile(path);
        const json j = json::parse(text);
        settingsFromJson(j, spec_, sp_, gs_, tone_, grayMode_);
        QSettings().setValue(QStringLiteral("lastPresetDir"),
                             QFileInfo(path).absolutePath());
    } catch (const std::exception& e) {
        QMessageBox::warning(this, QStringLiteral("Preset error"),
                             QString::fromUtf8(e.what()));
        return false;
    }
    rebuildControls();
    specChanged();
    statusBar()->showMessage(
        QStringLiteral("Loaded layout preset %1 — Layout menu applies it to "
                       "all images")
            .arg(QFileInfo(path).fileName()),
        6000);
    return true;
}

// ------------------------------------------------------------------ model

void TileWindow::specChanged() {
    if (loadingJob_) return;
    // A screen/paper edit can invalidate the bound profile, and the render
    // queued below must already see the new answer — so re-resolve BEFORE
    // bumping the revision. Cheap: it early-outs unless the binding key moved.
    autoBindProfile();
    ++paramRev_;
    resolveLayout();
    schedulePreview();
    if (autoPreflight_) renderDebounce_->start();
    if (!applyingSnapshot_) undoTimer_->start(); // coalesce into one undo
}

// ------------------------------------------------------------ undo / redo

TileWindow::Snapshot TileWindow::captureSnapshot() const {
    return Snapshot{spec_, sp_, gs_, tone_, grayMode_};
}

void TileWindow::applySnapshot(const Snapshot& s) {
    applyingSnapshot_ = true;
    spec_ = s.spec;
    sp_ = s.sp;
    gs_ = s.gs;
    tone_ = s.tone;
    grayMode_ = s.grayMode;
    autoBindProfile();
    rebuildControls();         // reflect restored values in every widget
    ++paramRev_;
    resolveLayout();
    schedulePreview();
    if (autoPreflight_) renderDebounce_->start();
    applyingSnapshot_ = false;
}

void TileWindow::commitUndoState() {
    Job* j = currentJob();
    if (!j) return;
    const Snapshot cur = captureSnapshot();
    if (!j->committedInit) {
        j->committed = cur;
        j->committedInit = true;
        return;
    }
    // Equal to the last settled state? (compare via the preset JSON.)
    if (settingsToJson(cur.spec, cur.sp, cur.gs, cur.tone, cur.grayMode) ==
        settingsToJson(j->committed.spec, j->committed.sp, j->committed.gs,
                       j->committed.tone, j->committed.grayMode))
        return;
    j->undo.push_back(j->committed);
    j->redo.clear();
    j->committed = cur;
}

void TileWindow::undo() {
    Job* j = currentJob();
    if (!j) return;
    if (undoTimer_->isActive()) { // flush the in-progress edit first
        undoTimer_->stop();
        commitUndoState();
    }
    if (j->undo.empty()) {
        statusBar()->showMessage(QStringLiteral("Nothing to undo"), 2000);
        return;
    }
    j->redo.push_back(captureSnapshot());
    const Snapshot s = j->undo.back();
    j->undo.pop_back();
    applySnapshot(s);
    j->committed = s;
    j->committedInit = true;
    statusBar()->showMessage(QStringLiteral("Undo"), 1500);
}

void TileWindow::redo() {
    Job* j = currentJob();
    if (!j) return;
    if (undoTimer_->isActive()) { // commit the in-progress edit first; this
        undoTimer_->stop();       // also clears the redo stack (a fresh edit
        commitUndoState();        // invalidates redo), matching undo()
    }
    if (j->redo.empty()) {
        statusBar()->showMessage(QStringLiteral("Nothing to redo"), 2000);
        return;
    }
    j->undo.push_back(captureSnapshot());
    const Snapshot s = j->redo.back();
    j->redo.pop_back();
    applySnapshot(s);
    j->committed = s;
    j->committedInit = true;
    statusBar()->showMessage(QStringLiteral("Redo"), 1500);
}

// ------------------------------------------------------------------ margins

void TileWindow::setMarginMm(int edge, double mm) {
    if (marginSyncing_) return; // re-entry from field sync; spec already set
    mm = std::clamp(mm, 0.0, 100.0);
    double& L = spec_.marginLeft;
    double& R = spec_.marginRight;
    double& T = spec_.marginTop;
    double& B = spec_.marginBottom;
    const bool horiz = (edge == 0 || edge == 1);
    const bool vert = (edge == 2 || edge == 3);
    if (edge == 0) L = mm;
    else if (edge == 1) R = mm;
    else if (edge == 2) T = mm;
    else if (edge == 3) B = mm;
    if (linkLR_ && horiz) L = R = mm;
    if (linkTB_ && vert) T = B = mm;
    if (linkLR_ && linkTB_) L = R = T = B = mm; // fully linked
    syncMarginFields();
    specChanged();
}

void TileWindow::syncMarginFields() {
    const double v[4] = {spec_.marginLeft, spec_.marginRight, spec_.marginTop,
                         spec_.marginBottom};
    const Unit u = static_cast<Unit>(unit_);
    // Let the spinbox valueChanged fire so each paired slider tracks it; the
    // marginSyncing_ guard makes the resulting setMarginMm call a no-op, so
    // we get the slider update without recursion.
    marginSyncing_ = true;
    for (int i = 0; i < 4; ++i)
        if (marginSpin_[i]) marginSpin_[i]->setValue(mmToUnit(v[i], u));
    marginSyncing_ = false;
}

void TileWindow::updateLayoutStatus() {
    if (!layoutValid_ || !statusInfo_) return;
    const Unit u = static_cast<Unit>(unit_);
    const auto length = [u](double mm) {
        const double value = mmToUnit(mm, u);
        if (u == Unit::InchFraction) {
            FractionSpinBox formatter;
            return formatter.textFromValue(value);
        }
        return QString::number(value, 'f', u == Unit::Mm ? 0 : unitDecimals(u));
    };
    const auto size = [&](double w, double h) {
        return QStringLiteral("%1 × %2%3")
            .arg(length(w), length(h), unitSuffix(u));
    };
    const int pages = static_cast<int>(lo_.sheets.size());
    statusInfo_->setText(QStringLiteral("%1 %2 · %3 · %4 dpi")
        .arg(pages)
        .arg(pages == 1 ? QStringLiteral("sheet") : QStringLiteral("sheets"))
        .arg(size(lo_.assembledWmm, lo_.assembledHmm)).arg(lo_.dpi));
    statusInfo_->setToolTip(QStringLiteral(
        "Grid: %1 × %2 sheets\nArtwork: %3\nOverlap: %4%5\n"
        "Poster: %6 × %7 px\nPrintable sheet: %8 × %9 px")
        .arg(lo_.cols).arg(lo_.rows).arg(size(lo_.artWmm, lo_.artHmm))
        .arg(length(lo_.overlapMm), unitSuffix(u))
        .arg(lo_.planeW).arg(lo_.planeH).arg(lo_.sheetPxW).arg(lo_.sheetPxH));
}

void TileWindow::resolveLayout() {
    optimizeAct_->setEnabled(false);
    compareLayoutsAct_->setEnabled(false);
    if (srcW_ <= 0) {
        layoutValid_ = false;
        return;
    }
    try {
        const int64_t oldW = layoutValid_ ? lo_.planeW : -1;
        const int64_t oldH = layoutValid_ ? lo_.planeH : -1;
        lo_ = tile::solveLayout(spec_, srcW_, srcH_);
        layoutValid_ = true;
        optimizeAct_->setEnabled(true);
        compareLayoutsAct_->setEnabled(true);
        updateLayoutStatus();
        viewport_->setLayout(lo_);
        viewport_->setMargins(tile::mmToPx(spec_.marginLeft, spec_.dpi),
                              tile::mmToPx(spec_.marginRight, spec_.dpi),
                              tile::mmToPx(spec_.marginTop, spec_.dpi),
                              tile::mmToPx(spec_.marginBottom, spec_.dpi));
        viewport_->setUnit(unit_);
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
                 grayMode_ ? QStringLiteral("Grayscale preview")
                          : QStringLiteral("Screened preview"));
    } else {
        viewport_->setPreview(draftView(), v);
        if (rendering_) {
            setLight(Light::Amber, QStringLiteral("Updating preview…"));
        } else if (!exporting_) {
            setLight(Light::Amber,
                     autoPreflight_
                         ? QStringLiteral("Draft preview — updating…")
                         : QStringLiteral(
                               "Draft preview"));
        }
    }
}

QImage TileWindow::draftView() const {
    const Viewport::View v = viewport_->currentView();
    QImage img(v.outW, v.outH, QImage::Format_Grayscale8);
    img.fill(255);
    if (!thumb_.isNull() && lo_.artRect.w > 0) {
        // Tone-map the draft through the same levels/curve as the render
        // so adjustments preview instantly.
        QImage shown = thumb_;
        if (!tone_.isIdentity()) {
            shown = thumb_.copy();
            uint8_t lut[256];
            for (int i = 0; i < 256; ++i) {
                float t = static_cast<float>(i) / 255.0f;
                t = tone_.levels.apply(t);
                if (!tone_.curve.empty()) t = tone_.curve.eval(t);
                lut[i] = static_cast<uint8_t>(
                    std::clamp(t, 0.0f, 1.0f) * 255.0f + 0.5f);
            }
            for (int y = 0; y < shown.height(); ++y) {
                uchar* row = shown.scanLine(y);
                for (int x = 0; x < shown.width(); ++x) row[x] = lut[row[x]];
            }
        }
        QPainter p(&img);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        const double s = 1.0 / v.step;
        QRectF target((lo_.artRect.x - v.x0) * s, (lo_.artRect.y - v.y0) * s,
                      lo_.artRect.w * s, lo_.artRect.h * s);
        p.drawImage(target, shown);
    }
    return img;
}

// The screened plane, box-averaged down to the view.
//
// The two branches carry DIFFERENT quantities and must not be averaged the
// same way. gray8_ holds encoded working gray (PlaneWriter's output), so its
// mean is already a display value. A bitplane holds ink, and the mean of ink
// is a LINEAR reflectance 1 - c — writing that straight into an 8-bit channel
// the compositor reads as encoded made 50% coverage preview as gray 128 where
// the working space says 255*0.5^(1/2.2) = 186. The exact preflight was
// therefore a full gamma DARKER than both the print and draftView(), which
// shows correctly encoded source bytes. Encoding the mean fixes it, and the
// encode is the exact inverse of the screener's own decode
// (coverageForGray), which is what makes the preview predict the print.
//
// Table, not a per-pixel pow: this runs once per output pixel of a full-window
// zoomed-out view, and 1025 entries resolve the mean to better than a quarter
// of an 8-bit code everywhere.
QImage TileWindow::exactView() const {
    const Viewport::View v = viewport_->currentView();
    QImage img(v.outW, v.outH, QImage::Format_Grayscale8);
    img.fill(255);
    const int64_t step = v.step;
    constexpr int kEnc = 1025;
    std::vector<uint8_t> encode(kEnc);
    {
        const double invG =
            1.0 / std::max(0.01, static_cast<double>(gs_.gamma));
        for (int i = 0; i < kEnc; ++i)
            encode[static_cast<size_t>(i)] = static_cast<uint8_t>(
                255.0 * std::pow(static_cast<double>(i) / (kEnc - 1), invG) +
                0.5);
    }
    parallelFor(v.outH, 0, [&](int64_t oyb, int64_t oye) {
        for (int64_t oy = oyb; oy < oye; ++oy) {
            uchar* dst = img.scanLine(static_cast<int>(oy));
            const int64_t y0 = v.y0 + oy * step;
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
                if (!n) {
                    dst[ox] = 255;
                } else if (resultGray_) {
                    // Already-encoded bytes: the mean IS the display value.
                    dst[ox] = static_cast<uchar>(sum / n * 255.0 + 0.5);
                } else {
                    // Linear reflectance -> encoded gray.
                    const double refl = std::clamp(sum / static_cast<double>(n),
                                                   0.0, 1.0);
                    dst[ox] = encode[static_cast<size_t>(
                        refl * (kEnc - 1) + 0.5)];
                }
            }
        }
    });
    return img;
}

void TileWindow::computeHistogram() {
    std::array<std::vector<float>, 4> hist;
    hist[0].assign(128, 0.0f);
    if (!thumb_.isNull()) {
        for (int y = 0; y < thumb_.height(); ++y) {
            const uchar* row = thumb_.constScanLine(y);
            for (int x = 0; x < thumb_.width(); ++x)
                hist[0][static_cast<size_t>(row[x] / 2)] += 1.0f;
        }
        float mx = 0.0f;
        for (float v : hist[0]) mx = std::max(mx, v);
        if (mx > 0.0f)
            for (float& v : hist[0]) v = std::sqrt(v / mx);
    }
    if (levels_) levels_->setHistograms(hist);
    if (curve_) curve_->setHistograms(hist);
}

void TileWindow::setLight(Light l, const QString& text) {
    const StatusLight sl = l == Light::Green   ? StatusLight::Green
                           : l == Light::Amber ? StatusLight::Amber
                                               : StatusLight::Red;
    viewport_->setStatus(statusColor(sl), text);
}

// ----------------------------------------------------------------- render

void TileWindow::renderPreflight() {
    if (imagePath_.isEmpty() || !layoutValid_ || rendering_ || exporting_)
        return;
    rendering_ = true;
    setLight(Light::Amber, QStringLiteral("Updating preview…"));
    progress_->setVisible(true);
    progress_->setRange(0, 1000);
    progress_->setValue(0);

    // Snapshot everything the worker needs; results are routed back by
    // job id (the user may switch or close tabs while it runs).
    const uint64_t jobId = curJobId_;
    const std::string path = imagePath_.toStdString();
    const tile::PosterLayout lo = lo_;
    // Injection point 1 of 2 for the measured transfer (§8.9). Taken HERE, in
    // the render snapshot, not in sp_ — so the LUT is never part of the
    // editable state that undo, tab switches and layout presets round-trip.
    const screen::ScreenParams sp = screenParamsFor(sp_);
    const screen::GraySpace gs = gs_;
    const screen::ToneParams tone = tone_;
    const bool gray = grayMode_;
    const uint64_t rev = paramRev_;
    const std::shared_ptr<std::vector<uint16_t>> cache = srcCache_;
    const ImageInfo cacheInfo = srcCacheInfo_;

    std::thread([this, jobId, path, lo, sp, gs, tone, gray, rev, cache,
                 cacheInfo] {
        try {
            const PlaneResult res = renderPlane(
                path, cache, cacheInfo, lo, sp, gs, tone, gray, [this](int v) {
                    QMetaObject::invokeMethod(
                        this, [this, v] { progress_->setValue(v); },
                        Qt::QueuedConnection);
                });
            QMetaObject::invokeMethod(
                this,
                [this, jobId, res, gray, rev] {
                    rendering_ = false;
                    progress_->setVisible(false);
                    if (jobId == curJobId_) {
                        bits_ = res.bits;
                        gray8_ = res.gray8;
                        resultGray_ = gray;
                        resultRev_ = rev;
                        updatePreview();
                        if (pendingExport_ && resultCurrent()) {
                            pendingExport_ = false;
                            exportPdf();
                        } else if (pendingPrint_ && resultCurrent()) {
                            pendingPrint_ = false;
                            printPoster();
                        } else if (!resultCurrent()) {
                            // Settings moved while rendering; go again.
                            if (autoPreflight_) renderDebounce_->start();
                        }
                        emit preflightFinished(resultCurrent());
                    } else if (Job* j = jobById(jobId)) {
                        j->bits = res.bits;
                        j->gray8 = res.gray8;
                        j->resultGray = gray;
                        j->resultRev = rev;
                        emit preflightFinished(j->resultRev == j->paramRev);
                    } else {
                        emit preflightFinished(false); // job was closed
                    }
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
                        this, QStringLiteral("Preview failed"), msg);
                    emit preflightFinished(false);
                },
                Qt::QueuedConnection);
        }
    }).detach();
}

// ----------------------------------------------------------------- export

void TileWindow::exportPdf() {
    if (imagePath_.isEmpty() || !layoutValid_ || exporting_) return;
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
        writePosterPdf(lo_, spec_, gs_.gamma, resultGray_ ? nullptr : bits_.get(),
                       resultGray_ ? gray8_.get() : nullptr, path);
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

void TileWindow::exportAllPdfs() {
    if (jobs_.empty() || rendering_ || exporting_) return;
    const QString dir = QFileDialog::getExistingDirectory(
        this, QStringLiteral("Export All PDFs To…"),
        QSettings().value(QStringLiteral("lastExportDir")).toString());
    if (dir.isEmpty()) return;
    QSettings().setValue(QStringLiteral("lastExportDir"), dir);
    exportAllPdfsTo(dir);
}

void TileWindow::exportAllPdfsTo(const QString& dir) {
    if (jobs_.empty() || rendering_ || exporting_) return;
    stashJob();

    // Snapshot every job with a solvable layout.
    struct BatchItem {
        uint64_t id;
        std::string path;
        QString out;
        std::shared_ptr<std::vector<uint16_t>> cache;
        ImageInfo cacheInfo;
        tile::PosterLayout lo;
        tile::PosterSpec spec;
        screen::ScreenParams sp;
        screen::GraySpace gs;
        screen::ToneParams tone;
        bool gray;
        uint64_t rev;
    };
    auto items = std::make_shared<std::vector<BatchItem>>();
    for (auto& j : jobs_) {
        try {
            BatchItem it;
            it.lo = tile::solveLayout(j->spec, j->srcW, j->srcH);
            it.id = j->id;
            it.path = j->path.toStdString();
            it.out = dir + QStringLiteral("/") +
                     QFileInfo(j->path).completeBaseName() +
                     QStringLiteral("_poster.pdf");
            it.cache = j->cache;
            it.cacheInfo = j->cacheInfo;
            it.spec = j->spec;
            it.sp = screenParamsFor(j->sp);  // injection point 2 of 2 (§8.9)
            it.gs = j->gs;
            it.tone = j->tone;
            it.gray = j->grayMode;
            it.rev = j->paramRev;
            items->push_back(std::move(it));
        } catch (const std::exception&) {
            // unsolvable layout: skip this job
        }
    }
    if (items->empty()) {
        statusBar()->showMessage(
            QStringLiteral("Nothing to export — no valid layouts"), 5000);
        emit batchExportFinished(0, 0);
        return;
    }

    exporting_ = true;
    progress_->setVisible(true);
    progress_->setRange(0, static_cast<int>(items->size()) * 1000);
    progress_->setValue(0);
    setLight(Light::Amber, QStringLiteral("batch export…"));

    std::thread([this, items, dir] {
        int done = 0, failed = 0;
        for (size_t i = 0; i < items->size(); ++i) {
            const BatchItem& it = (*items)[i];
            const int base = static_cast<int>(i) * 1000;
            try {
                const PlaneResult res = renderPlane(
                    it.path, it.cache, it.cacheInfo, it.lo, it.sp, it.gs,
                    it.tone, it.gray, [this, base](int v) {
                        QMetaObject::invokeMethod(
                            this,
                            [this, base, v] { progress_->setValue(base + v); },
                            Qt::QueuedConnection);
                    });
                writePosterPdf(it.lo, it.spec, it.gs.gamma,
                               it.gray ? nullptr : res.bits.get(),
                               it.gray ? res.gray8.get() : nullptr, it.out);
                ++done;
                // Park the result on the job so its tab turns green too.
                QMetaObject::invokeMethod(
                    this,
                    [this, it, res] {
                        if (it.id == curJobId_) {
                            bits_ = res.bits;
                            gray8_ = res.gray8;
                            resultGray_ = it.gray;
                            resultRev_ = it.rev;
                            updatePreview();
                        } else if (Job* j = jobById(it.id)) {
                            j->bits = res.bits;
                            j->gray8 = res.gray8;
                            j->resultGray = it.gray;
                            j->resultRev = it.rev;
                        }
                    },
                    Qt::QueuedConnection);
            } catch (const std::exception&) {
                ++failed;
            }
        }
        QMetaObject::invokeMethod(
            this,
            [this, done, failed, dir] {
                exporting_ = false;
                progress_->setVisible(false);
                updatePreview();
                statusBar()->showMessage(
                    failed == 0
                        ? QStringLiteral("Batch export: %1 PDF(s) written")
                              .arg(done)
                        : QStringLiteral(
                              "Batch export: %1 written, %2 failed")
                              .arg(done)
                              .arg(failed),
                    8000);
                if (done > 0 &&
                    QSettings()
                        .value(QStringLiteral("openExportedPdf"), true)
                        .toBool())
                    QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
                emit batchExportFinished(done, failed);
            },
            Qt::QueuedConnection);
    }).detach();
}

// ------------------------------------------------------------------ print

void TileWindow::printPoster() {
    if (imagePath_.isEmpty() || !layoutValid_ || exporting_) return;
    // A pre-screened bitmap must reach the engine at the resolution it was
    // rendered for. Silently sending a 600 dpi plane through the 1200 dpi
    // quality mode changes its dots, so make the printer follow the layout.
    if (outputForm_ && outputForm_->selectedDpi() > 0 &&
        outputForm_->selectedDpi() != lo_.dpi) {
        if (!outputForm_->selectDpi(lo_.dpi)) {
            QMessageBox::warning(
                this, QStringLiteral("Resolution mismatch"),
                QStringLiteral("This layout is %1 dpi, but the selected "
                               "printer mode has no matching resolution. "
                               "Printing was stopped to avoid rescaling.")
                    .arg(lo_.dpi));
            return;
        }
    }
    if (!resultCurrent()) { // render first, then re-enter
        pendingPrint_ = true;
        renderPreflight();
        return;
    }
    if (printQueue_.isEmpty()) {
        QMessageBox::warning(
            this, QStringLiteral("No printer"),
            QStringLiteral("No CUPS print queue selected. Choose one in the "
                           "OUTPUT panel."));
        return;
    }
    // Settings come straight from the persistent OUTPUT panel — no popup.
    if (printCaps_.options.empty()) reloadPrintCaps();

    // Export the pre-screened poster to a temp PDF, then submit it.
    const QString tmp = QDir::tempPath() + QStringLiteral("/lre_print.pdf");
    if (!exportPdfTo(tmp)) return;

    QString msg;
    const bool ok = submitPdf(tmp, printCopies_, printSheets_.trimmed(),
                              lo_.paperWmm > lo_.paperHmm,
                              spec_.sheet.paperW, spec_.sheet.paperH,
                              lo_.dpi, msg);
    if (ok)
        statusBar()->showMessage(
            QStringLiteral("Sent to %1 — %2").arg(printQueue_, msg), 8000);
    else
        QMessageBox::warning(this, QStringLiteral("Print failed"), msg);
}

// The one submission path in the app: the poster print and the calibration
// wizard's target sheet both land here, so the options a calibration sheet
// is printed with are provably the options the artwork will be printed with.
// That equality IS the calibration — a sheet measured under different
// options would linearize the wrong machine state.
bool TileWindow::submitPdf(const QString& pdfPath, int copies,
                           const QString& pageRanges, bool landscape,
                           double paperWmm, double paperHmm, int dpi,
                           QString& outMsg) {
    if (printQueue_.isEmpty()) {
        outMsg = QStringLiteral(
            "No CUPS print queue selected. Choose one in the OUTPUT panel.");
        return false;
    }
    // Settings come straight from the persistent OUTPUT panel — no popup.
    if (printCaps_.options.empty()) reloadPrintCaps();

    std::vector<std::pair<std::string, std::string>> opts;
    opts.emplace_back("print-scaling", "none"); // 1:1, never resample
    opts.emplace_back("fit-to-page", "false");
    // IPP printers default orientation-requested to portrait even when a PDF's
    // MediaBox is wider than it is tall.  State it explicitly so AirPrint does
    // not rotate an already-laid-out poster to the queue default.
    opts.emplace_back("orientation-requested", landscape ? "4" : "3");
    // A landscape PDF still uses the same physical A4/Letter sheet. Bind the
    // medium explicitly so the driver cannot choose a different ready size
    // and fit the page to it.
    const auto close = [](double a, double b) {
        return std::abs(a - b) < 0.05;
    };
    const double shortMm = std::min(paperWmm, paperHmm);
    const double longMm = std::max(paperWmm, paperHmm);
    if (close(shortMm, 210.0) && close(longMm, 297.0)) {
        opts.emplace_back("media", "iso_a4_210x297mm");
        opts.emplace_back("PageSize", "A4");
    } else if (close(shortMm, 215.9) && close(longMm, 279.4)) {
        opts.emplace_back("media", "na_letter_8.5x11in");
        opts.emplace_back("PageSize", "Letter");
    } else {
        outMsg = QStringLiteral(
            "Exact-size printing is not yet available for this custom paper "
            "size. Choose A4 or Letter; the job was not sent.");
        return false;
    }
    if (dpi > 0)
        opts.emplace_back("printer-resolution", std::to_string(dpi) + "dpi");
    opts.emplace_back("ColorModel", "Gray");
    // Only send an option the queue actually advertises.
    const auto add = [&](const char* key, const QString& val) {
        if (!val.isEmpty() && printCaps_.find(key))
            opts.emplace_back(key, val.toStdString());
    };
    add("cupsPrintQuality", printQuality_);
    add("MediaType", printMedia_);
    add("InputSlot", printSource_);
    if (copies > 1) opts.emplace_back("copies", std::to_string(copies));
    const QString sheets = pageRanges.trimmed();
    if (!sheets.isEmpty())
        opts.emplace_back("page-ranges", sheets.toStdString());

    std::string msg;
    const bool ok = submitPrintJob(printQueue_.toStdString(),
                                   pdfPath.toStdString(), opts, msg);
    outMsg = QString::fromStdString(msg);
    return ok;
}

// ------------------------------------------------------------- drag & drop

void TileWindow::dragEnterEvent(QDragEnterEvent* e) {
    if (!droppedFiles(e->mimeData()).isEmpty()) e->acceptProposedAction();
}

void TileWindow::dropEvent(QDropEvent* e) {
    const QStringList files = droppedFiles(e->mimeData());
    for (const QString& p : files) {
        if (QFileInfo(p).suffix().toLower() == QStringLiteral("json"))
            loadLayoutPresetFile(p);
        else
            openImagePath(p);
    }
}

} // namespace grain
