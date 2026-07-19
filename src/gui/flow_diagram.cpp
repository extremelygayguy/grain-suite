#include "gui/flow_diagram.h"

#include <QPainter>
#include <QPainterPath>

namespace grain {

namespace {
constexpr int kRowH = 30;
constexpr int kTop = 26;
constexpr int kRailX = 14;   // source/checkpoint rail
constexpr int kChainX = 190; // running-composite chain line
constexpr int kBoxW = 128, kBoxH = 22;

void arrowHead(QPainter& p, QPointF tip, double dx, double dy) {
    double len = std::hypot(dx, dy);
    if (len < 1e-6) return;
    dx /= len;
    dy /= len;
    QPointF a = tip - QPointF(dx * 7 - dy * 3.5, dy * 7 + dx * 3.5);
    QPointF b = tip - QPointF(dx * 7 + dy * 3.5, dy * 7 - dx * 3.5);
    QPainterPath path(tip);
    path.lineTo(a);
    path.lineTo(b);
    path.closeSubpath();
    p.fillPath(path, p.pen().color());
}
} // namespace

FlowDiagram::FlowDiagram(QWidget* parent) : QWidget(parent) {
    setMinimumHeight(kTop + kRowH + 30);
}

void FlowDiagram::setItems(std::vector<Item> items) {
    items_ = std::move(items);
    setMinimumHeight(sizeHint().height());
    updateGeometry();
    update();
}

QSize FlowDiagram::sizeHint() const {
    return {260, kTop + static_cast<int>(items_.size() + 1) * kRowH + 26};
}

void FlowDiagram::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QColor railC(120, 175, 130);   // source rail: green
    const QColor chainC(150, 155, 168);  // composite chain: gray
    const QColor tapC(220, 165, 90);     // taps: amber
    const QColor checkC(120, 160, 235);  // checkpoints: blue

    auto box = [&](QPointF center, const QString& text, QColor edge,
                   bool dim) {
        QRectF r(center.x() - kBoxW / 2.0, center.y() - kBoxH / 2.0, kBoxW,
                 kBoxH);
        p.setPen(QPen(dim ? edge.darker(180) : edge, 1.4));
        p.setBrush(QColor(38, 38, 43));
        p.drawRoundedRect(r, 5, 5);
        p.setPen(dim ? QColor(120, 120, 125) : QColor(228, 228, 233));
        QFont f = p.font();
        f.setPointSizeF(10.5);
        p.setFont(f);
        p.drawText(r, Qt::AlignCenter,
                   p.fontMetrics().elidedText(text, Qt::ElideRight, kBoxW - 10));
    };

    // Source box feeding both the rail and the chain.
    double y = kTop;
    box(QPointF((kRailX + kChainX) / 2.0, y), QStringLiteral("source image"),
        railC, false);
    p.setPen(QPen(railC, 1.6));
    p.drawLine(QPointF(kRailX + 20, y + kBoxH / 2.0),
               QPointF(kRailX, y + kRowH - 6));
    p.setPen(QPen(chainC, 1.6));
    p.drawLine(QPointF(kChainX - 20, y + kBoxH / 2.0),
               QPointF(kChainX, y + kRowH - 6));

    double railStartY = y + kRowH - 6;
    double prevChainY = y + kRowH - 6;
    y += kRowH;

    auto flushRail = [&](double untilY) {
        p.setPen(QPen(railC, 1.6, Qt::DashLine));
        p.drawLine(QPointF(kRailX, railStartY), QPointF(kRailX, untilY));
    };

    for (size_t i = 0; i < items_.size(); ++i) {
        const Item& it = items_[i];
        double cy = y + kBoxH / 2.0;
        QColor edge = it.checkpoint ? checkC
                      : it.kind == Kind::Tap ? tapC
                      : it.kind == Kind::Adjustment ? QColor(190, 140, 200)
                                                    : chainC;
        // chain line continues down to this row
        p.setPen(QPen(chainC, 1.6));
        p.drawLine(QPointF(kChainX, prevChainY), QPointF(kChainX, cy - kBoxH / 2.0));
        arrowHead(p, QPointF(kChainX, cy - kBoxH / 2.0), 0, 1);

        if (it.checkpoint) {
            // Chain is materialized: becomes the new rail.
            flushRail(cy);
            box(QPointF(kChainX, cy), it.name, checkC, !it.enabled);
            p.setPen(QPen(checkC, 1.6));
            QPainterPath path(QPointF(kChainX - kBoxW / 2.0, cy));
            path.cubicTo(QPointF(kRailX + 30, cy), QPointF(kRailX, cy),
                         QPointF(kRailX, cy + 10));
            p.drawPath(path);
            p.setPen(QPen(checkC, 1));
            QFont f = p.font();
            f.setPointSizeF(8.5);
            p.setFont(f);
            p.drawText(QPointF(kRailX + 6, cy + 14),
                       QStringLiteral("new source: composite"));
            railStartY = cy + 10;
        } else if (it.kind == Kind::Tap) {
            // Renders from the rail; result joins the chain.
            box(QPointF((kRailX + kChainX) / 2.0 + 8, cy), it.name, tapC,
                !it.enabled);
            p.setPen(QPen(it.enabled ? tapC : tapC.darker(180), 1.6));
            p.drawLine(QPointF(kRailX, cy), QPointF((kRailX + kChainX) / 2.0 + 8 - kBoxW / 2.0, cy));
            arrowHead(p, QPointF((kRailX + kChainX) / 2.0 + 8 - kBoxW / 2.0, cy), 1, 0);
            p.drawLine(QPointF((kRailX + kChainX) / 2.0 + 8 + kBoxW / 2.0, cy),
                       QPointF(kChainX - 8, cy));
            arrowHead(p, QPointF(kChainX - 8, cy), 1, 0);
            // plus-join on the chain
            p.setPen(QPen(chainC, 1.4));
            p.drawEllipse(QPointF(kChainX, cy), 6, 6);
            p.drawLine(QPointF(kChainX - 3.5, cy), QPointF(kChainX + 3.5, cy));
            p.drawLine(QPointF(kChainX, cy - 3.5), QPointF(kChainX, cy + 3.5));
        } else {
            box(QPointF(kChainX, cy), it.name, edge, !it.enabled);
        }
        prevChainY = cy + (it.kind == Kind::Tap && !it.checkpoint
                               ? 6
                               : kBoxH / 2.0);
        y += kRowH;
    }

    flushRail(y - 4);
    // output
    p.setPen(QPen(chainC, 1.6));
    p.drawLine(QPointF(kChainX, prevChainY), QPointF(kChainX, y));
    arrowHead(p, QPointF(kChainX, y), 0, 1);
    box(QPointF(kChainX, y + kBoxH / 2.0 + 2), QStringLiteral("output"),
        QColor(200, 130, 110), false);
}

} // namespace grain
