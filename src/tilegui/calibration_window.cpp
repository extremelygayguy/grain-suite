#include "tilegui/calibration_window.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QRadioButton>
#include <QSettings>
#include <QStackedWidget>
#include <QVBoxLayout>

#include <QStringList>

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

#include "gui/style_kit.h"
#include "screen/transfer.h"
#include "tile/cal_sheet.h"
#include "tilegui/cal_sheet_widget.h"
#include "tilegui/print_settings_form.h"
#include "tilegui/tile_window.h"

namespace grain {

namespace {

// One line describing the screen, printed in the sheet header and in the
// SCREEN field. lpi and angle only mean anything for ClusteredDot; printing
// them for a blue-noise screen would be provenance that is simply false.
std::string screenSummary(const screen::ScreenParams& sp) {
    std::string s = screen::screenTypeName(sp.type);
    if (sp.type == screen::ScreenType::ClusteredDot)
        s += " " + QString::number(static_cast<double>(sp.lpi), 'f', 0)
                       .toStdString() +
             " LPI " +
             QString::number(static_cast<double>(sp.angleDeg), 'f', 0)
                 .toStdString() +
             " DEG";
    else
        s += " DOT " + std::to_string(sp.dotSize);
    return s;
}

// The OS user, or "" — never a guess and never a crash. $USER is unset in
// plenty of legitimate launches (a .app started by Finder does not always
// inherit it), so fall back to the home directory's own name, and when even
// that says nothing the sheet prints a labelled ruled blank, which is
// exactly the right answer.
std::string osUserName() {
    for (const char* key : {"USER", "LOGNAME"}) {
        const QString v = qEnvironmentVariable(key);
        if (!v.isEmpty()) return v.toStdString();
    }
    const QString home = QDir::home().dirName();
    return home.isEmpty() ? std::string() : home.toStdString();
}

// The app's own hint style: one place, because there are a dozen of them on
// these six pages and a drifting grey would read as a different kind of text.
QLabel* hint(const QString& text) {
    auto* l = new QLabel(text);
    l->setWordWrap(true);
    l->setStyleSheet(QStringLiteral("color: #8a8a8a; font-size: 11px;"));
    return l;
}

// Section headers are QGroupBox because the app-wide QSS already styles them
// as the studio's section rule (style_kit.cpp: no border, 1 px #333333 bottom
// rule, orange DIN Engschrift 15 px title). Nothing here restyles one.
QGroupBox* section(const QString& title, QLayout* inner) {
    auto* box = new QGroupBox(title);
    box->setLayout(inner);
    return box;
}

QLabel* headlineLabel(const QString& text) {
    auto* l = new QLabel(text);
    l->setStyleSheet(QStringLiteral(
        "font-family:'DIN Engschrift Std';font-size:20px;color:#e4e4e9;"));
    return l;
}

// A neutral (light-free) status sentence, for the window's own say(). Distinct
// from setStatusLight's "● text": a running commentary with a green dot on it
// reads as a verdict, and most of what this window says is not one.
void setPlainStatus(QLabel* l, const QString& text) {
    if (!l) return;
    l->setStyleSheet(QStringLiteral("color:#b9b9c0;font-size:12px;"));
    l->setText(text);
}

// ------------------------------------------------------------ test fields
//
// Page 1's two checks need the panel filled edge to edge with ONE value and
// nothing else: a lamp reflection is invisible against a windowed grey, and
// "is the screen at least as bright as the paper" is a question about the
// panel's actual maximum, which any surrounding chrome contaminates. Any key
// or click dismisses it. No Q_OBJECT: nothing connects to it.
class TestField : public QWidget {
public:
    explicit TestField(bool white, QWidget* parent)
        : QWidget(parent, Qt::Window | Qt::FramelessWindowHint),
          white_(white) {
        setAttribute(Qt::WA_DeleteOnClose);
        setFocusPolicy(Qt::StrongFocus);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(), white_ ? Qt::white : Qt::black);
        // The instruction is drawn in the OPPOSITE field's own value at low
        // contrast, in a corner: it must be readable without adding a bright
        // edge anywhere the user is judging.
        p.setPen(QColor(white_ ? 190 : 70, white_ ? 190 : 70,
                        white_ ? 190 : 70));
        p.drawText(rect().adjusted(24, 24, -24, -24),
                   Qt::AlignTop | Qt::AlignLeft,
                   white_ ? QStringLiteral("WHITE FIELD — hold the paper "
                                           "beside it. Any key to close.")
                          : QStringLiteral("BLACK FIELD — look for lamp and "
                                           "window reflections. Any key to "
                                           "close."));
    }
    void keyPressEvent(QKeyEvent*) override { close(); }
    void mousePressEvent(QMouseEvent*) override { close(); }

private:
    bool white_;
};

// ------------------------------------------------------------- sheet render
//
// One funnel for every sheet this window prints — the measurement rounds and
// the proof — so the two cannot differ in anything except the transfer and
// cutoff they are handed. Throws std::runtime_error with a sentence.
struct SheetRender {
    tile::CalSheetLayout lo;
    QImage preview;
};

// Box-average the 1-bit plane down to a preview, then ENCODE the result.
//
// The mean of ink is a LINEAR reflectance (1 - coverage); an 8-bit channel is
// read as encoded. Writing the mean straight in is the bug edit E6 fixes in
// exactView(), and it would be the same bug here — 50% coverage previewing as
// gray 128 where the working space says 186. The encode is the exact inverse
// of the screener's own decode, which is what makes the preview predict the
// sheet. Table, not a per-pixel pow, for the same reason as E6.
QImage previewOfPlane(const screen::BitPlane& bits, double grayGamma,
                      int maxW) {
    if (bits.w <= 0 || bits.h <= 0) return QImage();
    const int64_t step =
        std::max<int64_t>(1, (bits.w + maxW - 1) / std::max(1, maxW));
    const int outW = static_cast<int>((bits.w + step - 1) / step);
    const int outH = static_cast<int>((bits.h + step - 1) / step);
    constexpr int kEnc = 1025;
    std::vector<uint8_t> encode(kEnc);
    const double invG = 1.0 / std::max(0.01, grayGamma);
    for (int i = 0; i < kEnc; ++i)
        encode[static_cast<size_t>(i)] = static_cast<uint8_t>(
            255.0 * std::pow(static_cast<double>(i) / (kEnc - 1), invG) + 0.5);

    QImage img(outW, outH, QImage::Format_Grayscale8);
    img.fill(255);
    for (int oy = 0; oy < outH; ++oy) {
        uchar* dst = img.scanLine(oy);
        const int64_t y0 = static_cast<int64_t>(oy) * step;
        const int64_t y1 = std::min<int64_t>(y0 + step, bits.h);
        for (int ox = 0; ox < outW; ++ox) {
            const int64_t x0 = static_cast<int64_t>(ox) * step;
            const int64_t x1 = std::min<int64_t>(x0 + step, bits.w);
            int64_t ink = 0, n = 0;
            for (int64_t y = y0; y < y1; ++y)
                for (int64_t x = x0; x < x1; ++x, ++n)
                    if (bits.ink(x, y)) ++ink;
            if (!n) continue;
            const double refl =
                1.0 - static_cast<double>(ink) / static_cast<double>(n);
            dst[ox] = encode[static_cast<size_t>(refl * (kEnc - 1) + 0.5)];
        }
    }
    return img;
}

SheetRender renderSheetToPdf(const tile::CalSheetSpec& cs,
                             const screen::ScreenParams& base,
                             const std::vector<float>& lut, float cutoff,
                             const QString& pdfPath) {
    SheetRender out;
    out.lo = tile::buildCalSheet(cs);
    const tile::PosterLayout page = tile::calSheetPageLayout(cs);
    screen::ScreenParams sp = base;
    sp.lut = lut;
    sp.highlightCutoff = cutoff;
    // renderCalSheet insists these agree with the layout: the patch gray bytes
    // were chosen on this gamma's reachable grid, so a mismatch would silently
    // print a different ladder than the layout records.
    sp.dpi = cs.dpi;
    sp.grayGamma = cs.grayGamma;
    screen::BitPlane bits;
    tile::renderCalSheet(out.lo, page, sp, bits, 0);
    tile::writeCalSheetPdf(page, bits, pdfPath.toStdString());
    out.preview = previewOfPlane(bits, static_cast<double>(cs.grayGamma), 520);
    return out;
}

QString sheetPdfPath() {
    return QDir::tempPath() + QStringLiteral("/lre_cal.pdf");
}
QString proofPdfPath() {
    return QDir::tempPath() + QStringLiteral("/lre_cal_proof.pdf");
}

// The three ladders the wizard offers, each with BOTH endpoints duplicated.
//
// There is no grid to choose any more — the measurement swatches are one
// contiguous ascending strip and buildCalSheet DERIVES the row count from
// the swatch-width floor — so the only free choice left is how many rungs to
// measure, which is the choice that was always the interesting one. cols and
// rows survive here solely as the value written to PrinterProfile::cols/rows,
// which printer_profile.cpp still uses to name cells in a round's JSON.
//
// The repeats always include rung 0 and the last rung, because their error
// propagates into every other patch through the endpoint normalization — and
// the two paper-white repeats additionally read sheet illumination
// uniformity for free.
struct GridChoice {
    const char* label;
    int cols, rows;
    std::vector<double> ladder;
    std::vector<int> dups;
};

const std::vector<GridChoice>& gridChoices() {
    static const std::vector<GridChoice> g = {
        {"16 steps, 4 repeats", 5, 4,
         {0.0, 0.02, 0.04, 0.07, 0.10, 0.15, 0.20, 0.30, 0.40, 0.50, 0.60,
          0.70, 0.80, 0.90, 0.95, 1.00},
         {0, 5, 10, 15}},
        {"10 steps, 2 repeats", 4, 3,
         {0.0, 0.03, 0.07, 0.12, 0.20, 0.30, 0.45, 0.60, 0.80, 1.00},
         {0, 9}},
        {"20 steps, 4 repeats", 6, 4,
         {0.0, 0.02, 0.04, 0.06, 0.08, 0.10, 0.13, 0.16, 0.20, 0.25, 0.30,
          0.40, 0.50, 0.60, 0.70, 0.80, 0.88, 0.93, 0.97, 1.00},
         {0, 6, 13, 19}},
    };
    return g;
}

QString num(double v, int dec = 3) {
    return QString::number(v, 'f', dec);
}

} // namespace

// ---------------------------------------------------------------- the plot
//
// Measured (d, mu) points with their sigma bars, the fitted response P, the
// 45-degree diagonal, and the resulting transfer T. Older rounds are drawn
// dimmer, matching their recency weight. No Q_OBJECT: file-local, no moc.
class ResponsePlot : public QWidget {
public:
    explicit ResponsePlot(QWidget* parent = nullptr) : QWidget(parent) {
        setMinimumSize(300, 240);
    }

    // The fit just computed, and every retained round's own observations.
    // The response handed in LAST time is kept and drawn dimmer, which is how
    // round 2+ shows convergence: two curves lying on each other mean the
    // printer stopped moving, and the wizard is done.
    void setData(const screen::TransferFit& fit,
                 const std::vector<screen::RoundSamples>& rounds) {
        if (fit_.responseSamples.size() > 1) prev_ = fit_.responseSamples;
        fit_ = fit;
        rounds_ = rounds;
        update();
    }
    void clear() {
        fit_ = screen::TransferFit{};
        rounds_.clear();
        prev_.clear();
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(), QColor(0x1b, 0x1b, 0x1b));
        const QRectF box = QRectF(rect()).adjusted(34, 12, -10, -24);
        if (box.width() < 40 || box.height() < 40) return;
        const auto X = [&](double d) { return box.left() + d * box.width(); };
        const auto Y = [&](double v) { return box.bottom() - v * box.height(); };

