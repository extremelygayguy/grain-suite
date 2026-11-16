#include "gui/flow_diagram.h"

#include "gui/style_kit.h"

#include <QContextMenuEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <cmath>
#include <algorithm>

namespace grain {

namespace {
// Geometry follows the design card (design/components/flow-diagram.html):
// one vertical spine, every stage centered on it. Taps loop out to the
// right and rejoin the spine at a "+" sum; the Blend If gate is a diamond
// sitting on the spine itself.
constexpr int kTop = 8;
constexpr int kRowH = 40;    // per-stage vertical rhythm
constexpr int kSpineX = 118; // the signal spine
constexpr int kBoxW = 176, kBoxH = 26;
constexpr int kTapW = 104;   // tap boxes sit right of the spine
constexpr int kSrcGap = 8;  // source box -> first stage

const QColor kRailC(120, 175, 130);
const QColor kChainC(150, 155, 168);
const QColor kTapC(220, 165, 90);
const QColor kCheckC(120, 160, 235);
const QColor kAdjC(190, 140, 200);
const QColor kGateC(90, 200, 200);
const QColor kOutC(200, 130, 110);
const QColor kSelC(130, 180, 255);

bool sideTap(const FlowDiagram::Item& it) {
    return it.kind == FlowDiagram::Kind::Tap && !it.checkpoint;
}

// Extra room a stage needs beyond kRowH: the "+" rejoin under a tap, or
// the gate diamond on the spine under a gated stage.
double rowExtra(const FlowDiagram::Item& it) {
    if (sideTap(it)) return 14;
    if (it.gated) return 18;
    return 0;
}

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
    setMinimumHeight(sizeHint().height());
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

void FlowDiagram::setSource(const QString& name, const QString& info) {
    sourceName_ = name.isEmpty() ? QStringLiteral("source image") : name;
    sourceInfo_ = info;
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
    double y = kTop + (sourceInfo_.isEmpty() ? kBoxH : 36) + kSrcGap;
    for (const Item& it : items_) y += kRowH + rowExtra(it);
    return {270, static_cast<int>(y + 16 + kBoxH + 10)};
}

double FlowDiagram::spineX() const {
    const bool branches = std::any_of(items_.begin(), items_.end(), sideTap);
    return branches ? (width() - 270.0) / 2.0 + kSpineX : width() / 2.0;
}

QRectF FlowDiagram::boxRect(size_t i) const {
    double top = kTop + (sourceInfo_.isEmpty() ? kBoxH : 36) + kSrcGap;
    for (size_t j = 0; j < i && j < items_.size(); ++j)
        top += kRowH + rowExtra(items_[j]);
    const Item& it = items_[i];
    double w = sideTap(it) ? kTapW : it.checkpoint ? kBoxW + 40 : kBoxW;
    double x = sideTap(it) ? spineX() + 42 : spineX() - w / 2.0;
    return {x, top + 10, w, static_cast<double>(kBoxH)};
}

QRectF FlowDiagram::dotRect(size_t i) const {
    QRectF b = boxRect(i);
    return {b.left() + 7, b.center().y() - 4, 8, 8};
}

QRectF FlowDiagram::delRect(size_t i) const {
    QRectF b = boxRect(i);
    return {b.right() - 16, b.center().y() - 5.5, 11, 11};
}

QRectF FlowDiagram::lockRect(size_t i) const {
    QRectF b = boxRect(i);
    return {b.right() - 32, b.center().y() - 5.5, 11, 11};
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
                   bool sel, bool enabled, bool withDot,
                   double rightPad = 4.0) {
        p.setPen(QPen(sel ? kSelC : dim ? edge.darker(180) : edge,
                      sel ? 1.5 : 1.0));
        p.setBrush(sel ? QColor(49, 49, 49) : QColor(43, 43, 43));
        p.drawRoundedRect(r, 3, 3);
        if (withDot) {
            p.setPen(QPen(QColor(20, 20, 20), 1));
            p.setBrush(enabled ? QColor(120, 200, 140) : QColor(80, 80, 80));
            p.drawEllipse(QRectF(r.left() + 7, r.center().y() - 4, 8, 8));
        }
        p.setPen(dim ? QColor(120, 120, 120) : QColor(228, 228, 233));
        QFont f = p.font();
        f.setPointSizeF(10.5);
        p.setFont(f);
        // Plain nodes (source, base adjustments, output) centre their label to
        // match the source box; layer nodes carry a left enable-dot and right
        // controls, so they read better left-aligned after the dot.
        QRectF textR = r.adjusted(withDot ? 22 : 0, 0, -rightPad, 0);
        const auto align =
            (withDot ? Qt::AlignLeft : Qt::AlignHCenter) | Qt::AlignVCenter;
        p.drawText(textR, align,
                   p.fontMetrics().elidedText(text, Qt::ElideRight,
                                              static_cast<int>(textR.width())));
    };

