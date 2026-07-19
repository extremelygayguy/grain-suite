#include "gui/flow_diagram.h"

#include <QContextMenuEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <cmath>

namespace grain {

namespace {
constexpr int kRowH = 34;
constexpr int kTop = 26;
constexpr int kRailX = 14;   // source/checkpoint rail
constexpr int kChainX = 196; // running-composite chain line
constexpr int kBoxW = 132, kBoxH = 24;

const QColor kRailC(120, 175, 130);
const QColor kChainC(150, 155, 168);
const QColor kTapC(220, 165, 90);
const QColor kCheckC(120, 160, 235);
const QColor kAdjC(190, 140, 200);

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
    setFocusPolicy(Qt::ClickFocus);
    setMouseTracking(false);
}

void FlowDiagram::setItems(std::vector<Item> items) {
    items_ = std::move(items);
    dragItem_ = -1;
    dragging_ = false;
    setMinimumHeight(sizeHint().height());
    updateGeometry();
    update();
}

void FlowDiagram::setSelectedLayer(int layerIndex) {
    selected_ = layerIndex;
    update();
}

int FlowDiagram::layerCount() const {
    int n = 0;
    for (const Item& it : items_)
        if (it.layerIndex >= 0) ++n;
    return n;
}

QSize FlowDiagram::sizeHint() const {
    return {270, kTop + static_cast<int>(items_.size() + 1) * kRowH + 30};
}

QRectF FlowDiagram::boxRect(size_t i) const {
    double cy = kTop + kRowH * (static_cast<double>(i) + 1) + kBoxH / 2.0;
    const Item& it = items_[i];
    double cx = (it.kind == Kind::Tap && !it.checkpoint)
                    ? (kRailX + kChainX) / 2.0 + 8
                    : kChainX;
    return {cx - kBoxW / 2.0, cy - kBoxH / 2.0, static_cast<double>(kBoxW),
            static_cast<double>(kBoxH)};
}

QRectF FlowDiagram::dotRect(size_t i) const {
    QRectF b = boxRect(i);
    return {b.left() + 5, b.center().y() - 5, 10, 10};
}

int FlowDiagram::itemAt(const QPointF& p) const {
    for (size_t i = 0; i < items_.size(); ++i)
        if (items_[i].layerIndex >= 0 && boxRect(i).adjusted(-4, -4, 4, 4).contains(p))
            return static_cast<int>(i);
    return -1;
}

int FlowDiagram::insertionSlot(double y) const {
    // Slots sit between layer rows; slot k = before the k-th layer item.
    int slot = 0;
    int k = 0;
    for (size_t i = 0; i < items_.size(); ++i) {
        if (items_[i].layerIndex < 0) continue;
        if (y > boxRect(i).center().y()) slot = k + 1;
        ++k;
    }
    return slot;
}

void FlowDiagram::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);

    auto box = [&](QRectF r, const QString& text, QColor edge, bool dim,
                   bool sel, bool enabled, bool withDot) {
        p.setPen(QPen(sel ? QColor(130, 180, 255) : dim ? edge.darker(180) : edge,
                      sel ? 2.2 : 1.4));
        p.setBrush(sel ? QColor(58, 58, 58) : QColor(43, 43, 43));
        p.drawRoundedRect(r, 5, 5);
        if (withDot) {
            p.setPen(QPen(QColor(20, 20, 20), 1));
            p.setBrush(enabled ? QColor(120, 200, 140) : QColor(80, 80, 80));
            p.drawEllipse(QRectF(r.left() + 5, r.center().y() - 5, 10, 10));
        }
        p.setPen(dim ? QColor(120, 120, 120) : QColor(228, 228, 233));
        QFont f = p.font();
        f.setPointSizeF(10.5);
        p.setFont(f);
        QRectF textR = withDot ? r.adjusted(18, 0, -4, 0) : r;
        p.drawText(textR, Qt::AlignVCenter | Qt::AlignLeft,
                   p.fontMetrics().elidedText(text, Qt::ElideRight,
                                              static_cast<int>(textR.width())));
    };

    // Source box feeding the rail and the chain.
    double y = kTop;
    box(QRectF((kRailX + kChainX) / 2.0 - kBoxW / 2.0, y, kBoxW, kBoxH),
        QStringLiteral("source image"), kRailC, false, false, true, false);
    p.setPen(QPen(kRailC, 1.6));
    p.drawLine(QPointF(kRailX + 20, y + kBoxH), QPointF(kRailX, y + kRowH + kBoxH / 2.0));
    p.setPen(QPen(kChainC, 1.6));
    p.drawLine(QPointF(kChainX - 20, y + kBoxH), QPointF(kChainX, y + kRowH + kBoxH / 2.0));

    double railStartY = y + kRowH;
    double prevChainY = y + kRowH;

    for (size_t i = 0; i < items_.size(); ++i) {
        const Item& it = items_[i];
        QRectF r = boxRect(i);
        double cy = r.center().y();
        bool sel = it.layerIndex >= 0 && it.layerIndex == selected_;
        bool isDragGhost = dragging_ && static_cast<int>(i) == dragItem_;

        p.setPen(QPen(kChainC, 1.6));
        p.drawLine(QPointF(kChainX, prevChainY), QPointF(kChainX, cy - kBoxH / 2.0));
        arrowHead(p, QPointF(kChainX, cy - kBoxH / 2.0), 0, 1);

        if (isDragGhost) p.setOpacity(0.25);
        if (it.checkpoint) {
            p.setPen(QPen(kRailC, 1.6, Qt::DashLine));
            p.drawLine(QPointF(kRailX, railStartY), QPointF(kRailX, cy));
            box(r, it.name, kCheckC, !it.enabled, sel, it.enabled,
                it.layerIndex >= 0);
            p.setPen(QPen(kCheckC, 1.6));
            QPainterPath path(QPointF(r.left(), cy));
            path.cubicTo(QPointF(kRailX + 30, cy), QPointF(kRailX, cy),
                         QPointF(kRailX, cy + 12));
            p.drawPath(path);
            p.setPen(QPen(kCheckC, 1));
            QFont f = p.font();
            f.setPointSizeF(8.5);
            p.setFont(f);
            p.drawText(QPointF(kRailX + 6, cy + 15),
                       QStringLiteral("new source: composite"));
            railStartY = cy + 12;
        } else if (it.kind == Kind::Tap) {
            p.setPen(QPen(it.enabled ? kTapC : kTapC.darker(180), 1.6));
            p.drawLine(QPointF(kRailX, cy), QPointF(r.left(), cy));
            arrowHead(p, QPointF(r.left(), cy), 1, 0);
            p.drawLine(QPointF(r.right(), cy), QPointF(kChainX - 8, cy));
            arrowHead(p, QPointF(kChainX - 8, cy), 1, 0);
            box(r, it.name, kTapC, !it.enabled, sel, it.enabled,
                it.layerIndex >= 0);
            p.setPen(QPen(kChainC, 1.4));
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(QPointF(kChainX, cy), 6, 6);
            p.drawLine(QPointF(kChainX - 3.5, cy), QPointF(kChainX + 3.5, cy));
            p.drawLine(QPointF(kChainX, cy - 3.5), QPointF(kChainX, cy + 3.5));
        } else {
            QColor edge = it.kind == Kind::Adjustment ? kAdjC : kChainC;
            box(r, it.name, edge, !it.enabled, sel, it.enabled,
                it.layerIndex >= 0);
        }
        if (it.gated) {
            // Blend If gate: diamond on the layer's output.
            QPointF gpos = it.kind == Kind::Tap && !it.checkpoint
                               ? QPointF((r.right() + kChainX - 8) / 2.0, cy)
                               : QPointF(kChainX, cy + kBoxH / 2.0 + 7);
            QPainterPath d;
            d.moveTo(gpos + QPointF(0, -5));
            d.lineTo(gpos + QPointF(5, 0));
            d.lineTo(gpos + QPointF(0, 5));
            d.lineTo(gpos + QPointF(-5, 0));
            d.closeSubpath();
            p.setPen(QPen(QColor(90, 200, 200), 1.4));
            p.setBrush(QColor(30, 46, 46));
            p.drawPath(d);
        }
        p.setOpacity(1.0);
        prevChainY = it.kind == Kind::Tap && !it.checkpoint ? cy + 6
                                                            : cy + kBoxH / 2.0;
    }

    // rail continues to the bottom
    double bottomY = kTop + kRowH * (static_cast<double>(items_.size()) + 1);
    p.setPen(QPen(kRailC, 1.6, Qt::DashLine));
    p.drawLine(QPointF(kRailX, railStartY), QPointF(kRailX, bottomY));

    p.setPen(QPen(kChainC, 1.6));
    p.drawLine(QPointF(kChainX, prevChainY), QPointF(kChainX, bottomY + 4));
    arrowHead(p, QPointF(kChainX, bottomY + 4), 0, 1);
    box(QRectF(kChainX - kBoxW / 2.0, bottomY + 6, kBoxW, kBoxH),
        QStringLiteral("output"), QColor(200, 130, 110), false, false, true,
        false);

    // insertion marker while dragging
    if (dragging_) {
        int slot = insertionSlot(dragY_);
        // marker y: above the slot-th layer item (or below the last)
        double my = -1;
        int k = 0;
        for (size_t i = 0; i < items_.size(); ++i) {
            if (items_[i].layerIndex < 0) continue;
            if (k == slot) {
                my = boxRect(i).top() - 5;
                break;
            }
            ++k;
            my = boxRect(i).bottom() + 5;
        }
        if (my > 0) {
            p.setPen(QPen(QColor(130, 180, 255), 2.4));
            p.drawLine(QPointF(kRailX + 24, my), QPointF(width() - 12, my));
        }
        // ghost box following the cursor
        if (dragItem_ >= 0) {
            QRectF g = boxRect(static_cast<size_t>(dragItem_));
            g.moveTop(dragY_ - kBoxH / 2.0);
            p.setOpacity(0.75);
            box(g, items_[static_cast<size_t>(dragItem_)].name,
                QColor(130, 180, 255), false, true,
                items_[static_cast<size_t>(dragItem_)].enabled, false);
            p.setOpacity(1.0);
        }
    }
}