        // Grid at tenths, and the 45-degree diagonal: the line a linear
        // printer would lie on, which is what every curve here is judged
        // against.
        p.setPen(QPen(QColor(0x2c, 0x2c, 0x2c), 1));
        for (int i = 0; i <= 10; ++i) {
            const double t = i / 10.0;
            p.drawLine(QPointF(X(t), box.top()), QPointF(X(t), box.bottom()));
            p.drawLine(QPointF(box.left(), Y(t)), QPointF(box.right(), Y(t)));
        }
        p.setPen(QPen(QColor(0x55, 0x55, 0x55), 1, Qt::DashLine));
        p.drawLine(QPointF(X(0), Y(0)), QPointF(X(1), Y(1)));

        // The previous round's response, so convergence is visible rather
        // than asserted.
        if (prev_.size() > 1) {
            p.setPen(QPen(QColor(0x5a, 0x5a, 0x5a), 1));
            drawSamples(p, prev_, X, Y);
        }
        // P, the fitted printer response on DEVICE coverage.
        if (fit_.responseSamples.size() > 1) {
            p.setPen(QPen(QColor(0xe4, 0xe4, 0xe9), 2));
            drawSamples(p, fit_.responseSamples, X, Y);
        }
        // T, the transfer that inverts it. Plotted on the same unit square
        // with NOMINAL coverage on x: it is the reflection of P, and seeing
        // the two mirror each other about the diagonal is the whole check.
        if (fit_.lut.size() == 256) {
            p.setPen(QPen(accent(), 2));
            QPolygonF poly;
            for (int k = 0; k < 256; ++k)
                poly << QPointF(X(k / 255.0),
                                Y(static_cast<double>(fit_.lut[static_cast<
                                    size_t>(k)])));
            p.drawPolyline(poly);
        }

        // The observations, newest brightest — the same ordering as their
        // recency weight in the fit.
        const int nr = static_cast<int>(rounds_.size());
        for (int r = 0; r < nr; ++r) {
            const int shade = nr <= 1 ? 210 : 110 + 100 * r / (nr - 1);
            const QColor c(shade, shade, 255 - shade / 3);
            p.setPen(QPen(c, 1));
            for (const screen::RoundSample& s : rounds_[static_cast<size_t>(r)].s) {
                const double x = X(s.d);
                p.drawLine(QPointF(x, Y(std::max(0.0, s.mu - s.sigmaMu))),
                           QPointF(x, Y(std::min(1.0, s.mu + s.sigmaMu))));
                p.drawEllipse(QPointF(x, Y(s.mu)), 2.0, 2.0);
            }
        }

        p.setPen(QColor(0x8a, 0x8a, 0x8a));
        p.drawText(QRectF(box.left(), box.bottom() + 4, box.width(), 18),
                   Qt::AlignHCenter,
                   QStringLiteral("coverage  ·  white = measured response P  "
                                  "·  orange = transfer T  ·  dashed = linear"));
    }

private:
    template <typename FX, typename FY>
    static void drawSamples(QPainter& p, const std::vector<double>& s, FX X,
                            FY Y) {
        QPolygonF poly;
        const double n = static_cast<double>(s.size() - 1);
        for (size_t k = 0; k < s.size(); ++k)
            poly << QPointF(X(static_cast<double>(k) / n), Y(s[k]));
        p.drawPolyline(poly);
    }

    screen::TransferFit fit_;
    std::vector<screen::RoundSamples> rounds_;
    std::vector<double> prev_;
};

// --------------------------------------------------------------- lifetime

CalibrationWindow::CalibrationWindow(TileWindow* owner)
    : QWidget(owner, Qt::Window), owner_(owner) {
    // Parented to TileWindow but flagged as a top-level window: not modal (a
    // preflight completion or a render error must never land behind an
    // exec()), yet guaranteed to die with the window whose print members every
    // PrintSettingsForm here points into.
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(QStringLiteral("Printer Calibration"));
    resize(1040, 760);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(14, 10, 14, 10);
    root->setSpacing(8);

    auto* headRow = new QHBoxLayout;
    headline_ = headlineLabel(QStringLiteral("Printer Calibration"));
    headRow->addWidget(headline_);
    headRow->addStretch(1);
    progressLabel_ = new QLabel;
    progressLabel_->setStyleSheet(QStringLiteral(
        "font-family:'DIN Engschrift Std';font-size:14px;color:#8a8a8a;"));
    headRow->addWidget(progressLabel_);
    root->addLayout(headRow);

    statusPill_ = new QLabel;
    statusPill_->setWordWrap(true);
    root->addWidget(statusPill_);

    pages_ = new QStackedWidget;
    pages_->addWidget(buildSetup());        // Setup
    pages_->addWidget(buildEnvironment());  // Environment
    pages_->addWidget(buildPrintSheet());   // PrintSheet
    pages_->addWidget(buildMatch());        // Match
    pages_->addWidget(buildReview());       // Review
    pages_->addWidget(buildDecide());       // Decide
    root->addWidget(pages_, 1);

    applyGridChoice();
    refreshBinding();
    goTo(Setup);
}

CalibrationWindow::~CalibrationWindow() = default;

// ------------------------------------------------------------ small chrome

void CalibrationWindow::setPill(QLabel* pill, screen::BindStatus st,
                                const QString& text) {
    if (!pill) return;
    StatusLight light = StatusLight::Red;
    if (st == screen::BindStatus::Exact) light = StatusLight::Green;
    else if (st == screen::BindStatus::Tolerated) light = StatusLight::Amber;
    setStatusLight(pill, light, text);
}

void CalibrationWindow::say(const QString& msg) {
    setPlainStatus(statusPill_, msg);
}

void CalibrationWindow::goTo(Page p) {
    pages_->setCurrentIndex(static_cast<int>(p));
    switch (p) {
        case Setup:
            headline_->setText(QStringLiteral("1 · Set up"));
            break;
        case Environment:
            headline_->setText(QStringLiteral("2 · Viewing conditions"));
            break;
        case PrintSheet:
            headline_->setText(QStringLiteral("3 · Print the target sheet"));
            break;
        case Match:
            headline_->setText(QStringLiteral("4 · Match the sheet on screen"));
            break;
        case Review:
            headline_->setText(QStringLiteral("5 · Review the measurement"));
            break;
        case Decide:
            headline_->setText(QStringLiteral("6 · Save the correction"));
            break;
        default:
            break;
    }
    // The match surface paints an L*50 mat on purpose: simultaneous contrast
    // is the largest error source in visual matching and the printed patch's
    // surround is paper. Any BRIGHT panel beside it re-introduces the surround
    // error, so the wizard's own chrome dims to near-invisible there. The
    // window colour (#252525) is darker than the mat, so keeping the header
    // row costs nothing — it is the light text that had to go.
    const bool match = p == Match;
    headline_->setStyleSheet(
        match ? QStringLiteral("font-family:'DIN Engschrift Std';"
                               "font-size:20px;color:#5a5a5a;")
              : QStringLiteral("font-family:'DIN Engschrift Std';"
                               "font-size:20px;color:#e4e4e9;"));
    if (match) {
        // The whole window, no margins: the sheet must be as physically large
        // as the panel allows, and every millimetre of chrome shrinks it.
        layout()->setContentsMargins(2, 2, 2, 2);
        if (sheetView_) sheetView_->setFocus();
    } else {
        layout()->setContentsMargins(14, 10, 14, 10);
    }
    if (p == Review) refreshReview();
    if (p == Decide) refreshDecide();
}

// ------------------------------------------------------------- the binding

void CalibrationWindow::refreshBinding() {
    // TileWindow's raw sp_, not liveScreenParams(): the binding must describe
    // the screen the user works in, and screenParamsFor() would have already
    // folded a previously measured LUT into it.
    const screen::ProfileBinding live = screen::ProfileBinding::fromLive(
        owner_->sp_, owner_->spec_.sheet, owner_->printQueue_.toStdString(),
        owner_->printMedia_.toStdString(),
        owner_->printQuality_.toStdString(),
        owner_->printSource_.toStdString());

    if (!profile_.rounds.empty()) {
        // A session with measurements in it owns profile_ outright: re-reading
        // the store here would throw away rounds the user spent ten minutes
        // matching. All that is re-evaluated is whether the settings still
        // describe the sheets already printed.
        bind_ = screen::bindProfile(profile_.binding, live);
        if (bind_.status != screen::BindStatus::Exact &&
            bind_.status != screen::BindStatus::Tolerated)
            say(QStringLiteral(
                    "The print settings no longer match the sheets already "
                    "measured in this session — %1. Finish or discard this "
                    "session before changing them.")
                    .arg(QString::fromStdString(bind_.summary)));
        refreshDecide();
        return;
    }

    haveStored_ = false;
    foundPath_.clear();
    profile_ = screen::PrinterProfile{};
    profile_.binding = live;
    // Self-bind: Exact for anything linearizable, Unusable for Threshold. This
    // is what gates the Start buttons, so the gate uses the same function the
    // render path uses rather than a second opinion.
    bind_ = screen::bindProfile(live, live);

    std::optional<screen::ProfileHit> hit;
    try {
        hit = screen::findProfileFor(live);
    } catch (const std::exception&) {
        hit.reset();  // an unreadable store is uncalibrated, never fatal
    }
    if (hit) {
        profile_ = hit->profile;
        bind_ = hit->bind;
        foundPath_ = QString::fromStdString(hit->path);
        haveStored_ = true;
    } else {
        // findProfileFor deliberately returns APPROVED hits with a usable
        // binding only. A profile that exists but does not match is exactly
        // what the user most needs told about, so look for it by its own slug
        // and report what differs.
        const std::string slug = screen::profileSlug(live);
        for (const std::string& dir : screen::profileSearchPaths()) {
            const QString path =
                QString::fromStdString(dir) + QStringLiteral("/") +
                QString::fromStdString(slug);
            if (!QFileInfo::exists(path)) continue;
            try {
                screen::PrinterProfile p =
                    screen::loadProfile(path.toStdString());
                const screen::BindResult b =
                    screen::bindProfile(p.binding, live);
                profile_ = p;
                bind_ = b;
                foundPath_ = path;
                haveStored_ = true;
            } catch (const std::exception&) {
                // Malformed: skipped, exactly as the store itself skips it.
            }
            break;
        }
        if (!haveStored_) {
            profile_ = screen::PrinterProfile{};
            profile_.binding = live;
            bind_ = screen::bindProfile(live, live);
        }
    }
    roundIndex_ = static_cast<int>(profile_.rounds.size());

    // --- SCREEN echo. Read-only, and tagged where a field would invalidate a
    // profile, because "the correction is valid only for this exact
    // combination" is unenforceable if the combination is not on screen.
    if (screenEcho_) {
        const screen::ScreenParams& sp = owner_->sp_;
        QStringList lines;
        lines << QStringLiteral("screen: %1, dot %2 px   [key]")
                     .arg(QString::fromUtf8(screen::screenTypeName(sp.type)))
                     .arg(sp.dotSize);
        if (sp.type == screen::ScreenType::ClusteredDot)
            lines << QStringLiteral("ruling: %1 lpi at %2°   [key]")
                         .arg(num(sp.lpi, 1))
                         .arg(num(sp.angleDeg, 1));
        lines << QStringLiteral("resolution: %1 dpi   [key]").arg(sp.dpi);
        lines << QStringLiteral("gray gamma: %1").arg(num(sp.grayGamma, 2));
        lines << QStringLiteral("highlight cutoff: %1")
                     .arg(sp.highlightCutoff > 0.0f
                              ? num(sp.highlightCutoff, 3)
                              : QStringLiteral("off"));
        lines << QStringLiteral("paper: %1 x %2 mm, hardware margin %3 mm")
                     .arg(num(owner_->spec_.sheet.paperW, 1))
                     .arg(num(owner_->spec_.sheet.paperH, 1))
                     .arg(num(owner_->spec_.sheet.hardwareMargin, 2));
        screenEcho_->setText(lines.join(QStringLiteral("\n")));
    }

    // --- PROFILE pill + the sentences under it.
    QStringList detail;
    const bool unusable = bind_.status == screen::BindStatus::Unusable;
    if (unusable) {
        setPill(profilePill_, screen::BindStatus::Unusable,
                QStringLiteral("A fixed threshold screen has no tone to "
                               "linearize."));
        detail << QStringLiteral(
            "maskThreshold returns a constant for Threshold, so a monotone LUT "
            "would only relocate one black/white cut point. Pick the screen "
            "you will actually print with.");
    } else if (haveStored_ && (bind_.status == screen::BindStatus::Exact ||
                               bind_.status == screen::BindStatus::Tolerated)) {
        setPill(profilePill_, bind_.status,
                QStringLiteral("%1 profile, %2 round%3, saved %4, max "
                               "correction %5%")
                    .arg(profile_.approved ? QStringLiteral("Approved")
                                           : QStringLiteral("Unapproved"))
                    .arg(profile_.retainedRoundCount())
                    .arg(profile_.retainedRoundCount() == 1
                             ? QString()
                             : QStringLiteral("s"))
                    .arg(QString::fromStdString(profile_.updated).left(10))
                    .arg(num(profile_.transfer.maxCorrection * 100.0, 0)));
    } else if (haveStored_) {
        setPill(profilePill_, bind_.status,
                QStringLiteral("A profile exists for this printer but does "
                               "not describe these settings."));
    } else {
        setPill(profilePill_, screen::BindStatus::Mismatched,
                QStringLiteral("No profile for these settings — this printer "
                               "is uncorrected."));
    }
    for (const std::string& d : bind_.differences)
        detail << QStringLiteral("• %1").arg(QString::fromStdString(d));

    // The cutoff warning is separate from the profile state: both can be true
    // at once, and the cutoff is the one the user can fix in one click.
    const bool cutoffOn = owner_->sp_.highlightCutoff > 0.0f;
    if (cutoffOn)
        detail << QStringLiteral(
                      "Highlight cutoff is %1. Measure with it OFF — LRE will "
                      "suggest a value from the measured ink onset afterwards.")
                      .arg(num(owner_->sp_.highlightCutoff, 3));
    if (cutoffZeroBtn_) cutoffZeroBtn_->setVisible(cutoffOn);

    // The device resolution the selected quality keyword really commands. Not
    // part of the binding key — the key must stay whatever autoBindProfile()
    // keys on, or a profile would never re-bind — but a plane screened finer
    // than the printer will image is downsampled inside the printer, which
    // destroys the dot structure the whole measurement is about.
    const int devDpi = output_ ? output_->selectedDpi() : 0;
    if (devDpi > 0 && devDpi != owner_->sp_.dpi)
        detail << QStringLiteral(
                      "This queue's \"%1\" quality selects %2 dpi, but the "
                      "plane is screened at %3 dpi. Calibrate at the "
                      "resolution the printer will actually image.")
                      .arg(owner_->printQuality_)
                      .arg(devDpi)
                      .arg(owner_->sp_.dpi);

    if (profileDetail_) {
        profileDetail_->setText(detail.join(QStringLiteral("\n")));
        profileDetail_->setVisible(!detail.isEmpty());
    }
    if (startFreshBtn_) startFreshBtn_->setEnabled(!unusable);
    if (continueBtn_)
        continueBtn_->setEnabled(!unusable && haveStored_ &&
                                 !profile_.rounds.empty() &&
                                 (bind_.status == screen::BindStatus::Exact ||
                                  bind_.status ==
                                      screen::BindStatus::Tolerated));
    if (unsafeBtn_)
        unsafeBtn_->setVisible(!unusable && haveStored_ &&
                               bind_.status == screen::BindStatus::Mismatched);
    refreshDecide();
}