    // Source stage, centered on the spine: file name + vitals when known.
    double srcH = sourceInfo_.isEmpty() ? kBoxH : 36;
    const double sourceWidth = std::min(212.0, width() - 16.0);
    QRectF src(spineX() - sourceWidth / 2, kTop, sourceWidth, srcH);
    p.setPen(QPen(kRailC, 1.0));
    p.setBrush(QColor(43, 43, 43));
    p.drawRoundedRect(src, 3, 3);
    {
        QFont f = p.font();
        f.setPointSizeF(10.5);
        p.setFont(f);
        p.setPen(QColor(228, 228, 233));
        QRectF nameR = sourceInfo_.isEmpty()
                           ? src
                           : QRectF(src.left(), src.top() + 3, src.width(), 15);
        p.drawText(nameR, Qt::AlignHCenter | Qt::AlignVCenter,
                   p.fontMetrics().elidedText(
                       sourceName_, Qt::ElideMiddle,
                       static_cast<int>(src.width()) - 12));
        if (!sourceInfo_.isEmpty()) {
            f.setPointSizeF(8.0);
            p.setFont(f);
            p.setPen(QColor(150, 150, 150));
            p.drawText(QRectF(src.left(), src.top() + 18, src.width(), 14),
                       Qt::AlignHCenter | Qt::AlignVCenter,
                       p.fontMetrics().elidedText(
                           sourceInfo_, Qt::ElideRight,
                           static_cast<int>(src.width()) - 10));
        }
    }

    double prevY = src.bottom();
    bool firstSeg = true; // the segment out of the source stays green
    auto spineSeg = [&](double toY, bool arrow) {
        p.setPen(QPen(firstSeg ? kRailC : kChainC, 1.2));
        p.drawLine(QPointF(spineX(), prevY), QPointF(spineX(), toY));
        if (arrow && !firstSeg) arrowHead(p, QPointF(spineX(), toY), 0, 1);
        firstSeg = false;
    };

