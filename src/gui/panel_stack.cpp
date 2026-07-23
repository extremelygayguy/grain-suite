#include "gui/panel_stack.h"

#include <QApplication>
#include <QEasingCurve>
#include <QMouseEvent>
#include <QPainter>
#include <QPropertyAnimation>
#include <QSettings>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <algorithm>

namespace grain {

// ----------------------------------------------------------- CollapsiblePanel

CollapsiblePanel::CollapsiblePanel(const QString& id, const QString& title,
                                   QWidget* body, PanelStack* stack)
    : QWidget(stack), id_(id), title_(title), body_(body), stack_(stack) {
    setAutoFillBackground(true); // stays opaque while floating during a drag
    setMouseTracking(true);
    setMinimumHeight(kHeader);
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

void CollapsiblePanel::setHovered(bool on) {
    if (hover_ == on) return;
    hover_ = on;
    update();
}

void CollapsiblePanel::setCollapsed(bool on, bool animate) {
    collapsed_ = on;
    anim_->stop();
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
    p.drawText(QRect(24, 0, w - 44, kHeader),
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
        if (stack_->beginDrag(this, pressPos_.y()))
            dragging_ = true;
        else
            armed_ = false; // can't start mid-settle; ignore until next press
    }
    if (dragging_) {
        stack_->updateDrag(
            stack_->mapFromGlobal(e->globalPosition().toPoint()));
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

void CollapsiblePanel::leaveEvent(QEvent* e) {
    if (!dragging_) setHovered(false);
    QWidget::leaveEvent(e);
}

// ------------------------------------------------------------------ PanelStack

PanelStack::PanelStack(const QString& settingsKey, QWidget* parent)
    : QWidget(parent), key_(settingsKey) {
    lay_ = new QVBoxLayout(this);
    lay_->setContentsMargins(0, 0, 0, 0);
    lay_->setSpacing(8);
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
    for (auto* p : panels_) // ids not in the saved order keep code order, last
        if (std::find(ordered.begin(), ordered.end(), p) == ordered.end())
            ordered.push_back(p);
    panels_ = ordered;
    relayout();
    for (auto* p : panels_) {
        const bool c =
            s.value(key_ + QStringLiteral("/collapsed/") + p->panelId(), false)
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
        s.setValue(key_ + QStringLiteral("/collapsed/") + p->panelId(),
                   p->isCollapsed());
}

bool PanelStack::beginDrag(CollapsiblePanel* p, int grabY) {
    // A prior drop is still settling (drag_/gap_ not yet cleared): refuse, so
    // the caller doesn't mark itself dragging and then drive the old panel.
    if (dropAnim_ && dropAnim_->state() == QAbstractAnimation::Running)
        return false;
    const int idx = indexOf(p);
    if (idx < 0) return false;
    drag_ = p;
    dragGrab_ = grabY;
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

void PanelStack::updateDrag(const QPoint& pos) {
    if (!drag_) return;
    int top = pos.y() - dragGrab_;
    top = std::clamp(top, 0, std::max(0, height() - drag_->height()));
    QRect g = drag_->geometry();
    g.moveTop(top);
    drag_->setGeometry(g);

    int idx = 0;
    for (auto* p : panels_)
        if (p->geometry().center().y() < pos.y()) ++idx;
    if (idx != dropIndex_) {
        lay_->removeWidget(gap_);
        lay_->insertWidget(idx, gap_);
        dropIndex_ = idx;
    }
}

void PanelStack::endDrag() {
    if (!drag_) return;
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