// -------------------------------------------------------------- page 0 SETUP

QWidget* CalibrationWindow::buildSetup() {
    auto* page = new QWidget;
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(0, 0, 0, 0);

    // PRINTER — the SAME component the OUTPUT panel uses, bound to the same
    // members and the same QSettings keys. There is no second print dialog in
    // this app by design, so "print from inside the wizard using the app's own
    // print settings" resolves to reusing this widget.
    auto* printerLay = new QVBoxLayout;
    output_ = owner_->makePrintSettingsForm(
        PrintSettingsForm::Mode::Calibration, page);
    connect(output_, &PrintSettingsForm::changed, this,
            &CalibrationWindow::refreshBinding);
    printerLay->addWidget(output_);
    lay->addWidget(section(QStringLiteral("PRINTER"), printerLay));

    auto* screenLay = new QVBoxLayout;
    screenEcho_ = new QLabel;
    screenEcho_->setStyleSheet(QStringLiteral("font-size:12px;"));
    screenLay->addWidget(screenEcho_);
    screenLay->addWidget(hint(QStringLiteral(
        "Fields marked [key] are part of the profile's binding: the correction "
        "is valid only for this exact combination, because dot gain is a "
        "perimeter effect. Calibrate in the screen you actually work in.")));
    lay->addWidget(section(QStringLiteral("SCREEN"), screenLay));

    auto* profLay = new QVBoxLayout;
    profilePill_ = new QLabel;
    profilePill_->setWordWrap(true);
    profLay->addWidget(profilePill_);
    profileDetail_ = hint(QString());
    profLay->addWidget(profileDetail_);
    cutoffZeroBtn_ = new QPushButton(QStringLiteral("Set cutoff to 0"));
    connect(cutoffZeroBtn_, &QPushButton::clicked, this, [this] {
        owner_->sp_.highlightCutoff = 0.0f;
        owner_->specChanged();
        owner_->rebuildControls();  // the SCREEN panel's own field must follow
        refreshBinding();
        say(QStringLiteral("Highlight cutoff set to 0 for the measurement."));
    });
    profLay->addWidget(cutoffZeroBtn_, 0, Qt::AlignLeft);
    lay->addWidget(section(QStringLiteral("PROFILE"), profLay));

    auto* optForm = new QFormLayout;
    modeBox_ = new QComboBox;
    modeBox_->addItem(QStringLiteral("Screen dither (recommended)"),
                      static_cast<int>(screen::MatchMode::AreaMix));
    modeBox_->addItem(QStringLiteral("Solid grey"),
                      static_cast<int>(screen::MatchMode::FlatGray));
    optForm->addRow(QStringLiteral("Match against"), modeBox_);

    gridBox_ = new QComboBox;
    for (const GridChoice& g : gridChoices())
        gridBox_->addItem(QString::fromUtf8(g.label));
    gridBox_->setToolTip(QStringLiteral(
        "How many rungs the ladder measures. The sheet lays them out as one "
        "contiguous strip of abutting swatches and wraps onto another row "
        "rather than let a swatch go too narrow to match comfortably, so the "
        "row count is derived, not chosen."));
    optForm->addRow(QStringLiteral("Steps"), gridBox_);
    connect(gridBox_, &QComboBox::activated, this,
            [this](int) { applyGridChoice(); });

    quickCheck_ = new QCheckBox(
        QStringLiteral("Quick mode (one settle per patch)"));
    quickCheck_->setToolTip(QStringLiteral(
        "Halves the time and loses the per-patch precision estimate: the fit "
        "then weights every patch by one assumed sigma instead of the "
        "observed |ascending - descending| / 2."));
    optForm->addRow(quickCheck_);
    secondPassCheck_ = new QCheckBox(QStringLiteral("Second pass"));
    secondPassCheck_->setChecked(true);
    secondPassCheck_->setToolTip(QStringLiteral(
        "Walk the cells once more in the now-converged context. Each revisit "
        "is a small nudge; about a minute for the sheet."));
    optForm->addRow(secondPassCheck_);

    // Solid grey is the cross-check path, and the only one that consults the
    // display model at all — so its controls appear only when it is chosen,
    // with the cost stated.
    displayRow_ = new QWidget;
    auto* dispLay = new QFormLayout(displayRow_);
    dispLay->setContentsMargins(0, 0, 0, 0);
    encodingBox_ = new QComboBox;
    encodingBox_->addItem(QStringLiteral("sRGB"),
                          static_cast<int>(screen::DisplayEncoding::Srgb));
    encodingBox_->addItem(QStringLiteral("Pure gamma 2.2"),
                          static_cast<int>(screen::DisplayEncoding::PurePower));
    dispLay->addRow(QStringLiteral("Display encoding"), encodingBox_);
    dispLay->addRow(hint(QStringLiteral(
        "Solid grey inherits the display model's error, which the dither does "
        "not: the dither's luminance is a spatial mixture of display black and "
        "display white, the two values the endpoint normalization already "
        "divides out, so panel gamma, ICC profile, brightness and ambient "
        "never enter the arithmetic.")));
    optForm->addRow(displayRow_);
    displayRow_->setVisible(false);
    connect(modeBox_, &QComboBox::activated, this, [this](int) {
        displayRow_->setVisible(modeBox_->currentData().toInt() ==
                                static_cast<int>(screen::MatchMode::FlatGray));
    });
    lay->addWidget(section(QStringLiteral("OPTIONS"), optForm));

    lay->addStretch(1);

    auto* btns = new QHBoxLayout;
    startFreshBtn_ = new QPushButton(QStringLiteral("Start fresh "
                                                    "(uncorrected)"));
    connect(startFreshBtn_, &QPushButton::clicked, this,
            &CalibrationWindow::startFresh);
    btns->addWidget(startFreshBtn_);
    continueBtn_ =
        new QPushButton(QStringLiteral("Continue from existing profile"));
    connect(continueBtn_, &QPushButton::clicked, this,
            &CalibrationWindow::continueExisting);
    btns->addWidget(continueBtn_);
    auto* loadBtn = new QPushButton(QStringLiteral("Load Profile…"));
    connect(loadBtn, &QPushButton::clicked, this,
            &CalibrationWindow::loadProfileDialog);
    btns->addWidget(loadBtn);
    unsafeBtn_ = new QPushButton(QStringLiteral("Apply anyway (unsafe)"));
    unsafeBtn_->setToolTip(QStringLiteral(
        "Continue from a profile whose binding does not match these settings. "
        "Dot gain does not transfer between printers, papers or screens, so "
        "the starting transfer will be wrong — the loop can still converge "
        "from it, but round 1 will read as badly non-linear."));
    connect(unsafeBtn_, &QPushButton::clicked, this,
            &CalibrationWindow::continueExisting);
    btns->addWidget(unsafeBtn_);
    btns->addStretch(1);
    auto* closeBtn = new QPushButton(QStringLiteral("Close"));
    connect(closeBtn, &QPushButton::clicked, this, &QWidget::close);
    btns->addWidget(closeBtn);
    lay->addLayout(btns);
    return page;
}

void CalibrationWindow::applyGridChoice() {
    const std::vector<GridChoice>& g = gridChoices();
    int i = gridBox_ ? gridBox_->currentIndex() : 0;
    if (i < 0 || i >= static_cast<int>(g.size())) i = 0;
    gridCols_ = g[static_cast<size_t>(i)].cols;
    gridRows_ = g[static_cast<size_t>(i)].rows;
    ladder_ = g[static_cast<size_t>(i)].ladder;
    dupIndices_ = g[static_cast<size_t>(i)].dups;
}

void CalibrationWindow::startFresh() {
    // Keep the binding (it describes the live settings) and throw away
    // everything measured: round 1 prints UNCORRECTED, and the sheet header
    // says so, so the paper is self-describing after it leaves the printer.
    const screen::ProfileBinding keep = profile_.binding;
    profile_ = screen::PrinterProfile{};
    profile_.binding = keep;
    profile_.created = screen::isoUtcNow();
    profile_.mode = static_cast<screen::MatchMode>(
        modeBox_->currentData().toInt());
    profile_.cols = gridCols_;
    profile_.rows = gridRows_;
    profile_.ladder = ladder_;
    startedUncorrected_ = true;
    roundIndex_ = 0;
    firstPass_.clear();
    inSecondPass_ = false;
    fitOk_ = false;
    fitError_.clear();
    fit_ = screen::TransferFit{};
    if (plot_) plot_->clear();
    goTo(Environment);
}