    for (size_t i = 0; i < items_.size(); ++i) {
        const Item& it = items_[i];
        QRectF r = boxRect(i);
        double cy = r.center().y();
        bool sel = it.layerIndex >= 0 && it.layerIndex == selected_;
        bool isDragGhost = dragging_ && static_cast<int>(i) == dragItem_;

        if (isDragGhost) p.setOpacity(0.25);
        if (sideTap(it)) {
            double plusY = r.bottom() + 10;
            spineSeg(plusY - 6, true); // spine runs straight through
            QColor c = it.enabled ? kTapC : kTapC.darker(180);
            p.setPen(QPen(c, 1.6));
            p.setBrush(Qt::NoBrush);
            // branch out of the spine into the box...
            QPainterPath outP(QPointF(spineX(), r.top() - 4));
            outP.cubicTo(QPointF(spineX() + 40, r.top() - 6),
                         QPointF(r.left() - 26, cy), QPointF(r.left() - 2, cy));
            p.drawPath(outP);
            arrowHead(p, QPointF(r.left() - 1, cy), 1, 0.25);
            // ...and back down into the "+" rejoin on the spine
            QPainterPath inP(QPointF(r.center().x(), r.bottom() + 1));
            inP.cubicTo(QPointF(r.center().x(), plusY + 4),
                        QPointF(spineX() + 34, plusY), QPointF(spineX() + 8, plusY));
            p.drawPath(inP);
            arrowHead(p, QPointF(spineX() + 7, plusY), -1, 0.15);
            box(r, it.name, kTapC, !it.enabled, sel, it.enabled,
                it.layerIndex >= 0,
                it.layerIndex >= 0 ? (it.lockable ? 34.0 : 18.0) : 4.0);
            p.setPen(QPen(c, 1.4));
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(QPointF(spineX(), plusY), 5.5, 5.5);
            p.drawLine(QPointF(spineX() - 3, plusY), QPointF(spineX() + 3, plusY));
            p.drawLine(QPointF(spineX(), plusY - 3), QPointF(spineX(), plusY + 3));
            if (it.layerIndex >= 0) {
            // Right-side controls, mirroring the enable dot: × removes;
            // the padlock (lockable layers) toggles the bake below.
            const QRectF dr = delRect(i);
            p.setPen(QPen(QColor(130, 130, 130), 1.5));
            p.drawLine(dr.topLeft() + QPointF(2.5, 2.5),
                       dr.bottomRight() - QPointF(2.5, 2.5));
            p.drawLine(QPointF(dr.right() - 2.5, dr.top() + 2.5),
                       QPointF(dr.left() + 2.5, dr.bottom() - 2.5));
            if (it.lockable) {
                const QRectF lr = lockRect(i);
                const QColor lc = it.locked ? accent()
                                            : QColor(120, 120, 120);
                p.setPen(QPen(lc, 1.3));
                p.setBrush(it.locked ? QColor(accent().red(), accent().green(), accent().blue(), 80)
                                     : QBrush(Qt::NoBrush));
                p.drawRoundedRect(QRectF(lr.left() + 1, lr.top() + 5,
                                         lr.width() - 2, lr.height() - 5.5),
                                  1.5, 1.5);
                p.setBrush(Qt::NoBrush);
                p.drawArc(QRectF(lr.left() + 2.5, lr.top(), lr.width() - 5,
                                 7.0),
                          0 * 16, 180 * 16);
            }
        }
        if (it.gated) {
                QPointF g((r.center().x() + spineX()) / 2.0,
                          (r.bottom() + plusY) / 2.0 + 3);
                QPainterPath d;
                d.moveTo(g + QPointF(0, -5));
                d.lineTo(g + QPointF(5, 0));
                d.lineTo(g + QPointF(0, 5));
                d.lineTo(g + QPointF(-5, 0));
                d.closeSubpath();
                p.setPen(QPen(kGateC, 1.4));
                p.setBrush(QColor(30, 46, 46));
                p.drawPath(d);
            }
            prevY = plusY + 5.5;
        } else {
            spineSeg(r.top(), true);
            QColor edge = it.checkpoint                    ? kCheckC
                          : it.kind == Kind::Adjustment    ? kAdjC
                                                           : kChainC;
            QString label = it.checkpoint
                                ? it.name + QStringLiteral(" \u00b7 composite")
                                : it.name;
            box(r, label, edge, !it.enabled, sel, it.enabled,
                it.layerIndex >= 0,
                it.layerIndex >= 0 ? (it.lockable ? 34.0 : 18.0) : 4.0);
            prevY = r.bottom();
            if (it.layerIndex >= 0) {
            // Right-side controls, mirroring the enable dot: × removes;
            // the padlock (lockable layers) toggles the bake below.
            const QRectF dr = delRect(i);
            p.setPen(QPen(QColor(130, 130, 130), 1.5));
            p.drawLine(dr.topLeft() + QPointF(2.5, 2.5),
                       dr.bottomRight() - QPointF(2.5, 2.5));
            p.drawLine(QPointF(dr.right() - 2.5, dr.top() + 2.5),
                       QPointF(dr.left() + 2.5, dr.bottom() - 2.5));
            if (it.lockable) {
                const QRectF lr = lockRect(i);
                const QColor lc = it.locked ? accent()
                                            : QColor(120, 120, 120);
                p.setPen(QPen(lc, 1.3));
                p.setBrush(it.locked ? QColor(accent().red(), accent().green(), accent().blue(), 80)
                                     : QBrush(Qt::NoBrush));
                p.drawRoundedRect(QRectF(lr.left() + 1, lr.top() + 5,
                                         lr.width() - 2, lr.height() - 5.5),
                                  1.5, 1.5);
                p.setBrush(Qt::NoBrush);
                p.drawArc(QRectF(lr.left() + 2.5, lr.top(), lr.width() - 5,
                                 7.0),
                          0 * 16, 180 * 16);
            }
        }
        if (it.gated) {
                // Blend If gate: diamond on the spine itself.
                double gy = r.bottom() + 12;
                p.setPen(QPen(kChainC, 1.6));
                p.drawLine(QPointF(spineX(), prevY), QPointF(spineX(), gy - 6));
                QPainterPath d;
                d.moveTo(QPointF(spineX(), gy - 6));
                d.lineTo(QPointF(spineX() + 6, gy));
                d.lineTo(QPointF(spineX(), gy + 6));
                d.lineTo(QPointF(spineX() - 6, gy));
                d.closeSubpath();
                p.setPen(QPen(kGateC, 1.4));
                p.setBrush(QColor(30, 46, 46));
                p.drawPath(d);
                p.setPen(kGateC);
                QFont f = p.font();
                f.setPointSizeF(8.0);
                p.setFont(f);
                p.drawText(QPointF(spineX() + 12, gy + 3),
                           QStringLiteral("blend if"));
                prevY = gy + 6;
            }
        }
        p.setOpacity(1.0);
    }

