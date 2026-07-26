#include "gui/blendif_bar.h"

#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <cmath>

namespace grain {

namespace {
constexpr int kStripH = 14;
constexpr int kHandleH = 10;
}

BlendIfBar::BlendIfBar(QWidget* parent) : QWidget(parent) {
    setMinimumHeight(kStripH + kHandleH + 8);
    // Compact floor so it can't hold the layer column wider than the splitter.
    setMinimumWidth(110);
}

void BlendIfBar::setValues(const std::array<float, 4>& v) {
    v_ = v;
    update();
}

QRectF BlendIfBar::stripRect() const {
    return QRectF(8, 2, width() - 16, kStripH);
}

void BlendIfBar::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    QRectF r = stripRect();
    QLinearGradient grad(r.left(), 0, r.right(), 0);
    grad.setColorAt(0, Qt::black);
    grad.setColorAt(1, Qt::white);
    p.setPen(QPen(QColor(20, 20, 20), 1));
    p.setBrush(grad);
    p.drawRoundedRect(r, 3, 3);

    // Active range highlight along the bottom edge.
    double xb0 = r.left() + v_[0] * r.width();
    double xb1 = r.left() + v_[1] * r.width();
    double xw0 = r.left() + v_[2] * r.width();
    double xw1 = r.left() + v_[3] * r.width();
    p.setPen(QPen(QColor(120, 200, 140), 2));
    p.drawLine(QPointF(xb1, r.bottom() + 2), QPointF(xw0, r.bottom() + 2));
    p.setPen(QPen(QColor(120, 200, 140, 110), 2));
    p.drawLine(QPointF(xb0, r.bottom() + 2), QPointF(xb1, r.bottom() + 2));
    p.drawLine(QPointF(xw0, r.bottom() + 2), QPointF(xw1, r.bottom() + 2));

    auto handle = [&](double x, bool dark) {
        QPainterPath t;
        double top = r.bottom() + 3;
        t.moveTo(x, top);
        t.lineTo(x - 5, top + kHandleH);
        t.lineTo(x + 5, top + kHandleH);
        t.closeSubpath();
        p.setPen(QPen(QColor(220, 220, 225), 1));
        p.fillPath(t, dark ? QColor(30, 30, 30) : QColor(235, 235, 240));
        p.drawPath(t);
    };
    handle(xb0, true);
    handle(xb1, true);
    handle(xw0, false);
    handle(xw1, false);
}

int BlendIfBar::handleAt(const QPointF& pt) const {
    QRectF r = stripRect();
    int best = -1;
    double bestD = 10.0;
    for (int i = 0; i < 4; ++i) {
        double x = r.left() + v_[static_cast<size_t>(i)] * r.width();
        double d = std::abs(pt.x() - x);
        if (d < bestD) {
            bestD = d;
            best = i;
        }
    }
    return best;
}

void BlendIfBar::mousePressEvent(QMouseEvent* e) {
    drag_ = handleAt(e->position());
}

void BlendIfBar::mouseMoveEvent(QMouseEvent* e) {
    if (drag_ < 0) return;
    QRectF r = stripRect();
    float f = std::clamp(
        static_cast<float>((e->position().x() - r.left()) / r.width()), 0.0f,
        1.0f);
    v_[static_cast<size_t>(drag_)] = f;
    // keep blackLo <= blackHi <= whiteLo <= whiteHi
    for (int i = 0; i < 3; ++i)
        if (v_[static_cast<size_t>(i)] > v_[static_cast<size_t>(i) + 1]) {
            if (i < drag_)
                v_[static_cast<size_t>(i)] = v_[static_cast<size_t>(i) + 1];
            else
                v_[static_cast<size_t>(i) + 1] = v_[static_cast<size_t>(i)];
        }
    update();
    emit valuesChanged();
}

void BlendIfBar::mouseReleaseEvent(QMouseEvent*) { drag_ = -1; }

void BlendIfBar::mouseDoubleClickEvent(QMouseEvent*) {
    v_ = {0.0f, 0.0f, 1.0f, 1.0f}; // reset
    update();
    emit valuesChanged();
}

} // namespace grain