void CalibrationWindow::continueExisting() {
    if (!haveStored_ || profile_.rounds.empty()) {
        say(QStringLiteral("There is no stored profile with measurement rounds "
                           "to continue from."));
        return;
    }
    // Round 1 of this session prints THROUGH the stored transfer, which makes
    // it a validation sheet as well as a measurement: a printer already close
    // to linear measures close to the diagonal and the wizard says converged.
    startedUncorrected_ = false;
    profile_.mode =
        static_cast<screen::MatchMode>(modeBox_->currentData().toInt());
    roundIndex_ = static_cast<int>(profile_.rounds.size());
    firstPass_.clear();
    inSecondPass_ = false;
    refit();
    goTo(Environment);
}

void CalibrationWindow::loadProfileDialog() {
    const QString dir = QString::fromStdString(screen::userProfileDir());
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("Load Printer Profile"), dir,
        QStringLiteral("Laser Raster Engine printer profiles (*.json)"));
    if (path.isEmpty()) return;
    try {
        screen::PrinterProfile p = screen::loadProfile(path.toStdString());
        profile_ = p;
        // Bound against the LIVE settings, not against the file's own copy:
        // what matters is whether this transfer describes the printer as it is
        // configured right now.
        const screen::ProfileBinding live = screen::ProfileBinding::fromLive(
            owner_->sp_, owner_->spec_.sheet,
            owner_->printQueue_.toStdString(),
            owner_->printMedia_.toStdString(),
            owner_->printQuality_.toStdString(),
            owner_->printSource_.toStdString());
        bind_ = screen::bindProfile(p.binding, live);
        foundPath_ = path;
        haveStored_ = true;
        roundIndex_ = static_cast<int>(profile_.rounds.size());
        if (profile_.ladder.size() >= 2 && profile_.ladder.front() == 0.0 &&
            profile_.ladder.back() == 1.0) {
            // Continuing a profile means printing the SAME ladder: a round
            // measured on a different set of coverages is a different sheet.
            // (Restoring cols/rows, which is all this used to do, restored
            // nothing — the strip has no grid and the ladder is what the
            // rounds were actually measured on.)
            ladder_ = profile_.ladder;
            // The profile does not record WHICH rungs were repeated, so let
            // buildCalSheet derive them: both endpoints plus the thirds. An
            // index carried over from the combo could point off the end of a
            // ladder of a different length, which buildCalSheet rejects.
            dupIndices_.clear();
            gridCols_ = profile_.cols;
            gridRows_ = profile_.rows;
        }
        refit();
        say(QStringLiteral("Loaded %1 — %2 round(s). %3")
                .arg(QFileInfo(path).fileName())
                .arg(profile_.retainedRoundCount())
                .arg(QString::fromStdString(bind_.summary)));
        // Repaint the pill and buttons from the newly loaded profile without
        // re-resolving the store (refreshBinding would, since rounds is not
        // empty only after this assignment — so call it and let it take the
        // in-session branch).
        refreshBinding();
    } catch (const std::exception& e) {
        QMessageBox::warning(this, QStringLiteral("Printer profile"),
                             QString::fromUtf8(e.what()));
    }
}

// -------------------------------------------------------- page 1 ENVIRONMENT

QWidget* CalibrationWindow::buildEnvironment() {
    auto* page = new QWidget;
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(0, 0, 0, 0);

    auto* checkLay = new QVBoxLayout;
    static const char* kTexts[4] = {
        "Auto-brightness, Night Shift and True Tone are off, and brightness is "
        "fixed for the whole session.",
        "No lamp and no window is reflected in the panel.",
        "The screen is at least as bright as the paper.",
        "I will hold the sheet at the angle where the darkest patch looks "
        "darkest, and keep that angle.",
    };
    for (int i = 0; i < 4; ++i) {
        envCheck_[i] = new QCheckBox(QString::fromUtf8(kTexts[i]));
        envCheck_[i]->setStyleSheet(QStringLiteral("font-size:12px;"));
        connect(envCheck_[i], &QCheckBox::toggled, this,
                [this](bool) { updateEnvironmentGate(); });
        auto* row = new QHBoxLayout;
        row->addWidget(envCheck_[i], 1);
        if (i == 1) {
            auto* b = new QPushButton(QStringLiteral("Show black field"));
            connect(b, &QPushButton::clicked, this,
                    [this] { showTestField(false); });
            row->addWidget(b);
        } else if (i == 2) {
            auto* b = new QPushButton(QStringLiteral("Show white field"));
            connect(b, &QPushButton::clicked, this,
                    [this] { showTestField(true); });
            row->addWidget(b);
        }
        checkLay->addLayout(row);
    }
    // The two non-obvious ones, spelled out. Both are first-order error
    // sources that nothing downstream can detect.
    checkLay->addWidget(hint(QStringLiteral(
        "If the screen is dimmer than the paper, the paper-white match clips "
        "at the panel's maximum and the endpoint normalization every other "
        "patch depends on collapses — silently.\n"
        "Laser toner is glossier than paper, so the solid-black patch's "
        "apparent lightness swings enormously with viewing angle. Fixing the "
        "angle is worth more than any other single precaution here.")));
    lay->addWidget(section(QStringLiteral("BEFORE YOU START"), checkLay));

    auto* flareLay = new QVBoxLayout;
    flareGroup_ = new QButtonGroup(this);
    struct Flare {
        const char* label;
        double value;
    };
    static const Flare kFlares[3] = {{"none (0.002)", 0.002},
                                     {"faint (0.006)", 0.006},
                                     {"obvious (0.020)", 0.020}};
    auto* flareRow = new QHBoxLayout;
    flareRow->addWidget(new QLabel(
        QStringLiteral("Room reflection in the black field:")));
    for (int i = 0; i < 3; ++i) {
        auto* r = new QRadioButton(QString::fromUtf8(kFlares[i].label));
        if (i == 1) r->setChecked(true);
        flareGroup_->addButton(r, i);
        flareRow->addWidget(r);
    }
    flareRow->addStretch(1);
    flareLay->addLayout(flareRow);
    flareLay->addWidget(hint(QStringLiteral(
        "Veiling glare is common-mode and cancels in the endpoint "
        "normalization, so it is recorded rather than measured — it is here so "
        "a round stays re-interpretable years later, not because the fit needs "
        "it. In overlay mode rest the sheet ON the glass; never press on the "
        "panel.")));
    lay->addWidget(section(QStringLiteral("VIEWING"), flareLay));
    lay->addStretch(1);

    auto* btns = new QHBoxLayout;
    auto* back = new QPushButton(QStringLiteral("Back"));
    connect(back, &QPushButton::clicked, this, [this] { goTo(Setup); });
    btns->addWidget(back);
    btns->addStretch(1);
    envNextBtn_ = new QPushButton(QStringLiteral("Continue →"));
    connect(envNextBtn_, &QPushButton::clicked, this, [this] {
        const int id = flareGroup_->checkedId();
        display_.flare = kFlares[id < 0 || id > 2 ? 1 : id].value;
        display_.encoding = static_cast<screen::DisplayEncoding>(
            encodingBox_->currentData().toInt());
        display_.gamma = 2.2;
        goTo(PrintSheet);
        // The round line and the preview depend on the round number and the
        // transfer in force, both of which are now settled.
        if (roundLabel_) roundLabel_->setText(roundLine());
    });
    btns->addWidget(envNextBtn_);
    lay->addLayout(btns);
    updateEnvironmentGate();
    return page;
}

void CalibrationWindow::updateEnvironmentGate() {
    bool all = true;
    for (int i = 0; i < 4; ++i)
        if (!envCheck_[i] || !envCheck_[i]->isChecked()) all = false;
    if (envNextBtn_) envNextBtn_->setEnabled(all);
}

void CalibrationWindow::showTestField(bool white) {
    auto* f = new TestField(white, this);
    f->showFullScreen();
    f->raise();
    f->activateWindow();
    f->setFocus();
}

// -------------------------------------------------------------- page 2 PRINT

std::vector<float> CalibrationWindow::currentLut() const {
    // T_prev: the transfer the NEXT sheet must print through. Always 256
    // entries — round 1 stores an explicit identity so a round's device
    // coverages stay recoverable and dropping any round stays exact.
    if (startedUncorrected_ && profile_.rounds.empty())
        return screen::identityTransfer();
    if (profile_.transfer.lut.size() == screen::kTransferSize)
        return profile_.transfer.lut;
    return screen::identityTransfer();
}

tile::CalSheetSpec CalibrationWindow::sheetSpec() const {
    tile::CalSheetSpec cs;
    cs.sheet = owner_->spec_.sheet;  // buildCalSheet forces landscape
    cs.dpi = owner_->sp_.dpi;
    cs.grayGamma = owner_->sp_.grayGamma;
    cs.coverages = ladder_;
    cs.duplicates = dupIndices_;
    // The swatches are one contiguous ascending strip, not a grid: they abut
    // edge to edge so each is nulled against its neighbour across a shared
    // edge, and the row count is DERIVED from this floor rather than chosen.
    // The default suits A4 and Letter landscape at every resolution we
    // screen at, so the wizard does not expose it.
    cs.minSwatchWmm = 12.0;
    cs.showPatchValues = true;
    cs.notesLines = 3;
    // Settled HERE, not left to buildCalSheet: the metadata block prints the
    // serial and the block is an INPUT to the build, so deriving it inside
    // would give the header one serial and the SERIAL field another. New
    // every round, same as before.
    cs.serial = tile::calSerial(static_cast<uint64_t>(
        QDateTime::currentMSecsSinceEpoch()));
    cs.permutationSeed = 0;     // derived from the serial
    cs.roundIndex = roundIndex_;
    // The header must say which sheet the observer is holding: a corrected
    // sheet matched as if it were uncorrected produces a second correction on
    // top of the first.
    cs.corrected = !(startedUncorrected_ && profile_.rounds.empty());
    // Provenance printed on the paper, so a sheet found in a drawer months
    // later can still be matched to what made it. This is the one-line
    // version in the header; the metadata block below is the same facts in
    // labelled fields, which is what a human actually reads back.
    std::string note = screenSummary(owner_->sp_);
    note += " " + std::to_string(cs.dpi) + " DPI";
    if (!owner_->printQueue_.isEmpty())
        note += " " + owner_->printQueue_.toStdString();
    if (!owner_->printMedia_.isEmpty())
        note += " " + owner_->printMedia_.toStdString();
    if (!owner_->printQuality_.isEmpty())
        note += " " + owner_->printQuality_.toStdString();
    cs.setupNote = tile::sanitizeLabel(note);
    cs.showProof = true;

    // --- the metadata block ----------------------------------------------
    //
    // graincore has no clock and no user lookup by design, so the date, the
    // time and the operator are INPUTS: this is the GUI's half of filling
    // them, and runCalTarget in the CLI is the other. Both use the SAME
    // field labels, so a sheet's provenance reads identically whichever tool
    // printed it.
    //
    // Every field we can answer is PRINTED; only what a human must supply is
    // left ruled and blank. An empty value is not an omission — it renders
    // as a labelled blank, so "no media was chosen" and "write the media
    // here" are the same thing on paper, which is what you want.
    const QDateTime now = QDateTime::currentDateTime();
    // QUALITY carries the resolution it selects, because the quality keyword
    // IS the resolution control on these queues (print_settings_form.h) and
    // a sheet recording "Normal" without saying 600 dpi has recorded nothing
    // checkable. selectedDpi() returns 0 when the PPD declares no mapping,
    // and then we say nothing rather than guess.
    std::string quality = owner_->printQuality_.toStdString();
    if (!quality.empty() && printOut_) {
        const int qdpi = printOut_->selectedDpi();
        if (qdpi > 0) quality += " " + std::to_string(qdpi) + " DPI";
    }
    // The transfer this sheet is being printed THROUGH, and how hard it is
    // working: near 0 pct means the printer was already linear, a big number
    // means the previous round measured it a long way off.
    std::string correction = "UNCORRECTED";
    if (cs.corrected) {
        const std::vector<float> lut = currentLut();
        double worst = 0.0;
        for (size_t i = 0; i < lut.size(); ++i)
            worst = std::max(
                worst, std::fabs(static_cast<double>(lut[i]) -
                                 static_cast<double>(i) /
                                     static_cast<double>(lut.size() - 1)));
        correction = "CORRECTED MAX " +
                     QString::number(worst * 100.0, 'f', 1).toStdString() +
                     " PCT";
    }
    cs.info = {
        {"PRINTER", owner_->printQueue_.toStdString()},
        {"MEDIA", owner_->printMedia_.toStdString()},
        {"QUALITY", quality},
        {"SOURCE", owner_->printSource_.toStdString()},
        {"RESOLUTION", std::to_string(cs.dpi) + " DPI"},
        {"SCREEN", screenSummary(owner_->sp_)},
        {"GRAY GAMMA",
         QString::number(static_cast<double>(cs.grayGamma), 'f', 2)
             .toStdString()},
        {"CORRECTION", correction},
        {"ROUND", std::to_string(cs.roundIndex + 1)},
        {"SERIAL", cs.serial},
        // No ':' — the 5x7 mark font has no colon glyph and sanitizeLabel
        // would turn 14:05 into 14-05. Local, not UTC: the sheet is a
        // physical object handled in a room, and "is this the one I printed
        // after lunch" is the question it has to answer. The round JSON
        // keeps the UTC stamp for the machines.
        {"DATE", now.toString(QStringLiteral("yyyy-MM-dd")).toStdString()},
        {"TIME", now.toString(QStringLiteral("HH.mm")).toStdString()},
        {"OPERATOR", osUserName()},
    };
    // The three numbers the sheet has nowhere else to record and the engine
    // can never know: they come off a densitometer and out of a paper
    // wrapper.
    cs.writeIn = {"MEASURED DMAX", "MEASURED DMIN", "PAPER BATCH"};
    return cs;
}

