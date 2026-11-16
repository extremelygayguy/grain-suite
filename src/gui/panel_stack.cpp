#include "gui/panel_stack.h"

#include <QApplication>
#include <QContextMenuEvent>
#include <QEasingCurve>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPropertyAnimation>
#include <QSettings>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <QToolButton>
#include <QResizeEvent>
#include <algorithm>

namespace grain {

// ----------------------------------------------------------- CollapsiblePanel

CollapsiblePanel::CollapsiblePanel(const QString& id, const QString& title,
                                   QWidget* body, PanelStack* stack)
    : QWidget(stack), id_(id), title_(title), body_(body), stack_(stack) {
    setAutoFillBackground(true); // stays opaque while floating during a drag
    setMouseTracking(true);
    // No permanent minimumHeight: pinning it to kHeader would make
    // qSmartMinSize report 26px as every panel's minimum, so an enclosing
    // QScrollArea (widgetResizable) squishes tall bodies toward the header
    // instead of scrolling. The collapse path sets the minimum to kHeader
    // only while collapsed (see setCollapsed); expanded panels report their
    // real content minimum so the column scrolls.
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(8, kHeader + 4, 8, 10);
    v->setSpacing(0);
    if (body_) {
        body_->setParent(this);
        v->addWidget(body_);
    }
    // Collapse animates the panel's own height cap, clipping the body away
    // to leave only the header bar.
    anim_ = new QPropertyAnimation(this, "maximumHeight", this);
    anim_->setDuration(150);
    anim_->setEasingCurve(QEasingCurve::OutCubic);
    connect(anim_, &QPropertyAnimation::finished, this, [this] {
        if (!collapsed_) setMaximumHeight(QWIDGETSIZE_MAX);
    });
}

void CollapsiblePanel::setResetAction(const QString& label, std::function<void()> action) {
    if (!resetButton_) {
        resetButton_ = new QToolButton(this);
        resetButton_->setObjectName(QStringLiteral("resetSection_") + id_);
        resetButton_->setAutoRaise(true);
        resetButton_->setFixedSize(24, 24);
        resetButton_->setIconSize(QSize(16, 16));
        resetButton_->setStyleSheet(QStringLiteral("QToolButton { padding:0; border:none; }"));
        QPixmap image(32, 32);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(QColor(190,190,190), 2.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawArc(QRectF(7,7,18,18), 135*16, -300*16);
        QPolygonF arrow;
        arrow << QPointF(7,5) << QPointF(7,12) << QPointF(14,12);
        painter.drawPolyline(arrow);
        painter.end();
        resetButton_->setIcon(QIcon(image));
    }
    disconnect(resetConnection_);
    resetButton_->setToolTip(label);
    resetButton_->setAccessibleName(label);
    resetButton_->move(width()-50, 1);
    resetButton_->setVisible(bool(action));
    if (action) resetConnection_ = connect(resetButton_, &QToolButton::clicked, this,
                                           [action] { action(); });
}

void CollapsiblePanel::resizeEvent(QResizeEvent* e) {
    QWidget::resizeEvent(e);
    if (resetButton_) resetButton_->move(width()-50, 1);
}

void CollapsiblePanel::setHovered(bool on) {
    if (hover_ == on) return;
    hover_ = on;
    update();
}

void CollapsiblePanel::setCollapsed(bool on, bool animate) {
    collapsed_ = on;
    anim_->stop();
    // Collapsed => pin min==max==kHeader (bar only); expanded => release the
    // minimum so the body governs and an enclosing scroll area can scroll.
    setMinimumHeight(on ? kHeader : 0);
    if (!animate) {
        setMaximumHeight(on ? kHeader : QWIDGETSIZE_MAX);
        updateGeometry();
        update();
        emit collapsedChanged();
        return;
    }
    anim_->setStartValue(height());
    anim_->setEndValue(on ? kHeader : sizeHint().height());
    anim_->start();
    update();
    emit collapsedChanged();
}

void CollapsiblePanel::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const int w = width();
    const int cy = kHeader / 2;

    // Flat header (no gradient) with a single hairline underline — the same
    // clean section rule as before, just now draggable/collapsible.
    p.fillRect(QRect(0, 0, w, kHeader), palette().color(QPalette::Window));
    p.setPen(QColor(0x33, 0x33, 0x33));
    p.drawLine(0, kHeader - 1, w, kHeader - 1);

    const QColor accent(0xf5, 0x81, 0x1f); // the hot orange, restored
    const QColor grey(150, 150, 150);

    // Disclosure chevron (down = open, right = collapsed); orange on hover.
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setBrush(hover_ ? accent : grey);
    p.setPen(Qt::NoPen);
    const int cx = 11;
    QPolygonF tri;
    if (collapsed_)
        tri << QPointF(cx - 3, cy - 4) << QPointF(cx + 3, cy)
            << QPointF(cx - 3, cy + 4);
    else
        tri << QPointF(cx - 4, cy - 3) << QPointF(cx + 4, cy - 3)
            << QPointF(cx, cy + 3);
    p.drawPolygon(tri);

    // Section title in the hot orange (DIN Engschrift), as it was.
    QFont f(QStringLiteral("DIN Engschrift Std"));
    f.setPixelSize(15);
    p.setFont(f);
    p.setPen(accent);
    p.drawText(QRect(24, 0, w - (resetButton_ && !resetButton_->isHidden() ? 78 : 44), kHeader),
               Qt::AlignVCenter | Qt::AlignLeft, title_);

    // Faint drag grip at the right; brighter on hover.
    p.setRenderHint(QPainter::Antialiasing, false);
    p.setPen(QColor(150, 150, 150, hover_ ? 170 : 90));
    for (int i = 0; i < 3; ++i) {
        const int y = cy - 4 + i * 4;
        p.drawLine(w - 20, y, w - 9, y);
    }
}

void CollapsiblePanel::mousePressEvent(QMouseEvent* e) {
    if (e->button() == Qt::LeftButton && inHeader(e->position().toPoint())) {
        pressPos_ = e->position().toPoint();
        armed_ = true;
        dragging_ = false;
        e->accept();
        return;
    }
    QWidget::mousePressEvent(e);
}

void CollapsiblePanel::mouseMoveEvent(QMouseEvent* e) {
    if (armed_ && !dragging_ &&
        (e->position().toPoint() - pressPos_).manhattanLength() >
            QApplication::startDragDistance()) {
        if (stack_->beginDrag(this, pressPos_))
            dragging_ = true;
        else
            armed_ = false; // can't start mid-settle; ignore until next press
    }
    if (dragging_) {
        stack_->updateDrag(e->globalPosition().toPoint());
        e->accept();
        return;
    }
    QWidget::mouseMoveEvent(e);
}

void CollapsiblePanel::mouseReleaseEvent(QMouseEvent* e) {
    if (dragging_) {
        dragging_ = false;
        armed_ = false;
        stack_->endDrag();
        e->accept();
        return;
    }
    if (armed_ && inHeader(e->position().toPoint())) {
        armed_ = false;
        setCollapsed(!collapsed_);
        e->accept();
        return;
    }
    armed_ = false;
    QWidget::mouseReleaseEvent(e);
}

void CollapsiblePanel::contextMenuEvent(QContextMenuEvent* e) {
    QMenu m(this);
    m.addAction(collapsed_ ? QStringLiteral("Expand") : QStringLiteral("Collapse"),
                this, [this] { setCollapsed(!collapsed_); });
    if (stack_ && stack_->hasPeers() && !crossLocked_)
        m.addAction(QStringLiteral("Move to Other Column"), this,
                    [this] { stack_->moveToOtherColumn(this); });
    m.exec(e->globalPos());
    e->accept();
}

void CollapsiblePanel::leaveEvent(QEvent* e) {
    if (!dragging_) setHovered(false);
    QWidget::leaveEvent(e);
}

// ------------------------------------------------------------------ PanelStack

PanelStack::PanelStack(const QString& settingsKey, QWidget* parent)
    : QWidget(parent), key_(settingsKey), collapseKey_(settingsKey) {
    lay_ = new QVBoxLayout(this);
    lay_->setContentsMargins(0, 0, 0, 0);
    lay_->setSpacing(8);
}

PanelStack::~PanelStack() {
    if (!group_.isEmpty()) {
        auto& v = groups()[group_];
        v.erase(std::remove(v.begin(), v.end(), this), v.end());
    }
}

QHash<QString, std::vector<PanelStack*>>& PanelStack::groups() {
    static QHash<QString, std::vector<PanelStack*>> g;
    return g;
}

void PanelStack::joinDragGroup(const QString& group) {
    group_ = group;
    auto& v = groups()[group];
    if (std::find(v.begin(), v.end(), this) == v.end()) v.push_back(this);
}

std::vector<PanelStack*> PanelStack::peers() const {
    std::vector<PanelStack*> r;
    if (group_.isEmpty()) return r;
    for (auto* s : groups().value(group_))
        if (s != this) r.push_back(s);
    return r;
}

CollapsiblePanel* PanelStack::panelById(const QString& id) const {
    for (auto* p : panels_)
        if (p->panelId() == id) return p;
    return nullptr;
}

QStringList PanelStack::panelOrder() const {
    QStringList ids;
    for (auto* p : panels_) ids << p->panelId();
    return ids;
}

void PanelStack::removePanel(const QString& id) {
    for (size_t i = 0; i < panels_.size(); ++i) {
        if (panels_[i]->panelId() != id) continue;
        CollapsiblePanel* p = panels_[i];
        panels_.erase(panels_.begin() + i);
        lay_->removeWidget(p);
        delete p; // takes its body with it
        return;
    }
}

void PanelStack::moveToOtherColumn(CollapsiblePanel* p) {
    if (!p || p->isCrossColumnLocked()) return;
    const auto ps = peers();
    if (ps.empty()) return;
    const int idx = indexOf(p);
    if (idx < 0) return;
    PanelStack* dst = ps.front();
    lay_->removeWidget(p);
    panels_.erase(panels_.begin() + idx);
    dst->adoptPanel(p, static_cast<int>(dst->panels_.size()));
    persistOrder();
    dst->persistOrder();
}

CollapsiblePanel* PanelStack::addPanel(const QString& id, const QString& title,
                                       QWidget* body) {
    auto* p = new CollapsiblePanel(id, title, body, this);
    panels_.push_back(p);
    lay_->addWidget(p);
    connect(p, &CollapsiblePanel::collapsedChanged, this,
            [this] { persistCollapsed(); });
    return p;
}

int PanelStack::indexOf(CollapsiblePanel* p) const {
    for (size_t i = 0; i < panels_.size(); ++i)
        if (panels_[i] == p) return static_cast<int>(i);
    return -1;
}

void PanelStack::relayout() {
    for (auto* p : panels_) lay_->removeWidget(p);
    for (auto* p : panels_) lay_->addWidget(p);
}

void PanelStack::applySavedState() {
    QSettings s;
    const QStringList order =
        s.value(key_ + QStringLiteral("/order")).toStringList();
    std::vector<CollapsiblePanel*> ordered;
    for (const QString& id : order)
        for (auto* p : panels_)
            if (p->panelId() == id &&
                std::find(ordered.begin(), ordered.end(), p) == ordered.end())
                ordered.push_back(p);
    // Ids absent from the saved order (e.g. the conditional RAW panel, which
    // isn't present when the last reorder was saved) are spliced in next to
    // their code-order predecessor rather than dumped at the very bottom.
    for (size_t i = 0; i < panels_.size(); ++i) {
        CollapsiblePanel* p = panels_[i];
        if (std::find(ordered.begin(), ordered.end(), p) != ordered.end())
            continue;
        size_t at = 0;
        for (size_t j = i; j > 0; --j) {
            auto it = std::find(ordered.begin(), ordered.end(), panels_[j - 1]);
            if (it != ordered.end()) {
                at = static_cast<size_t>(it - ordered.begin()) + 1;
                break;
            }
        }
        ordered.insert(ordered.begin() + at, p);
    }
    panels_ = ordered;
    relayout();
    for (auto* p : panels_) {
        const bool c =
            s.value(collapseKey_ + QStringLiteral("/collapsed/") + p->panelId(),
                    false)
                .toBool();
        // Block collapsedChanged: it feeds persistCollapsed (which rewrites
        // every panel), so an unblocked restore of n panels would issue
        // O(n^2) QSettings writes just re-storing the values we just read.
        const QSignalBlocker block(p);
        p->setCollapsed(c, /*animate=*/false);
    }
}

void PanelStack::persistOrder() {
    QStringList ids;
    for (auto* p : panels_) ids << p->panelId();
    QSettings().setValue(key_ + QStringLiteral("/order"), ids);
}

void PanelStack::persistCollapsed() {
    QSettings s;
    for (auto* p : panels_)
        s.setValue(collapseKey_ + QStringLiteral("/collapsed/") + p->panelId(),
                   p->isCollapsed());
}

CollapsiblePanel* PanelStack::adoptPanel(CollapsiblePanel* p, int index) {
    p->setParent(this);
    p->setStack(this);
    // Re-home the collapse-persist wiring to this stack (addPanel bound it to
    // the origin stack, whose panels_ no longer contains p). Without this a
    // moved panel's collapse toggle would be written by a stack that can't see
    // it, so the flag would never persist.
    disconnect(p, &CollapsiblePanel::collapsedChanged, nullptr, nullptr);
    connect(p, &CollapsiblePanel::collapsedChanged, this,
            [this] { persistCollapsed(); });
    const int at = std::clamp(index, 0, static_cast<int>(panels_.size()));
    panels_.insert(panels_.begin() + at, p);
    relayout();
    p->show();
    p->updateGeometry();
    persistCollapsed(); // record the moved panel's current flag immediately
    return p;
}

int PanelStack::dropIndexAt(const QPoint& globalPos) const {
    const QPoint lp = mapFromGlobal(globalPos);
    int idx = 0;
    for (auto* p : panels_)
        if (p->geometry().center().y() < lp.y()) ++idx;
    return idx;
}

PanelStack* PanelStack::stackUnder(const QPoint& globalPos) {
    auto inZone = [&](PanelStack* s) {
        QWidget* z = s->dropZone_ ? s->dropZone_ : s;
        if (!z->isVisible()) return false;
        return QRect(z->mapToGlobal(QPoint(0, 0)), z->size()).contains(globalPos);
    };
    if (inZone(this)) return this;
    for (auto* s : peers())
        if (inZone(s)) return s;
    return this;
}

void PanelStack::openForeignGap(int height, int index) {
    if (!foreignGap_) foreignGap_ = new QWidget(this);
    const int at = std::clamp(index, 0, static_cast<int>(panels_.size()));
    if (foreignIndex_ != at || foreignGap_->parentWidget() != this) {
        lay_->removeWidget(foreignGap_);
        foreignGap_->setFixedHeight(height);
        lay_->insertWidget(at, foreignGap_);
        foreignGap_->show();
        foreignIndex_ = at;
    }
}

void PanelStack::closeForeignGap() {
    if (foreignGap_) {
        lay_->removeWidget(foreignGap_);
        foreignGap_->deleteLater();
        foreignGap_ = nullptr;
    }
    foreignIndex_ = -1;
}

bool PanelStack::beginDrag(CollapsiblePanel* p, QPoint grab) {
    // A prior drop is still settling (drag_/gap_ not yet cleared): refuse, so
    // the caller doesn't mark itself dragging and then drive the old panel.
    if (dropAnim_ && dropAnim_->state() == QAbstractAnimation::Running)
        return false;
    const int idx = indexOf(p);
    if (idx < 0) return false;
    drag_ = p;
    dragGrab_ = grab.y();
    const QRect start = p->geometry();

    lay_->removeWidget(p);
    panels_.erase(panels_.begin() + idx);
    gap_ = new QWidget(this);
    gap_->setFixedHeight(start.height());
    lay_->insertWidget(idx, gap_);
    dropIndex_ = idx;

    p->setHovered(true);
    p->raise();
    p->setGeometry(start);
    return true;
}

void PanelStack::updateDrag(const QPoint& globalPos) {
    if (!drag_) return;
    lastGlobal_ = globalPos;
    const QPoint pos = mapFromGlobal(globalPos);

    // The floating panel tracks the cursor within its own column.
    int top = pos.y() - dragGrab_;
    top = std::clamp(top, 0, std::max(0, height() - drag_->height()));
    QRect g = drag_->geometry();
    g.moveTop(top);
    drag_->setGeometry(g);

    // Single-stack (LRE) or a panel that can't leave its column, or the cursor
    // still over this column: keep the in-column reorder gap behaviour.
    if (group_.isEmpty() || drag_->isCrossColumnLocked() ||
        stackUnder(globalPos) == this) {
        for (auto* s : peers()) s->closeForeignGap();
        if (gap_) gap_->setFixedHeight(drag_->height());
        int idx = 0;
        for (auto* p : panels_)
            if (p->geometry().center().y() < pos.y()) ++idx;
        if (idx != dropIndex_) {
            lay_->removeWidget(gap_);
            lay_->insertWidget(idx, gap_);
            dropIndex_ = idx;
        }
        return;
    }

    // The cursor is over a peer column: collapse our own gap and show a
    // placeholder in the target where the panel would land on release.
    PanelStack* target = stackUnder(globalPos);
    if (gap_) gap_->setFixedHeight(0);
    for (auto* s : peers())
        if (s != target) s->closeForeignGap();
    target->openForeignGap(drag_->height(), target->dropIndexAt(globalPos));
}

void PanelStack::endDrag() {
    if (!drag_) return;

    // Cross-column drop: the cursor was released over a peer column. Reparent
    // the panel into that stack (adoptPanel handles the reparent + re-homes
    // the collapse wiring), then persist both columns' orders.
    if (!group_.isEmpty() && !drag_->isCrossColumnLocked()) {
        PanelStack* dst = stackUnder(lastGlobal_);
        if (dst && dst != this) {
            CollapsiblePanel* moved = drag_;
            const int at =
                dst->foreignIndex_ < 0 ? static_cast<int>(dst->panels_.size())
                                       : dst->foreignIndex_;
            lay_->removeWidget(gap_);
            delete gap_;
            gap_ = nullptr;
            drag_ = nullptr;
            dropIndex_ = -1;
            dst->closeForeignGap();
            dst->adoptPanel(moved, at);
            moved->setHovered(false);
            persistOrder();
            dst->persistOrder();
            return;
        }
        for (auto* s : peers()) s->closeForeignGap();
    }

    // In-column drop: animate the floating panel into the gap.
    CollapsiblePanel* p = drag_;
    const int idx = dropIndex_;
    const QRect target = gap_->geometry();

    if (!dropAnim_) {
        dropAnim_ = new QPropertyAnimation(this);
        dropAnim_->setDuration(140);
        dropAnim_->setEasingCurve(QEasingCurve::OutCubic);
        dropAnim_->setPropertyName("geometry");
    }
    dropAnim_->stop();
    dropAnim_->setTargetObject(p);
    dropAnim_->setStartValue(p->geometry());
    dropAnim_->setEndValue(target);
    QObject::disconnect(dropConn_);
    dropConn_ = connect(dropAnim_, &QPropertyAnimation::finished, this,
                        [this, p, idx] {
                            lay_->removeWidget(gap_);
                            delete gap_;
                            gap_ = nullptr;
                            panels_.insert(panels_.begin() + idx, p);
                            relayout();
                            p->setHovered(false);
                            drag_ = nullptr;
                            persistOrder();
                        });
    dropAnim_->start();
}

} // namespace grain
