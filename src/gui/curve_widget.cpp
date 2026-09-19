#include "gui/curve_widget.h"

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QTabBar>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

#include "core/curve.h"

namespace grain {

namespace {
constexpr int kCurveHeight = 220;

const QColor kTabColor[5] = {QColor(220, 220, 225), QColor(200, 200, 205),
                             QColor(235, 90, 80), QColor(110, 210, 110),
                             QColor(110, 140, 245)};

Curve toEngineCurve(const std::vector<QPointF>& pts) {
    std::vector<CurvePoint> cp;
    cp.reserve(pts.size());
    for (const QPointF& p : pts)
        cp.push_back({static_cast<float>(p.x()), static_cast<float>(p.y())});
    return Curve(std::move(cp));
}
} // namespace

bool CurveWidget::isIdentity(const std::vector<QPointF>& pts) {
    if (pts.size() != 2) return false;
    return std::abs(pts[0].x()) < 1e-6 && std::abs(pts[0].y()) < 1e-6 &&
           std::abs(pts[1].x() - 1.0) < 1e-6 && std::abs(pts[1].y() - 1.0) < 1e-6;
}

CurveWidget::CurveWidget(QWidget* parent) : QWidget(parent) {
    tabs_ = new QTabBar;
    tabs_->setDocumentMode(true);
    tabs_->setExpanding(false);
    for (const char* n : {"RGB", "Luma", "Red", "Green", "Blue"})
        tabs_->addTab(QString::fromUtf8(n));
    connect(tabs_, &QTabBar::currentChanged, this, [this](int i) {
        gesture_.cancel();
        channel_ = i;
        dragIdx_ = -1;
        update();
    });
    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(2, 2, 2, 2);
    lay->addWidget(tabs_);
    lay->addSpacing(kCurveHeight + 10);
    for (auto& pts : pts_) pts = {QPointF(0, 0), QPointF(1, 1)};
    // Compact floor — see the note in LevelsWidget: a large minimum here
    // would force the whole side column wider than the splitter allows.
    setMinimumWidth(150);
}

void CurveWidget::setHistograms(const std::array<std::vector<float>, 4>& hist) {
    hist_ = hist;
    update();
}

void CurveWidget::setPoints(int channel, const std::vector<QPointF>& pts) {
    // Edit exactly the knot set the engine will consume (finite, sorted,
    // unique-x), not a raw import the engine would silently thin out.
    std::vector<CurvePoint> cp;
    cp.reserve(pts.size());
    for (const QPointF& p : pts)
        cp.push_back({static_cast<float>(p.x()), static_cast<float>(p.y())});
    cp = canonicalCurvePoints(std::move(cp));
    if (cp.size() < 2) {
        pts_[channel] = {QPointF(0, 0), QPointF(1, 1)};
    } else {
        pts_[channel].clear();
        for (const CurvePoint& p : cp) pts_[channel].emplace_back(p.x, p.y);
    }
    update();
}

void CurveWidget::setMonochrome() {
    while (tabs_->count() > 1) tabs_->removeTab(tabs_->count() - 1);
    tabs_->setTabText(0, QStringLiteral("Gray"));
    channel_ = 0;
    update();
}

void CurveWidget::resetAll() {
    for (auto& pts : pts_) pts = {QPointF(0, 0), QPointF(1, 1)};
    update();
}

QRect CurveWidget::curveRect() const {
    return QRect(10, tabs_->geometry().bottom() + 8, width() - 20,
                 kCurveHeight - 6);
}

QPointF CurveWidget::toCurve(const QPointF& w) const {
    QRect r = curveRect();
    return {std::clamp((w.x() - r.left()) / r.width(), 0.0, 1.0),
            std::clamp((r.bottom() - w.y()) / static_cast<double>(r.height()),
                       0.0, 1.0)};
}

QPointF CurveWidget::toWidget(const QPointF& c) const {
    QRect r = curveRect();
    return {r.left() + c.x() * r.width(), r.bottom() - c.y() * r.height()};
}

void CurveWidget::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    QRect r = curveRect();
    p.fillRect(r.adjusted(-4, -4, 4, 4), QColor(28, 28, 28));

    // Grid.
    p.setPen(QPen(QColor(55, 55, 55), 1));
    for (int i = 1; i < 4; ++i) {
        int x = r.left() + i * r.width() / 4;
        int y = r.top() + i * r.height() / 4;
        p.drawLine(x, r.top(), x, r.bottom());
        p.drawLine(r.left(), y, r.right(), y);
    }

    // Histogram backdrop.
    auto drawHist = [&](const std::vector<float>& h, const QColor& color,
                        bool fill) {
        if (h.empty()) return;
        QPainterPath path;
        path.moveTo(r.left(), r.bottom());
        int n = static_cast<int>(h.size());
        for (int i = 0; i < n; ++i)
            path.lineTo(
                r.left() + (static_cast<double>(i) + 0.5) / n * r.width(),
                r.bottom() - h[static_cast<size_t>(i)] * (r.height() - 6));
        path.lineTo(r.right(), r.bottom());
        if (fill) {
            QColor fc = color;
            fc.setAlpha(60);
            p.fillPath(path, fc);
        }
        p.setPen(QPen(color.darker(110), 1));
        p.setBrush(Qt::NoBrush);
        p.drawPath(path);
    };
    if (channel_ <= 1) {
        drawHist(hist_[0], QColor(170, 170, 175), true);
        if (channel_ == 0)
            for (int c = 1; c <= 3; ++c)
                drawHist(hist_[static_cast<size_t>(c)], kTabColor[c + 1], false);
    } else {
        drawHist(hist_[static_cast<size_t>(channel_ - 1)], kTabColor[channel_],
                 true);
    }