QString CalibrationWindow::roundLine() const {
    QString s = QStringLiteral("Round %1 — printing ").arg(roundIndex_ + 1);
    if (startedUncorrected_ && profile_.rounds.empty())
        s += QStringLiteral("UNCORRECTED.");
    else if (roundIndex_ == 0)
        s += QStringLiteral("through the stored profile's correction.");
    else
        s += QStringLiteral("through the correction fitted from round%1 1–%2.")
                 .arg(roundIndex_ == 1 ? QString() : QStringLiteral("s"))
                 .arg(roundIndex_);
    if (!sheet_.serial.empty())
        s += QStringLiteral(" Serial %1.")
                 .arg(QString::fromStdString(sheet_.serial));
    return s;
}

QWidget* CalibrationWindow::buildPrintSheet() {
    auto* page = new QWidget;
    auto* lay = new QHBoxLayout(page);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(14);

    auto* left = new QVBoxLayout;
    roundLabel_ = new QLabel;
    roundLabel_->setWordWrap(true);
    roundLabel_->setStyleSheet(QStringLiteral(
        "font-family:'DIN Engschrift Std';font-size:15px;color:#e4e4e9;"));
    left->addWidget(roundLabel_);

    auto* printerLay = new QVBoxLayout;
    printOut_ = owner_->makePrintSettingsForm(
        PrintSettingsForm::Mode::Calibration, page);
    connect(printOut_, &PrintSettingsForm::changed, this,
            &CalibrationWindow::refreshBinding);
    printerLay->addWidget(printOut_);
    left->addWidget(section(QStringLiteral("PRINTER"), printerLay));

    printBtn_ = new QPushButton(QStringLiteral("Print Target Sheet"));
    connect(printBtn_, &QPushButton::clicked, this,
            &CalibrationWindow::printTargetSheet);
    left->addWidget(printBtn_);

    printedBtn_ = new QPushButton(
        QStringLiteral("The sheet has printed — continue →"));
    printedBtn_->setEnabled(false);
    connect(printedBtn_, &QPushButton::clicked, this, [this] {
        if (serialGateText_)
            serialGateText_->setText(
                QStringLiteral("Confirm the serial printed on your sheet reads "
                               "%1")
                    .arg(QString::fromStdString(sheet_.serial)));
        if (serialGate_) serialGate_->show();
        goTo(Match);
    });
    left->addWidget(printedBtn_);

    left->addWidget(hint(QStringLiteral(
        "One landscape page, sent 1:1 with print-scaling = none. The highlight "
        "cutoff is forced to 0 for a measurement round: it is a discontinuous "
        "floor applied AFTER the transfer, so it would crush exactly the "
        "highlights this sheet exists to measure. It is an OUTPUT of the fit, "
        "not an input.")));
    left->addStretch(1);

    auto* btns = new QHBoxLayout;
    auto* back = new QPushButton(QStringLiteral("Back"));
    connect(back, &QPushButton::clicked, this, [this] { goTo(Environment); });
    btns->addWidget(back);
    btns->addStretch(1);
    left->addLayout(btns);
    lay->addLayout(left, 0);

    sheetPreview_ = new QLabel;
    sheetPreview_->setAlignment(Qt::AlignCenter);
    sheetPreview_->setMinimumWidth(360);
    sheetPreview_->setStyleSheet(
        QStringLiteral("background:#161616;border:1px solid #333333;"));
    sheetPreview_->setText(QStringLiteral("The sheet appears here once it is "
                                         "rendered."));
    lay->addWidget(sheetPreview_, 1);
    return page;
}

void CalibrationWindow::printTargetSheet() {
    const tile::CalSheetSpec cs = sheetSpec();
    // Synchronous: one A4 sheet of flat patches is well under a second, and a
    // detached thread here would buy nothing but a race against the wizard's
    // own state.
    SheetRender r;
    try {
        r = renderSheetToPdf(cs, owner_->liveScreenParams(), currentLut(),
                             0.0f, sheetPdfPath());
    } catch (const std::exception& e) {
        say(QString::fromUtf8(e.what()));
        setStatusLight(statusPill_, StatusLight::Red,
                       QString::fromUtf8(e.what()));
        return;
    }
    sheet_ = r.lo;

    // The round this sheet will be measured into, recorded NOW: lutBefore is
    // the transfer it was actually printed through, and without it the round's
    // device coverages are unrecoverable and any later refit that drops a
    // round is silently wrong.
    pending_ = screen::CalRound{};
    pending_.index = roundIndex_;
    pending_.stamp = screen::isoUtcNow();
    pending_.serial = sheet_.serial;
    pending_.permutationSeed = sheet_.permutationSeed;
    pending_.mode =
        static_cast<screen::MatchMode>(modeBox_->currentData().toInt());
    pending_.display = display_;
    pending_.grayGamma = static_cast<double>(cs.grayGamma);
    pending_.lutBefore = currentLut();
    pending_.cutoffBefore = 0.0f;
    pending_.defaultSigma =
        pending_.mode == screen::MatchMode::AreaMix ? 0.02 : 4.0;

    if (sheetPreview_) {
        const QPixmap pm = QPixmap::fromImage(r.preview);
        sheetPreview_->setPixmap(pm.scaled(
            sheetPreview_->width() - 8, sheetPreview_->height() - 8,
            Qt::KeepAspectRatio, Qt::SmoothTransformation));
    }
    if (roundLabel_) roundLabel_->setText(roundLine());

    if (owner_->printQueue_.isEmpty()) {
        // No queue selected: the sheet is on disk and that is all this run can
        // honestly claim. Nothing is disabled and no dialog is raised, so the
        // self-test hook and a user without CUPS behave the same way.
        printed_ = false;
        if (printedBtn_) printedBtn_->setEnabled(true);
        say(QStringLiteral("Rendered %1 — no printer queue is selected, so "
                           "nothing was submitted.")
                .arg(sheetPdfPath()));
        return;
    }

    if (output_) output_->setBusy(true);
    if (printOut_) printOut_->setBusy(true);
    if (printBtn_) printBtn_->setEnabled(false);
    QString msg;
    const bool ok = owner_->submitPdf(sheetPdfPath(), 1, QString(), msg);
    if (output_) output_->setBusy(false);
    if (printOut_) printOut_->setBusy(false);
    if (printBtn_) printBtn_->setEnabled(true);
    if (!ok) {
        setStatusLight(statusPill_, StatusLight::Red, msg);
        return;
    }
    printed_ = true;
    if (printedBtn_) printedBtn_->setEnabled(true);
    setStatusLight(statusPill_, StatusLight::Green,
                   QStringLiteral("Round %1 submitted (%2). Serial %3.")
                       .arg(roundIndex_ + 1)
                       .arg(msg)
                       .arg(QString::fromStdString(sheet_.serial)));
}

void CalibrationWindow::printNextRound() {
    // Retained between rounds: the binding, the mode, the grid and ladder,
    // every prior raw round and the LUT in force. New each round: the serial,
    // the permutation and the matches.
    roundIndex_ = static_cast<int>(profile_.rounds.size());
    printed_ = false;
    inSecondPass_ = false;
    firstPass_.clear();
    if (printedBtn_) printedBtn_->setEnabled(false);
    if (roundLabel_) roundLabel_->setText(roundLine());
    goTo(PrintSheet);
}

// -------------------------------------------------------------- page 3 MATCH