void FlowDiagram::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return;
    int i = itemAt(e->position());
    if (i < 0) return;
    if (dotRect(static_cast<size_t>(i)).adjusted(-3, -3, 3, 3)
            .contains(e->position())) {
        emit enableToggled(items_[static_cast<size_t>(i)].layerIndex);
        return;
    }
    selected_ = items_[static_cast<size_t>(i)].layerIndex;
    emit layerSelected(selected_);
    dragItem_ = i;
    pressPos_ = e->position();
    dragging_ = false;
    update();
}

void FlowDiagram::mouseMoveEvent(QMouseEvent* e) {
    if (dragItem_ < 0) return;
    if (!dragging_ &&
        std::abs(e->position().y() - pressPos_.y()) > kRowH * 0.45)
        dragging_ = true;
    if (dragging_) {
        dragY_ = e->position().y();
        update();
    }
}

void FlowDiagram::mouseReleaseEvent(QMouseEvent* e) {
    if (dragging_ && dragItem_ >= 0) {
        int from = items_[static_cast<size_t>(dragItem_)].layerIndex;
        int slot = insertionSlot(e->position().y());
        int to = slot > from ? slot - 1 : slot; // account for removal
        if (to != from) emit reorderRequested(from, to);
    }
    dragItem_ = -1;
    dragging_ = false;
    update();
}

void FlowDiagram::keyPressEvent(QKeyEvent* e) {
    if ((e->key() == Qt::Key_Backspace || e->key() == Qt::Key_Delete) &&
        selected_ >= 0) {
        emit removeRequested(selected_);
        return;
    }
    QWidget::keyPressEvent(e);
}

void FlowDiagram::contextMenuEvent(QContextMenuEvent* e) {
    int i = itemAt(e->pos());
    if (i < 0) return;
    const Item& it = items_[static_cast<size_t>(i)];
    QMenu menu(this);
    menu.addAction(it.enabled ? QStringLiteral("Disable")
                              : QStringLiteral("Enable"),
                   [this, idx = it.layerIndex] { emit enableToggled(idx); });
    menu.addAction(QStringLiteral("Remove"),
                   [this, idx = it.layerIndex] { emit removeRequested(idx); });
    menu.exec(e->globalPos());
}

} // namespace grain
