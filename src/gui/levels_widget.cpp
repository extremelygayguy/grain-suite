#include "gui/levels_widget.h"

#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSpinBox>
#include <QTabBar>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace grain {

namespace {
constexpr int kHistHeight = 130;
constexpr int kHandleZone = 14; // px around handles accepting clicks

const QColor kChannelColor[4] = {QColor(200, 200, 205), QColor(235, 90, 80),
                                 QColor(110, 210, 110), QColor(110, 140, 245)};

void drawHistogram(QPainter& p, const QRect& r, const std::vector<float>& h,
                   const QColor& color, bool fill) {
    if (h.empty()) return;
    QPainterPath path;
    path.moveTo(r.left(), r.bottom());
    int n = static_cast<int>(h.size());
    for (int i = 0; i < n; ++i) {
        double x = r.left() + (static_cast<double>(i) + 0.5) / n * r.width();
        double y = r.bottom() - h[static_cast<size_t>(i)] * (r.height() - 6);
        path.lineTo(x, y);
    }
    path.lineTo(r.right(), r.bottom());
    if (fill) {
        QColor fc = color;
        fc.setAlpha(70);
        p.fillPath(path, fc);
    }
    QPen pen(color, 1.0);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);
    p.drawPath(path);
}
} // namespace

LevelsWidget::LevelsWidget(QWidget* parent) : QWidget(parent) {
    tabs_ = new QTabBar;
    tabs_->setDocumentMode(true);
    tabs_->setExpanding(false);
    for (const char* n : {"RGB", "Red", "Green", "Blue"})
        tabs_->addTab(QString::fromUtf8(n));
    connect(tabs_, &QTabBar::currentChanged, this, [this](int i) {
        gesture_.cancel();
        channel_ = i;
        syncSpins();
        update();
    });

    outB_ = new QSpinBox;
    outB_->setRange(0, 255);
    outW_ = new QSpinBox;
    outW_->setRange(0, 255);
    outW_->setValue(255);
    inB_ = new QSpinBox;
    inB_->setRange(0, 255);
    mid_ = new QDoubleSpinBox;
    mid_->setRange(0.10, 5.00);
    mid_->setDecimals(2);
    mid_->setSingleStep(0.05);
    mid_->setValue(1.0);
    inW_ = new QSpinBox;
    inW_->setRange(0, 255);
    inW_->setValue(255);
    for (QWidget* w : std::initializer_list<QWidget*>{outB_, outW_, inB_, mid_, inW_})
        w->setMaximumWidth(64);
    // Commit on Enter/focus-out/arrow, not per keystroke: a paired-bound
    // clamp re-syncs the spin, which would otherwise fight the typing.
    for (QAbstractSpinBox* s : std::initializer_list<QAbstractSpinBox*>{
             outB_, outW_, inB_, mid_, inW_})
        s->setKeyboardTracking(false);
    connect(outB_, &QSpinBox::valueChanged, this, [this](int v) {
        spinEdited(LevelsField::OutBlack, v / 255.0);
    });
    connect(outW_, &QSpinBox::valueChanged, this, [this](int v) {
        spinEdited(LevelsField::OutWhite, v / 255.0);
    });
    connect(inB_, &QSpinBox::valueChanged, this, [this](int v) {
        spinEdited(LevelsField::InBlack, v / 255.0);
    });
    connect(mid_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        spinEdited(LevelsField::Gamma, v);
    });
    connect(inW_, &QSpinBox::valueChanged, this, [this](int v) {
        spinEdited(LevelsField::InWhite, v / 255.0);
    });

    auto* top = new QHBoxLayout;
    top->addWidget(outB_);
    top->addStretch(1);
    top->addWidget(outW_);
    auto* bottom = new QHBoxLayout;
    bottom->addWidget(inB_);
    bottom->addStretch(1);
    bottom->addWidget(mid_);
    bottom->addStretch(1);
    bottom->addWidget(inW_);

    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(2, 2, 2, 2);
    lay->addWidget(tabs_);
    lay->addLayout(top);
    lay->addSpacing(kHistHeight + 2 * kHandleZone);
    lay->addLayout(bottom);
    // A compact floor, not a comfortable width: this widget sits in a
    // resizable side column, and a large minimum would hold the whole column
    // wider than the splitter allows — clipping every field above it. It
    // grows to fill whatever width the column actually has.
    setMinimumWidth(150);
}

void LevelsWidget::setHistograms(const std::array<std::vector<float>, 4>& hist) {
    hist_ = hist;
    update();
}

void LevelsWidget::setValues(int channel, const Values& v) {
    vals_[channel] = sanitizeLevels(v);
    if (channel == channel_) syncSpins();
    update();
}

void LevelsWidget::setMonochrome() {
    while (tabs_->count() > 1) tabs_->removeTab(tabs_->count() - 1);
    tabs_->setTabText(0, QStringLiteral("Gray"));
    channel_ = 0;
    update();
}

void LevelsWidget::resetAll() {
    for (Values& v : vals_) v = Values{};
    syncSpins();
    update();
}

QRect LevelsWidget::histRect() const {
    int top = tabs_->geometry().bottom() + outB_->height() + kHandleZone + 6;
    return QRect(10, top, width() - 20, kHistHeight);
}

void LevelsWidget::syncSpins() {
    syncing_ = true;
    const Values& v = vals_[channel_];
    inB_->setValue(static_cast<int>(std::lround(v.inBlack * 255)));
    inW_->setValue(static_cast<int>(std::lround(v.inWhite * 255)));
    mid_->setValue(v.gamma);
    outB_->setValue(static_cast<int>(std::lround(v.outBlack * 255)));
    outW_->setValue(static_cast<int>(std::lround(v.outWhite * 255)));
    syncing_ = false;
}