QWidget* CalibrationWindow::buildMatch() {
    auto* page = new QWidget;
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);

    // The serial gate comes FIRST and covers the surface. Across four
    // near-identical printed rounds, matching against the wrong sheet is the
    // realistic failure and it silently poisons the composition — nothing
    // downstream can detect it, because a stale sheet is a perfectly
    // self-consistent measurement of the wrong transfer.
    serialGate_ = new QWidget;
    auto* gateLay = new QVBoxLayout(serialGate_);
    gateLay->addStretch(1);
    serialGateText_ = new QLabel;
    serialGateText_->setAlignment(Qt::AlignCenter);
    serialGateText_->setStyleSheet(QStringLiteral(
        "font-family:'DIN Engschrift Std';font-size:22px;color:#e4e4e9;"));
    gateLay->addWidget(serialGateText_);
    auto* gateRow = new QHBoxLayout;
    gateRow->addStretch(1);
    auto* yes = new QPushButton(QStringLiteral("Yes — that is my sheet"));
    connect(yes, &QPushButton::clicked, this,
            &CalibrationWindow::beginMatching);
    gateRow->addWidget(yes);
    auto* wrong = new QPushButton(QStringLiteral("Wrong sheet — reprint"));
    connect(wrong, &QPushButton::clicked, this, [this] {
        if (serialGate_) serialGate_->hide();
        goTo(PrintSheet);
    });
    gateRow->addWidget(wrong);
    gateRow->addStretch(1);
    gateLay->addLayout(gateRow);
    gateLay->addStretch(1);
    lay->addWidget(serialGate_, 1);

    sheetView_ = new CalSheetWidget;
    sheetView_->hide();
    connect(sheetView_, &CalSheetWidget::valueChanged, this,
            &CalibrationWindow::onValueChanged);
    connect(sheetView_, &CalSheetWidget::settleRequested, this,
            &CalibrationWindow::onSettle);
    connect(sheetView_, &CalSheetWidget::progressChanged, this,
            &CalibrationWindow::onProgress);
    connect(sheetView_, &CalSheetWidget::spreadChanged, this,
            &CalibrationWindow::onSpread);
    connect(sheetView_, &CalSheetWidget::patchMeasured, this,
            [this](const screen::PatchMeasurement&) { updateMatchBar(); });
    connect(sheetView_, &CalSheetWidget::skipToggled, this,
            [this](int, bool) { updateMatchBar(); });
    connect(sheetView_, &CalSheetWidget::escapePressed, this,
            [this] { updateMatchBar(); });
    connect(sheetView_, &CalSheetWidget::fullScreenRequested, this, [this] {
        if (isFullScreen())
            showNormal();
        else
            showFullScreen();
    });
    // Matching is not gated on this: a fractional display scale makes the
    // AreaMix dither inexact, and the honest response is to offer the solid-
    // grey path, not to refuse to measure.
    // The widget reports a given effective scale once (warnedDpr_), so this
    // cannot nag.
    connect(sheetView_, &CalSheetWidget::exactnessCompromised, this,
            [this](const QString& why) {
                setStatusLight(statusPill_, StatusLight::Amber, why);
                if (QMessageBox::question(
                        this, QStringLiteral("Display scaling"),
                        why + QStringLiteral(
                                  "\n\nSwitch this round to the solid-grey "
                                  "reference? It is exact at any scale, but it "
                                  "inherits the display model's error, which "
                                  "the dither does not."),
                        QMessageBox::Yes | QMessageBox::No) ==
                    QMessageBox::Yes) {
                    modeBox_->setCurrentIndex(1);
                    sheetView_->setMatchMode(screen::MatchMode::FlatGray);
                    pending_.mode = screen::MatchMode::FlatGray;
                    pending_.defaultSigma = 4.0;
                    sheetView_->setActive(sheet_.matchOrder().front());
                    sheetView_->randomizeActiveStart();
                }
            });
    lay->addWidget(sheetView_, 1);

    // The one strip of chrome beside the mat, kept dark: the window colour is
    // darker than the L*50 mat, so it cannot brighten the surround.
    auto* bar = new QWidget;
    bar->setStyleSheet(QStringLiteral("background:#1a1a1a;"));
    auto* barLay = new QHBoxLayout(bar);
    barLay->setContentsMargins(8, 4, 8, 4);
    matchBar_ = new QLabel;
    matchBar_->setStyleSheet(QStringLiteral(
        "font-family:'DIN Engschrift Std';font-size:13px;color:#8a8a8a;"));
    barLay->addWidget(matchBar_, 1);
    auto* back = new QPushButton(QStringLiteral("Back"));
    connect(back, &QPushButton::clicked, this, [this] { goTo(PrintSheet); });
    barLay->addWidget(back);
    secondPassBtn_ = new QPushButton(QStringLiteral("Second pass →"));
    secondPassBtn_->setEnabled(false);
    connect(secondPassBtn_, &QPushButton::clicked, this,
            &CalibrationWindow::beginSecondPass);
    barLay->addWidget(secondPassBtn_);
    computeBtn_ = new QPushButton(QStringLiteral("Compute Correction →"));
    computeBtn_->setEnabled(false);
    connect(computeBtn_, &QPushButton::clicked, this,
            &CalibrationWindow::computeCorrection);
    barLay->addWidget(computeBtn_);
    lay->addWidget(bar, 0);
    return page;
}

void CalibrationWindow::beginMatching() {
    if (sheet_.patches.empty()) {
        say(QStringLiteral("No sheet has been rendered yet."));
        goTo(PrintSheet);
        return;
    }
    if (serialGate_) serialGate_->hide();
    if (sheetView_) sheetView_->show();

    quickMode_ = quickCheck_ && quickCheck_->isChecked();
    secondPass_ = secondPassCheck_ && secondPassCheck_->isChecked();
    inSecondPass_ = false;
    firstPass_.clear();

    // setSheet resets every value, so only re-seed when the sheet on paper
    // actually changed: coming Back from Review must not destroy the matches.
    if (!sheetView_->hasSheet() ||
        sheetView_->sheet().serial != sheet_.serial) {
        sheetView_->setSheet(sheet_);
        sheetView_->setMatchMode(pending_.mode);
        sheetView_->setDisplay(display_);
        sheetView_->setTwoSettle(!quickMode_);
        // The wizard sequences the bracket, so the widget must not: one owner
        // for the flow, and the record is written the same way either way.
        sheetView_->setAutoSettleFlow(false);
        sheetView_->setFocusMode(true);
        // The proof band is a simultaneous-contrast contaminant while
        // matching; it is for the smoothness check on the printed sheet only.
        sheetView_->setProofVisible(false);
        const std::vector<int> order = sheet_.matchOrder();
        if (!order.empty()) {
            sheetView_->setActive(order.front());
            sheetView_->randomizeActiveStart();
        }
    }
    sheetView_->setFocus();
    goTo(Match);
    updateMatchBar();
}

void CalibrationWindow::onValueChanged(int, double, int) { updateMatchBar(); }

void CalibrationWindow::onSettle(int patch) {
    if (!sheetView_) return;
    // The widget has already recorded this settle. One settle in a two-settle
    // bracket means the descending half is still to come, so flip 8 dL* to the
    // far side; otherwise the cell is done and the next one starts from a
    // fresh randomized offset. Never seeded to the ideal value: a pre-seeded
    // control manufactures apparent convergence.
    if (sheetView_->twoSettle() && sheetView_->settleCount(patch) == 1) {
        sheetView_->flipActiveBracket();
        updateMatchBar();
        return;
    }
    const std::vector<int> order = sheet_.matchOrder();
    const int need = sheetView_->settlesRequired();
    int at = -1;
    for (size_t i = 0; i < order.size(); ++i)
        if (order[i] == patch) at = static_cast<int>(i);
    const int n = static_cast<int>(order.size());
    for (int k = 1; k <= n; ++k) {
        const int cand = order[static_cast<size_t>((at + k + n) % n)];
        if (sheetView_->skipped(cand)) continue;
        if (sheetView_->settleCount(cand) >= need) continue;
        sheetView_->setActive(cand);
        sheetView_->randomizeActiveStart();
        break;
    }
    updateMatchBar();
}

void CalibrationWindow::onProgress(int done, int total) {
    if (progressLabel_)
        progressLabel_->setText(
            QStringLiteral("%1 / %2").arg(done).arg(total));
    updateMatchBar();
}

void CalibrationWindow::onSpread(int patch, double spreadLstar) {
    // Above 8 dL* the two settles disagree by more than ordinary human
    // performance, so the cell is worth redoing on the spot rather than
    // discovering it on the review page.
    if (spreadLstar > 8.0 && sheetView_ && patch == sheetView_->active())
        say(QStringLiteral("This cell's two settles disagree by %1 dL*. "
                           "Backspace re-matches it from scratch.")
                .arg(num(spreadLstar, 1)));
    updateMatchBar();
}

bool CalibrationWindow::matchIsSufficient() const {
    if (!sheetView_ || sheet_.patches.empty()) return false;
    const int need = sheetView_->settlesRequired();
    const int w = sheet_.whiteIndex(), b = sheet_.blackIndex();
    if (w < 0 || b < 0) return false;
    // The two endpoints are what give every other measurement meaning (they
    // are what the round is normalized to), so they are not skippable and not
    // optional.
    if (sheetView_->settleCount(w) < need || sheetView_->settleCount(b) < need)
        return false;
    int interior = 0;
    for (const tile::CalPatch& p : sheet_.patches) {
        if (p.index == w || p.index == b) continue;
        if (sheetView_->skipped(p.index)) continue;
        if (sheetView_->settleCount(p.index) >= need) ++interior;
    }
    return interior >= 3;
}

void CalibrationWindow::updateMatchBar() {
    if (!matchBar_ || !sheetView_ || sheet_.patches.empty()) return;
    const int a = sheetView_->active();
    QString cell;
    if (a >= 0 && a < static_cast<int>(sheet_.patches.size()))
        cell =
            QString::fromStdString(sheet_.patches[static_cast<size_t>(a)].label);
    const double sp = a >= 0 ? sheetView_->spreadLstar(a) : 0.0;
    QString s = QStringLiteral("%1   %2 / %3")
                    .arg(cell)
                    .arg(sheetView_->completedCount())
                    .arg(sheet_.patches.size());
    if (std::isfinite(sp))
        s += QStringLiteral("   spread %1 dL*").arg(num(sp, 1));
    s += QStringLiteral("   serial %1")
             .arg(QString::fromStdString(sheet_.serial));
    if (inSecondPass_) s += QStringLiteral("   SECOND PASS");
    const bool wide = std::isfinite(sp) && sp > 8.0;
    matchBar_->setStyleSheet(
        wide ? QStringLiteral("font-family:'DIN Engschrift Std';"
                              "font-size:13px;color:#f5811f;")
             : QStringLiteral("font-family:'DIN Engschrift Std';"
                              "font-size:13px;color:#8a8a8a;"));
    if (wide)
        s += QStringLiteral("   — the two settles disagree; press Backspace to "
                            "redo this cell");
    matchBar_->setText(s);

    const bool ready = matchIsSufficient();
    if (computeBtn_) computeBtn_->setEnabled(ready);
    if (secondPassBtn_)
        secondPassBtn_->setEnabled(ready && secondPass_ && !inSecondPass_);
}

void CalibrationWindow::beginSecondPass() {
    if (!sheetView_ || sheet_.patches.empty()) return;
    // The record the second pass may replace is kept whole here, and the cell
    // it revisits is only cleared at the moment the observer arrives at it —
    // so abandoning the pass half way costs nothing (computeCorrection folds
    // the surviving first-pass records back in).
    firstPass_ = sheetView_->measurements();
    inSecondPass_ = true;
    const std::vector<int> order = sheet_.matchOrder();
    if (!order.empty()) {
        sheetView_->resetPatch(order.front());
        sheetView_->setActive(order.front());
        sheetView_->randomizeActiveStart();
    }
    sheetView_->setFocus();
    say(QStringLiteral("Second pass: the same cells again, in the context they "
                       "have now converged into. Each revisit is a nudge."));
    updateMatchBar();
}

// ------------------------------------------------------------- the fit

void CalibrationWindow::refit() {
    // The raw rounds are the source of truth and the LUT is a cache:
    // rederive() re-fits P from EVERY retained round at once, each re-anchored
    // to the device coverage it was actually printed at. That is what makes
    // "drop the round I measured badly" exact rather than an approximation.
    try {
        profile_.rederive();
        fit_ = profile_.transfer;
        fitOk_ = fit_.lut.size() == screen::kTransferSize;
        fitError_.clear();
        if (!fitOk_)
            fitError_ = QStringLiteral("this profile has no retained "
                                       "measurement rounds");
    } catch (const std::exception& e) {
        fitOk_ = false;
        fitError_ = QString::fromUtf8(e.what());
        fit_ = screen::TransferFit{};
    }
}

void CalibrationWindow::computeCorrection() {
    if (!sheetView_) return;
    std::vector<screen::PatchMeasurement> pm = sheetView_->measurements();
    // A second pass abandoned part way leaves cells cleared but not re-settled.
    // Their first-pass record is still the best measurement of that cell, so
    // fold it back in rather than dropping a patch the observer did match.
    if (inSecondPass_ && firstPass_.size() == pm.size())
        for (size_t i = 0; i < pm.size(); ++i)
            if (sheetView_->settleCount(static_cast<int>(i)) == 0 &&
                !pm[i].skipped)
                pm[i] = firstPass_[i];
    pending_.patches = pm;
    pending_.index = roundIndex_;
    pending_.retained = true;
    if (pending_.lutBefore.size() != screen::kTransferSize)
        pending_.lutBefore = screen::identityTransfer();

    // Recomputing after a re-match REPLACES this round rather than appending a
    // second copy of the same sheet.
    if (roundIndex_ < static_cast<int>(profile_.rounds.size()))
        profile_.rounds[static_cast<size_t>(roundIndex_)] = pending_;
    else
        profile_.rounds.push_back(pending_);
    if (profile_.ladder.empty()) profile_.ladder = ladder_;
    profile_.cols = gridCols_;
    profile_.rows = gridRows_;
    profile_.mode = pending_.mode;

    refit();
    if (!fitOk_) {
        setStatusLight(statusPill_, StatusLight::Red, fitError_);
        QMessageBox::warning(this, QStringLiteral("Calibration"), fitError_);
        return;
    }
    goTo(Review);
}