    // Identity diagonal.
    p.setPen(QPen(QColor(90, 90, 90), 1, Qt::DashLine));
    p.drawLine(toWidget({0, 0}), toWidget({1, 1}));

    // The curve, sampled through the engine's PCHIP so what you see is
    // exactly what renders.
    Curve curve = toEngineCurve(pts_[channel_]);
    QPainterPath cpath;
    for (int i = 0; i <= 160; ++i) {
        float x = static_cast<float>(i) / 160.0f;
        QPointF w = toWidget({x, std::clamp(curve.eval(x), 0.0f, 1.0f)});
        if (i == 0)
            cpath.moveTo(w);
        else
            cpath.lineTo(w);
    }
    p.setPen(QPen(kTabColor[channel_], 2));
    p.setBrush(Qt::NoBrush);
    p.drawPath(cpath);

    // Control points.
    for (size_t i = 0; i < pts_[channel_].size(); ++i) {
        QPointF w = toWidget(pts_[channel_][i]);
        QRectF s(w.x() - 4, w.y() - 4, 8, 8);
        p.setPen(QPen(QColor(240, 240, 245), 1));
        p.setBrush(static_cast<int>(i) == dragIdx_ ? kTabColor[channel_]
                                                   : QColor(35, 35, 38));
        p.drawRect(s);
    }
}

int CurveWidget::hitPoint(const QPointF& pos) const {
    int best = -1;
    double bestD = 12.0;
    for (size_t i = 0; i < pts_[channel_].size(); ++i) {
        QPointF w = toWidget(pts_[channel_][i]);
        double d = std::hypot(pos.x() - w.x(), pos.y() - w.y());
        if (d < bestD) {
            bestD = d;
            best = static_cast<int>(i);
        }
    }
    return best;
}

void CurveWidget::mousePressEvent(QMouseEvent* e) {
    if (!curveRect().adjusted(-10, -10, 10, 10).contains(e->position().toPoint()))
        return;
    gesture_.begin(pts_[channel_]); // snapshot BEFORE any insert/select edit
    dragIdx_ = hitPoint(e->position());
    if (dragIdx_ < 0) {
        // Add a point at the click position, keeping x order. A click at
        // an x an existing knot already occupies (the engine would merge
        // the two) selects and moves that knot instead of inserting a
        // duplicate-x one.
        QPointF c = toCurve(e->position());
        auto& pts = pts_[channel_];
        auto same = std::find_if(pts.begin(), pts.end(), [&](const QPointF& p) {
            return std::abs(p.x() - c.x()) < kCurveKnotMergeEps;
        });
        if (same != pts.end()) {
            same->setY(c.y());
            dragIdx_ = static_cast<int>(same - pts.begin());
        } else {
            auto it = std::lower_bound(
                pts.begin(), pts.end(), c.x(),
                [](const QPointF& p, double x) { return p.x() < x; });
            dragIdx_ = static_cast<int>(it - pts.begin());
            pts.insert(it, c);
        }
        emit pointsChanged();
    }
    update();
}

void CurveWidget::mouseMoveEvent(QMouseEvent* e) {
    if (dragIdx_ < 0) return;
    auto& pts = pts_[channel_];
    QPointF c = toCurve(e->position());
    double lo = 0.0, hi = 1.0;
    if (dragIdx_ == 0)
        hi = 0.0; // endpoints keep their x
    else if (dragIdx_ == static_cast<int>(pts.size()) - 1)
        lo = 1.0;
    else {
        // Bounds come from the actual neighbours (no fixed spacing imposed
        // on valid close knots) and are guaranteed lo <= hi for clamp.
        const size_t i = static_cast<size_t>(dragIdx_);
        curveKnotDragInterval(pts[i - 1].x(), pts[i + 1].x(), pts[i].x(), lo, hi);
    }
    pts[static_cast<size_t>(dragIdx_)] =
        QPointF(std::clamp(c.x(), lo, hi), c.y());
    update();
    emit pointsChanged();
}

void CurveWidget::mouseReleaseEvent(QMouseEvent*) {
    const bool commit = gesture_.end(pts_[channel_]);
    dragIdx_ = -1;
    if (commit) emit pointsCommitted();
}

void CurveWidget::mouseDoubleClickEvent(QMouseEvent* e) {
    int idx = hitPoint(e->position());
    auto& pts = pts_[channel_];
    if (idx > 0 && idx < static_cast<int>(pts.size()) - 1) {
        pts.erase(pts.begin() + idx);
        dragIdx_ = -1;
        gesture_.cancel();
        update();
        emit pointsChanged();
        emit pointsCommitted();
    }
}

} // namespace grain