void LevelsWidget::spinEdited(LevelsField field, double proposed) {
    if (syncing_) return;
    // Only the edited component (plus its paired-bound correction) changes;
    // the other fields keep their full-precision values instead of being
    // re-read from 8-bit-rounded spin displays.
    const Values before = vals_[channel_];
    vals_[channel_] = editLevel(vals_[channel_], field, proposed);
    syncSpins(); // show a clamped value (e.g. black 255 -> 250) as applied
    update();
    emit valuesChanged();
    if (!(vals_[channel_] == before)) emit valuesCommitted();
}

void LevelsWidget::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    QRect r = histRect();
    p.fillRect(r.adjusted(-4, -4, 4, 4), QColor(28, 28, 28));

    // Histogram backdrop.
    if (channel_ == 0) {
        drawHistogram(p, r, hist_[0], kChannelColor[0], true);
        for (int c = 1; c <= 3; ++c)
            drawHistogram(p, r, hist_[static_cast<size_t>(c)],
                          kChannelColor[c], false);
    } else {
        drawHistogram(p, r, hist_[static_cast<size_t>(channel_)],
                      kChannelColor[channel_], true);
    }

    const Values& v = vals_[channel_];
    auto ix = [&](double f) { return r.left() + f * r.width(); };
    double xb = ix(v.inBlack), xw = ix(v.inWhite);
    double xm = ix(v.inBlack +
                   (v.inWhite - v.inBlack) * std::pow(0.5, v.gamma));
    double xob = ix(v.outBlack), xow = ix(v.outWhite);
    int yTop = r.top() - 8, yBot = r.bottom() + 8;

    // Mapping lines input -> output (as in the reference layout).
    p.setPen(QPen(QColor(150, 150, 150), 1));
    p.drawLine(QPointF(xb, yBot), QPointF(xob, yTop));
    p.drawLine(QPointF(xw, yBot), QPointF(xow, yTop));
    p.drawLine(QPointF(xm, yBot), QPointF((xob + xow) / 2.0, yTop));

    auto triangle = [&](double x, const QColor& fillC) {
        QPainterPath t;
        t.moveTo(x, yBot - 4);
        t.lineTo(x - 6, yBot + 8);
        t.lineTo(x + 6, yBot + 8);
        t.closeSubpath();
        p.setPen(QPen(QColor(230, 230, 235), 1));
        p.fillPath(t, fillC);
        p.drawPath(t);
    };
    triangle(xb, QColor(20, 20, 20));
    triangle(xm, QColor(120, 120, 125));
    triangle(xw, QColor(245, 245, 245));

    auto square = [&](double x, const QColor& fillC) {
        QRectF s(x - 5, yTop - 8, 10, 10);
        p.setPen(QPen(QColor(230, 230, 235), 1));
        p.setBrush(fillC);
        p.drawRect(s);
    };
    square(xob, QColor(20, 20, 20));
    square(xow, QColor(245, 245, 245));
}

LevelsWidget::Handle LevelsWidget::hitTest(const QPointF& pt) const {
    QRect r = histRect();
    const Values& v = vals_[channel_];
    auto ix = [&](double f) { return r.left() + f * r.width(); };
    double xm = ix(v.inBlack +
                   (v.inWhite - v.inBlack) * std::pow(0.5, v.gamma));
    struct Cand {
        Handle h;
        double x, y;
    } cands[] = {
        {Handle::InBlack, ix(v.inBlack), static_cast<double>(r.bottom() + 8)},
        {Handle::Mid, xm, static_cast<double>(r.bottom() + 8)},
        {Handle::InWhite, ix(v.inWhite), static_cast<double>(r.bottom() + 8)},
        {Handle::OutBlack, ix(v.outBlack), static_cast<double>(r.top() - 12)},
        {Handle::OutWhite, ix(v.outWhite), static_cast<double>(r.top() - 12)},
    };
    Handle best = Handle::None;
    double bestD = 16.0;
    for (const Cand& c : cands) {
        double d = std::hypot(pt.x() - c.x, pt.y() - c.y);
        if (d < bestD) {
            bestD = d;
            best = c.h;
        }
    }
    return best;
}

void LevelsWidget::mousePressEvent(QMouseEvent* e) {
    drag_ = hitTest(e->position());
    if (drag_ != Handle::None)
        gesture_.begin(vals_[channel_]);
    else
        gesture_.cancel();
}

void LevelsWidget::mouseMoveEvent(QMouseEvent* e) {
    if (drag_ == Handle::None) return;
    QRect r = histRect();
    double f = std::clamp(
        (e->position().x() - r.left()) / static_cast<double>(r.width()), 0.0,
        1.0);
    Values& v = vals_[channel_];
    switch (drag_) {
    case Handle::InBlack:
        v.inBlack = clampInBlack(f, v.inWhite);
        break;
    case Handle::InWhite:
        v.inWhite = clampInWhite(f, v.inBlack);
        break;
    case Handle::Mid: {
        double pfrac = std::clamp(
            (f - v.inBlack) / std::max(v.inWhite - v.inBlack, 1e-3), 0.02,
            0.98);
        v.gamma = std::clamp(std::log(pfrac) / std::log(0.5), 0.10, 5.0);
        break;
    }
    case Handle::OutBlack:
        v.outBlack = f;
        break;
    case Handle::OutWhite:
        v.outWhite = f;
        break;
    default:
        return;
    }
    syncSpins();
    update();
    emit valuesChanged();
}

void LevelsWidget::mouseReleaseEvent(QMouseEvent*) {
    const bool commit = gesture_.end(vals_[channel_]);
    drag_ = Handle::None;
    if (commit) emit valuesCommitted();
}

} // namespace grain