// ------------------------------------------------------------ page 4 REVIEW

QWidget* CalibrationWindow::buildReview() {
    auto* page = new QWidget;
    auto* lay = new QHBoxLayout(page);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(14);

    plot_ = new ResponsePlot;
    lay->addWidget(plot_, 1);

    auto* right = new QVBoxLayout;
    right->setSpacing(6);
    verdictPill_ = new QLabel;
    verdictPill_->setWordWrap(true);
    right->addWidget(verdictPill_);

    qualityTable_ = new QLabel;
    qualityTable_->setStyleSheet(QStringLiteral(
        "font-family:'DIN Engschrift Std';font-size:12px;color:#cfcfd4;"));
    auto* qLay = new QVBoxLayout;
    qLay->addWidget(qualityTable_);
    right->addWidget(section(QStringLiteral("MEASUREMENT"), qLay));

    limitsLabel_ = hint(QString());
    auto* lLay = new QVBoxLayout;
    lLay->addWidget(limitsLabel_);
    right->addWidget(section(QStringLiteral("HONEST LIMITS"), lLay));

    // Revealed HERE for the first time. If the observer could see which cells
    // repeat they would match them identically and the repeatability figure
    // would be a tautology.
    duplicateLabel_ = hint(QString());
    outlierLabel_ = hint(QString());
    auto* dLay = new QVBoxLayout;
    dLay->addWidget(duplicateLabel_);
    dLay->addWidget(outlierLabel_);
    right->addWidget(section(QStringLiteral("REPEATABILITY"), dLay));
    right->addStretch(1);

    auto* btns = new QVBoxLayout;
    rematchBtn_ = new QPushButton(QStringLiteral("Re-match Outliers…"));
    connect(rematchBtn_, &QPushButton::clicked, this,
            &CalibrationWindow::rematchOutliers);
    btns->addWidget(rematchBtn_);
    dropOldestBtn_ = new QPushButton(QStringLiteral("Drop Oldest Round"));
    connect(dropOldestBtn_, &QPushButton::clicked, this,
            &CalibrationWindow::dropOldestRound);
    btns->addWidget(dropOldestBtn_);
    discardBtn_ = new QPushButton(QStringLiteral("Discard This Round"));
    connect(discardBtn_, &QPushButton::clicked, this,
            &CalibrationWindow::discardRound);
    btns->addWidget(discardBtn_);
    nextRoundBtn_ = new QPushButton(QStringLiteral("Print Next Round →"));
    connect(nextRoundBtn_, &QPushButton::clicked, this,
            &CalibrationWindow::printNextRound);
    btns->addWidget(nextRoundBtn_);
    acceptBtn_ = new QPushButton(QStringLiteral("Accept & Save →"));
    connect(acceptBtn_, &QPushButton::clicked, this,
            [this] { goTo(Decide); });
    btns->addWidget(acceptBtn_);
    auto* backToMatch = new QPushButton(QStringLiteral("Back to matching"));
    connect(backToMatch, &QPushButton::clicked, this,
            [this] { beginMatching(); });
    btns->addWidget(backToMatch);
    right->addLayout(btns);
    lay->addLayout(right, 0);
    return page;
}

void CalibrationWindow::refreshReview() {
    if (!verdictPill_) return;
    if (!fitOk_) {
        setStatusLight(verdictPill_, StatusLight::Red, fitError_);
        return;
    }
    const screen::RoundQuality& q = fit_.quality;

    // The verdict names the FIGURE that decided it, never just a word: "REDO"
    // with no number is an instruction the user cannot act on.
    StatusLight light = StatusLight::Green;
    QString why = QStringLiteral("settles agree to %1 dL*")
                      .arg(num(q.sigmaLstar, 1));
    if (q.verdict == "USABLE") light = StatusLight::Amber;
    if (q.verdict == "REDO") light = StatusLight::Red;
    if (!q.notes.empty()) why = QString::fromStdString(q.notes.front());
    setStatusLight(verdictPill_, light,
                   QStringLiteral("%1 — %2")
                       .arg(QString::fromStdString(q.verdict))
                       .arg(why));

    const double resid = profile_.lastRetainedRound()
                             ? screen::roundResidual(*profile_.lastRetainedRound())
                             : 0.0;
    QStringList t;
    t << QStringLiteral("observer sigma        %1 dL*").arg(num(q.sigmaLstar, 2));
    t << QStringLiteral("duplicate spread      %1 dL*")
             .arg(num(q.duplicateLstar, 2));
    t << QStringLiteral("paper-white spread    %1 dL*")
             .arg(num(q.whiteUniformityLstar, 2));
    t << QStringLiteral("endpoints             %1 -> %2  (span %3)")
             .arg(num(q.whiteMatch, 3))
             .arg(num(q.blackMatch, 3))
             .arg(num(q.endpointSpan, 3));
    t << QStringLiteral("inversions            %1").arg(q.inversions);
    t << QStringLiteral("max correction        %1 coverage")
             .arg(num(fit_.maxCorrection, 3));
    t << QStringLiteral("residual before       RMS %1  max %2")
             .arg(num(q.residualRms, 3))
             .arg(num(q.residualMax, 3));
    t << QStringLiteral("residual this round   %1").arg(num(resid, 3));
    t << QStringLiteral("patches used/skipped  %1 / %2")
             .arg(fit_.patchesUsed)
             .arg(fit_.patchesSkipped);
    t << QStringLiteral("rounds pooled         %1").arg(fit_.roundsUsed);
    if (q.whiteClipped)
        t << QStringLiteral("WARNING paper white pinned at the light limit");
    if (q.blackFloored)
        t << QStringLiteral("WARNING solid black pinned at the dark limit");
    qualityTable_->setText(t.join(QStringLiteral("\n")));

    // The smallest nominal coverage whose commanded device coverage reaches a
    // target — the honest way to state both limits below, since what the user
    // dials is nominal and what the printer does is device.
    const auto nominalReaching = [this](double target) {
        for (int k = 0; k < screen::kTransferSize; ++k)
            if (static_cast<double>(fit_.lut[static_cast<size_t>(k)]) >= target)
                return k / 255.0;
        return 1.0;
    };
    QStringList lim;
    if (fit_.shadowPlateau < 0.999)
        lim << QStringLiteral(
                   "Tones above nominal %1 print identically: the printer "
                   "saturates at device coverage %2 and cannot go darker.")
                   .arg(num(nominalReaching(fit_.shadowPlateau), 2))
                   .arg(num(fit_.shadowPlateau, 2));
    lim << QStringLiteral(
        "Correction below 3 PCT coverage is not reliably measurable by eye — "
        "use the min-dot ladder for the highlight cutoff.");
    if (fit_.recommendedCutoff > 0.0)
        lim << QStringLiteral(
                   "With a cutoff of %1, nominal coverages below %2 will print "
                   "blank.")
                   .arg(num(fit_.recommendedCutoff, 3))
                   .arg(num(nominalReaching(fit_.recommendedCutoff), 3));
    lim << QStringLiteral(
        "Only about 184 of the 256 LUT bins are ever addressed at gamma 2.2, "
        "and coverages above 0.99 are unreachable through the 8-bit plane.");
    if (owner_->sp_.type == screen::ScreenType::ClusteredDot &&
        fit_.maxCorrection > 0.15)
        lim << QStringLiteral(
            "Clustered-dot delivers roughly 33 distinct ink levels per cell at "
            "600 dpi / 106 lpi. A correction this large may contour on real "
            "artwork even though these flat patches measure cleanly.");
    limitsLabel_->setText(lim.join(QStringLiteral("\n\n")));

    // Duplicates, revealed as pairs.
    QStringList dup;
    if (const screen::CalRound* r = profile_.lastRetainedRound()) {
        for (const screen::PatchMeasurement& m : r->patches) {
            if (m.duplicateOf < 0) continue;
            const screen::PatchMeasurement* o = nullptr;
            for (const screen::PatchMeasurement& c : r->patches)
                if (c.index == m.duplicateOf) o = &c;
            if (!o) continue;
            const double a = 0.5 * (m.matchAsc + m.matchDesc);
            const double b = 0.5 * (o->matchAsc + o->matchDesc);
            dup << QStringLiteral("coverage %1: %2 vs %3  (difference %4)")
                       .arg(num(m.coverage, 3))
                       .arg(num(a, 3))
                       .arg(num(b, 3))
                       .arg(num(std::fabs(a - b), 3));
        }
    }
    duplicateLabel_->setText(
        dup.isEmpty()
            ? QStringLiteral("No hidden duplicates in this round.")
            : QStringLiteral("Hidden duplicate cells (unmarked until now):\n") +
                  dup.join(QStringLiteral("\n")));

    QStringList out;
    for (int i : q.outliers) {
        QString cell;
        for (const tile::CalPatch& p : sheet_.patches)
            if (p.index == i) cell = QString::fromStdString(p.label);
        out << (cell.isEmpty() ? QString::number(i) : cell);
    }
    outlierLabel_->setText(
        out.isEmpty() ? QStringLiteral("No cell disagrees with the fitted "
                                       "curve by more than 0.02.")
                      : QStringLiteral("Cells the fit had to move: %1. "
                                       "Re-match them without reprinting.")
                            .arg(out.join(QStringLiteral(", "))));
    if (rematchBtn_) rematchBtn_->setEnabled(!q.outliers.empty());
    if (dropOldestBtn_)
        dropOldestBtn_->setEnabled(profile_.retainedRoundCount() > 1);

    // The plot: every retained round's own observations, re-anchored to the
    // device coverage each was printed at, plus the round before this one so
    // convergence is visible.
    std::vector<screen::RoundSamples> rs;
    for (const screen::CalRound& r : profile_.rounds) {
        if (!r.retained) continue;
        try {
            rs.push_back(screen::normalizeRound(r, 1.0, screen::FitOptions{}));
        } catch (const std::exception&) {
            // A round the fit itself rejected has nothing to plot.
        }
    }
    if (plot_) plot_->setData(fit_, rs);

    // Stop rule: converged means the verdict is GOOD and the round's own
    // residual has fallen inside the propagated measurement noise. Then
    // accepting is the default; otherwise printing another sheet is.
    const double sigmaCoverage =
        q.endpointSpan > 1e-9 ? q.sigmaLstar / 100.0 : 0.02;
    const bool converged = q.verdict == "GOOD" &&
                           resid <= std::max(0.015, 2.0 * sigmaCoverage);
    if (converged) {
        acceptBtn_->setDefault(true);
        acceptBtn_->setFocus();
        say(QStringLiteral("Converged: this sheet already prints within the "
                           "measurement's own noise. Another round cannot "
                           "improve it."));
    } else {
        nextRoundBtn_->setDefault(true);
        nextRoundBtn_->setFocus();
        say(QStringLiteral("Print the next round to refine this: it prints "
                           "through the correction just fitted, so it is a "
                           "validation sheet as well as a measurement."));
    }
}

void CalibrationWindow::rematchOutliers() {
    if (!sheetView_ || !fitOk_) return;
    const std::vector<int>& o = fit_.quality.outliers;
    if (o.empty()) return;
    for (int i : o) sheetView_->resetPatch(i);
    sheetView_->setActive(o.front());
    sheetView_->randomizeActiveStart();
    if (serialGate_) serialGate_->hide();
    sheetView_->show();
    sheetView_->setFocus();
    goTo(Match);
    say(QStringLiteral("Re-matching %1 cell(s) on the sheet you already have. "
                       "Compute again when they are done — the fit recomputes "
                       "with no reprint.")
            .arg(o.size()));
    updateMatchBar();
}