    // Output stage at the foot of the spine.
    double outTop = prevY + 16;
    spineSeg(outTop, true);
    box(QRectF(spineX() - 48, outTop, 96, kBoxH), QStringLiteral("Output"),
        kOutC, false, false, true, false);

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
            QPen pen(kSelC, 2.2);
            pen.setDashPattern({3.0, 2.5});
            p.setPen(pen);
            p.drawLine(QPointF(spineX() - kBoxW / 2.0 - 6, my),
                       QPointF(width() - 12, my));
        }
        // ghost box following the cursor
        if (dragItem_ >= 0) {
            QRectF g = boxRect(static_cast<size_t>(dragItem_));
            g.moveTop(dragY_ - kBoxH / 2.0);
            p.setOpacity(0.75);
            box(g, items_[static_cast<size_t>(dragItem_)].name,
                kSelC, false, true,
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
    if (delRect(static_cast<size_t>(i)).adjusted(-3, -3, 3, 3)
            .contains(e->position())) {
        emit removeRequested(items_[static_cast<size_t>(i)].layerIndex);
        return;
    }
    if (items_[static_cast<size_t>(i)].lockable &&
        lockRect(static_cast<size_t>(i)).adjusted(-3, -3, 3, 3)
            .contains(e->position())) {
        emit lockToggled(items_[static_cast<size_t>(i)].layerIndex);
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
    menu.addAction(QStringLiteral("Duplicate"),
                   [this, idx = it.layerIndex] {
                       emit duplicateRequested(idx, false);
                   });
    menu.addAction(QStringLiteral("Duplicate with new seed"),
                   [this, idx = it.layerIndex] {
                       emit duplicateRequested(idx, true);
                   });
    menu.addSeparator();
    menu.addAction(QStringLiteral("Remove"),
                   [this, idx = it.layerIndex] { emit removeRequested(idx); });
    menu.addAction(it.locked
                       ? QStringLiteral("Unlock render")
                       : QStringLiteral("Lock render here (bake below)"),
                   [this, idx = it.layerIndex] { emit lockToggled(idx); });
    menu.exec(e->globalPos());
}

} // namespace grain
