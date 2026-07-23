// Reorderable, collapsible tool-panel stack — the instrument-panel idiom
// (Sinar / Arca-Swiss / Kaiser). Each tool group is an engraved header bar
// over a body of controls:
//   * click a header to collapse the body to just the bar;
//   * drag a header to reshuffle the stack, with a short settle animation;
//   * order and collapsed state persist per panel id in QSettings, so the
//     column you arrange survives tab switches, rebuilds, and restarts.
// The stack itself carries no scroll; drop it inside a QScrollArea.
#pragma once
#include <QMetaObject>
#include <QString>
#include <QWidget>
#include <vector>

class QVBoxLayout;
class QPropertyAnimation;

namespace grain {

class PanelStack;

// One section. Constructed via PanelStack::addPanel — not meant to stand
// alone. The top `kHeader` px are the painted, draggable header; the body
// widget lives below it.
class CollapsiblePanel : public QWidget {
    Q_OBJECT
public:
    CollapsiblePanel(const QString& id, const QString& title, QWidget* body,
                     PanelStack* stack);

    QString panelId() const { return id_; }
    bool isCollapsed() const { return collapsed_; }
    void setCollapsed(bool on, bool animate = true);
    void setHovered(bool on); // the stack marks the panel under a live drag

    static constexpr int kHeader = 26; // header bar height, px

signals:
    void collapsedChanged();

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void leaveEvent(QEvent*) override;

private:
    bool inHeader(const QPoint& p) const { return p.y() < kHeader; }

    QString id_, title_;
    QWidget* body_ = nullptr;
    PanelStack* stack_ = nullptr;
    QPropertyAnimation* anim_ = nullptr;
    bool collapsed_ = false;
    bool hover_ = false;
    QPoint pressPos_;
    bool armed_ = false;   // left button down inside the header
    bool dragging_ = false;
};

class PanelStack : public QWidget {
    Q_OBJECT
public:
    explicit PanelStack(const QString& settingsKey, QWidget* parent = nullptr);

    // Add a panel in code order; call applySavedState() once all are added.
    CollapsiblePanel* addPanel(const QString& id, const QString& title,
                               QWidget* body);
    void applySavedState();   // reorder + collapse per QSettings
    void persistCollapsed();  // write every panel's collapsed flag

    // Drag protocol, driven by a panel's header (positions in stack coords).
    // beginDrag returns false if a drag cannot start right now (a prior drop
    // is still animating); the caller must then not treat itself as dragging.
    bool beginDrag(CollapsiblePanel* p, int grabY);
    void updateDrag(const QPoint& stackPos);
    void endDrag();

private:
    int indexOf(CollapsiblePanel* p) const;
    void relayout();          // re-add panels to the layout in panels_ order
    void persistOrder();

    QVBoxLayout* lay_ = nullptr;
    std::vector<CollapsiblePanel*> panels_;
    QString key_;

    // Live-drag state.
    CollapsiblePanel* drag_ = nullptr;
    QWidget* gap_ = nullptr;
    int dragGrab_ = 0;
    int dropIndex_ = -1;
    QPropertyAnimation* dropAnim_ = nullptr;
    QMetaObject::Connection dropConn_;
};

} // namespace grain