void CalibrationWindow::discardRound() {
    // Re-derives instantly with no reprint: the round is simply removed from
    // the dataset the fit pools.
    if (roundIndex_ < static_cast<int>(profile_.rounds.size()))
        profile_.rounds.erase(profile_.rounds.begin() + roundIndex_);
    refit();
    if (profile_.rounds.empty()) {
        say(QStringLiteral("Round discarded. Nothing is measured; print a "
                           "sheet to start again."));
        goTo(PrintSheet);
        return;
    }
    roundIndex_ = static_cast<int>(profile_.rounds.size());
    say(QStringLiteral("Round discarded; the correction is re-derived from the "
                       "remaining %1 round(s).")
            .arg(profile_.retainedRoundCount()));
    goTo(Review);
}

void CalibrationWindow::dropOldestRound() {
    // Exact, not an approximation, because every round carries its own
    // lutBefore: the oldest round's samples can be removed from the pool
    // without disturbing the anchoring of any other round.
    for (screen::CalRound& r : profile_.rounds)
        if (r.retained) {
            r.retained = false;
            break;
        }
    // An approval is a claim about a specific table. Dropping a round changes
    // the table, so the claim no longer describes anything.
    profile_.approved = false;
    refit();
    if (!fitOk_) {
        setStatusLight(statusPill_, StatusLight::Red, fitError_);
        return;
    }
    say(QStringLiteral("Oldest round dropped; re-derived from %1 round(s).")
            .arg(profile_.retainedRoundCount()));
    refreshReview();
}

// ------------------------------------------------------------ page 5 DECIDE

QWidget* CalibrationWindow::buildDecide() {
    auto* page = new QWidget;
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(0, 0, 0, 0);

    auto* nameLay = new QFormLayout;
    nameEdit_ = new QLineEdit;
    nameLay->addRow(QStringLiteral("Profile name"), nameEdit_);
    lay->addWidget(section(QStringLiteral("PROFILE"), nameLay));

    bindTable_ = new QLabel;
    bindTable_->setStyleSheet(QStringLiteral(
        "font-family:'DIN Engschrift Std';font-size:12px;color:#cfcfd4;"));
    auto* bLay = new QVBoxLayout;
    bLay->addWidget(bindTable_);
    bLay->addWidget(hint(QStringLiteral(
        "Exactly what the profile is keyed on. Change any of these and the "
        "correction stops applying, on purpose: dot gain is a perimeter effect "
        "and does not transfer.")));
    lay->addWidget(section(QStringLiteral("BINDING"), bLay));

    auto* optLay = new QVBoxLayout;
    autoApplyCheck_ = new QCheckBox(QStringLiteral(
        "Use this profile automatically when these print settings are "
        "selected."));
    autoApplyCheck_->setChecked(true);
    optLay->addWidget(autoApplyCheck_);
    cutoffCheck_ = new QCheckBox;
    optLay->addWidget(cutoffCheck_);
    optLay->addWidget(hint(QStringLiteral(
        "Only APPROVED profiles are ever applied automatically, so leaving the "
        "first box unticked saves the measurements without letting them touch "
        "artwork on the next launch. Deleting the file is always safe: no "
        "profile means the identity transfer, which is exactly the behaviour "
        "before this printer was calibrated.")));
    lay->addWidget(section(QStringLiteral("APPLY"), optLay));
    lay->addStretch(1);

    auto* btns = new QHBoxLayout;
    saveApplyBtn_ = new QPushButton(QStringLiteral("Save & Apply"));
    connect(saveApplyBtn_, &QPushButton::clicked, this,
            &CalibrationWindow::acceptAndSave);
    btns->addWidget(saveApplyBtn_);
    auto* saveAs = new QPushButton(QStringLiteral("Save As…"));
    connect(saveAs, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getSaveFileName(
            this, QStringLiteral("Save Printer Profile"),
            QString::fromStdString(screen::userProfileDir()) +
                QStringLiteral("/") +
                QString::fromStdString(screen::profileSlug(profile_.binding)),
            QStringLiteral("Laser Raster Engine printer profiles (*.json)"));
        if (!path.isEmpty()) {
            foundPath_ = path;
            acceptAndSave();
        }
    });
    btns->addWidget(saveAs);
    auto* proof = new QPushButton(QStringLiteral("Print Proof Sheet"));
    proof->setToolTip(QStringLiteral(
        "One more sheet through the accepted correction WITH the recommended "
        "highlight cutoff — the combination real artwork will print through, "
        "which a measurement round deliberately never uses."));
    connect(proof, &QPushButton::clicked, this, [this] {
        if (!fitOk_) return;
        tile::CalSheetSpec cs = sheetSpec();
        cs.corrected = true;
        try {
            const SheetRender r = renderSheetToPdf(
                cs, owner_->liveScreenParams(), fit_.lut,
                cutoffCheck_->isChecked()
                    ? static_cast<float>(fit_.recommendedCutoff)
                    : 0.0f,
                proofPdfPath());
            (void)r;
        } catch (const std::exception& e) {
            setStatusLight(statusPill_, StatusLight::Red,
                           QString::fromUtf8(e.what()));
            return;
        }
        if (owner_->printQueue_.isEmpty()) {
            say(QStringLiteral("Proof sheet written to %1 — no printer queue "
                               "is selected.")
                    .arg(proofPdfPath()));
            return;
        }
        QString msg;
        if (owner_->submitPdf(proofPdfPath(), 1, QString(), msg))
            setStatusLight(statusPill_, StatusLight::Green,
                           QStringLiteral("Proof sheet submitted (%1).")
                               .arg(msg));
        else
            setStatusLight(statusPill_, StatusLight::Red, msg);
    });
    btns->addWidget(proof);
    auto* revert = new QPushButton(QStringLiteral("Revert to Previous"));
    connect(revert, &QPushButton::clicked, this,
            &CalibrationWindow::revertToPrevious);
    btns->addWidget(revert);
    auto* reset = new QPushButton(QStringLiteral("Reset to Linear"));
    connect(reset, &QPushButton::clicked, this,
            &CalibrationWindow::resetToUncorrected);
    btns->addWidget(reset);
    btns->addStretch(1);
    auto* cancel = new QPushButton(QStringLiteral("Cancel"));
    connect(cancel, &QPushButton::clicked, this, [this] { goTo(Review); });
    btns->addWidget(cancel);
    lay->addLayout(btns);
    return page;
}

void CalibrationWindow::refreshDecide() {
    if (!nameEdit_ || !bindTable_ || !cutoffCheck_) return;
    if (nameEdit_->text().isEmpty()) {
        std::string n = profile_.name.empty()
                            ? screen::profileSlug(profile_.binding)
                            : profile_.name;
        if (n.size() > 5 && n.compare(n.size() - 5, 5, ".json") == 0)
            n.resize(n.size() - 5);
        nameEdit_->setText(QString::fromStdString(n));
    }
    const screen::ProfileBinding& b = profile_.binding;
    QStringList t;
    t << QStringLiteral("queue        %1").arg(QString::fromStdString(b.queue));
    t << QStringLiteral("media        %1")
             .arg(QString::fromStdString(b.mediaType));
    t << QStringLiteral("quality      %1")
             .arg(QString::fromStdString(b.quality));
    t << QStringLiteral("source       %1")
             .arg(QString::fromStdString(b.source));
    t << QStringLiteral("resolution   %1 dpi").arg(b.dpi);
    t << QStringLiteral("screen       %1, dot %2 px")
             .arg(QString::fromUtf8(screen::screenTypeName(b.screen)))
             .arg(b.dotSize);
    if (b.screen == screen::ScreenType::ClusteredDot)
        t << QStringLiteral("ruling       %1 lpi at %2°")
                 .arg(num(b.lpi, 1))
                 .arg(num(b.angleDeg, 1));
    t << QStringLiteral("(recorded)   paper %1 x %2 mm, margin %3 mm, gamma %4")
             .arg(num(b.paperW, 1))
             .arg(num(b.paperH, 1))
             .arg(num(b.hardwareMargin, 2))
             .arg(num(b.grayGamma, 2));
    bindTable_->setText(t.join(QStringLiteral("\n")));

    const bool haveCutoff = fitOk_ && fit_.recommendedCutoff > 0.0;
    cutoffCheck_->setEnabled(haveCutoff);
    cutoffCheck_->setText(
        haveCutoff
            ? QStringLiteral("Also set the highlight cutoff to %1 (the "
                             "measured ink onset).")
                  .arg(num(fit_.recommendedCutoff, 3))
            : QStringLiteral("No highlight cutoff is recommended: ink onset "
                             "was not detected."));
    if (!haveCutoff) cutoffCheck_->setChecked(false);
    if (saveApplyBtn_) saveApplyBtn_->setEnabled(fitOk_);
}

void CalibrationWindow::acceptAndSave() {
    if (!fitOk_) {
        setStatusLight(statusPill_, StatusLight::Red, fitError_);
        return;
    }
    QString dest = foundPath_;
    if (dest.isEmpty())
        dest = QString::fromStdString(screen::userProfileDir()) +
               QStringLiteral("/") +
               QString::fromStdString(screen::profileSlug(profile_.binding));

    // Rotate the LUT the file currently holds into lutPrevious, so "Revert to
    // Previous" is one click and needs no reprint. Read it off disk rather than
    // remembering it: what the user last APPROVED is what is in the file, which
    // is not necessarily what this session started from.
    try {
        const screen::PrinterProfile old =
            screen::loadProfile(dest.toStdString());
        if (old.approved && old.transfer.lut.size() == screen::kTransferSize)
            profile_.lutPrevious = old.transfer.lut;
    } catch (const std::exception&) {
        // No previous file, or an unreadable one: nothing to rotate.
    }

    profile_.name = nameEdit_->text().trimmed().toStdString();
    profile_.updated = screen::isoUtcNow();
    if (profile_.created.empty()) profile_.created = profile_.updated;
    // Approval is what auto-application is gated on, so it IS the checkbox.
    profile_.approved = autoApplyCheck_->isChecked();
    profile_.approvedRound = profile_.retainedRoundCount();

    try {
        screen::saveProfile(profile_, dest.toStdString());
    } catch (const std::exception& e) {
        QMessageBox::warning(this, QStringLiteral("Printer profile"),
                             QString::fromUtf8(e.what()));
        return;
    }
    foundPath_ = dest;

    if (profile_.approved) {
        // The binding row: which file answers for this printer/paper/screen.
        QSettings().setValue(
            QStringLiteral("cal/bindings/") +
                QString::fromStdString(screen::profileSlug(profile_.binding)),
            dest);
    }

    const float cutoff = cutoffCheck_->isChecked()
                             ? static_cast<float>(fit_.recommendedCutoff)
                             : 0.0f;
    if (cutoffCheck_->isChecked()) {
        // The cutoff is a SCREEN parameter, not part of the transfer, so the
        // user's own field has to move with it or the two would disagree.
        owner_->sp_.highlightCutoff = cutoff;
        owner_->specChanged();
        owner_->rebuildControls();
    }
    emit transferApplied(fit_.lut, cutoff, dest);
    close();
}

void CalibrationWindow::revertToPrevious() {
    if (profile_.lutPrevious.size() != screen::kTransferSize) {
        say(QStringLiteral("This profile has no previous transfer to revert "
                           "to."));
        return;
    }
    // A straight swap in memory. The rounds are untouched, so the next
    // rederive() would overwrite this — which is why it is an escape hatch on
    // the way out, not a step in the loop.
    std::swap(profile_.transfer.lut, profile_.lutPrevious);
    fit_.lut = profile_.transfer.lut;
    emit transferApplied(profile_.transfer.lut, 0.0f, foundPath_);
    say(QStringLiteral("Reverted to the previously approved transfer."));
}

void CalibrationWindow::resetToUncorrected() {
    // Clears without touching disk: the file, and every raw round in it, is
    // still there to be re-applied or re-derived.
    emit transferCleared();
    say(QStringLiteral("Printing uncorrected. Nothing was written to disk — "
                       "the profile on disk is unchanged."));
    goTo(Setup);
}

} // namespace grain
