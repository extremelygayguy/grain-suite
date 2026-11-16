// Reorderable, collapsible tool-panel stack — the instrument-panel idiom
// (Sinar / Arca-Swiss / Kaiser). Each tool group is an engraved header bar
// over a body of controls:
//   * click a header to collapse the body to just the bar;
//   * drag a header to reshuffle the stack, with a short settle animation;
//   * order and collapsed state persist per panel id in QSettings, so the
//     column you arrange survives tab switches, rebuilds, and restarts.
// The stack itself carries no scroll; drop it inside a QScrollArea.
#pragma once
#include <QHash>
#include <QMetaObject>
#include <QString>
#include <QStringList>
#include <QWidget>
#include <vector>
#include <functional>

class QVBoxLayout;
class QPropertyAnimation;
class QToolButton;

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
    // Retitle in place — lets a panel whose contents change (the layer
    // editor) name what it is currently showing.
    void setTitle(const QString& t) {
        if (title_ == t) return;
        title_ = t;
        update();
    }
    void setResetAction(const QString& label, std::function<void()> action);
    bool isCollapsed() const { return collapsed_; }
    void setCollapsed(bool on, bool animate = true);
    void setHovered(bool on); // the stack marks the panel under a live drag
    // Cross-column support: a panel can be re-homed into another stack, and a
    // locked panel refuses to leave its column (e.g. RAW DEVELOPMENT).
    void setStack(PanelStack* s) { stack_ = s; }
    void setCrossColumnLocked(bool on) { crossLocked_ = on; }
    bool isCrossColumnLocked() const { return crossLocked_; }

    static constexpr int kHeader = 26; // header bar height, px

signals:
    void collapsedChanged();

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void contextMenuEvent(QContextMenuEvent*) override;
    void leaveEvent(QEvent*) override;

private:
    bool inHeader(const QPoint& p) const { return p.y() < kHeader; }

    QToolButton* resetButton_ = nullptr;
    QMetaObject::Connection resetConnection_;
    QString id_, title_;
    QWidget* body_ = nullptr;
    PanelStack* stack_ = nullptr;
    QPropertyAnimation* anim_ = nullptr;
    bool collapsed_ = false;
    bool hover_ = false;
    QPoint pressPos_;
    bool armed_ = false;   // left button down inside the header
    bool dragging_ = false;
    bool crossLocked_ = false; // may not be dragged into another column
};

class PanelStack : public QWidget {
    Q_OBJECT
public:
    explicit PanelStack(const QString& settingsKey, QWidget* parent = nullptr);
    ~PanelStack() override;

    // Add a panel in code order; call applySavedState() once all are added.
    CollapsiblePanel* addPanel(const QString& id, const QString& title,
                               QWidget* body);
    void applySavedState();   // reorder + collapse per QSettings
    void persistCollapsed();  // write every panel's collapsed flag
    void persistOrder();      // write this stack's panel order

    // Cross-column support (all optional; a stack that never opts in behaves
    // exactly as a standalone single-column stack, so LRE is unaffected).
    //  * setCollapseKey lets sibling stacks share one collapse namespace, so a
    //    panel dragged between them keeps its collapsed flag.
    //  * joinDragGroup registers this stack so a header dragged out of it can
    //    be dropped into any peer in the same group.
    //  * setDropZone gives the hit-test a stable rectangle (typically the
    //    enclosing scroll viewport) even when the stack itself is empty.
    void setCollapseKey(const QString& key) { collapseKey_ = key; }
    void joinDragGroup(const QString& group);
    void setDropZone(QWidget* zone) { dropZone_ = zone; }
    CollapsiblePanel* adoptPanel(CollapsiblePanel* p, int index);
    // Destroys the panel with this id (and its body) if this stack holds it.
    // Lets a caller refresh some panels while others live on across rebuilds.
    void removePanel(const QString& id);
    CollapsiblePanel* panelById(const QString& id) const;
    QStringList panelOrder() const;
    bool hasPeers() const { return !peers().empty(); }
    // Move a panel from this stack into the first peer column (appends it).
    void moveToOtherColumn(CollapsiblePanel* p);

    // Drag protocol, driven by a panel's header.
    // beginDrag returns false if a drag cannot start right now (a prior drop
    // is still animating); the caller must then not treat itself as dragging.
    // grab is the press point in the panel's local coords (the cursor offset
    // held constant while the panel floats).
    bool beginDrag(CollapsiblePanel* p, QPoint grab);
    void updateDrag(const QPoint& globalPos); // GLOBAL coords (cross-column)
    void endDrag();

private:
    int indexOf(CollapsiblePanel* p) const;
    void relayout();          // re-add panels to the layout in panels_ order

    // Cross-column helpers.
    std::vector<PanelStack*> peers() const;
    PanelStack* stackUnder(const QPoint& globalPos);
    int dropIndexAt(const QPoint& globalPos) const;
    void openForeignGap(int height, int index); // gap for an incoming panel
    void closeForeignGap();
    static QHash<QString, std::vector<PanelStack*>>& groups();

    QVBoxLayout* lay_ = nullptr;
    std::vector<CollapsiblePanel*> panels_;
    QString key_;
    QString collapseKey_;      // namespace for "/collapsed/<id>" (defaults key_)
    QString group_;            // drag group this stack belongs to (or empty)
    QWidget* dropZone_ = nullptr;

    // Live-drag state.
    CollapsiblePanel* drag_ = nullptr;
    QWidget* gap_ = nullptr;
    int dragGrab_ = 0;  // cursor y-offset within the panel header
    int dropIndex_ = -1;
    QPropertyAnimation* dropAnim_ = nullptr;
    QMetaObject::Connection dropConn_;

    // Placeholder shown in a PEER stack while a panel hovers over it.
    QWidget* foreignGap_ = nullptr;
    int foreignIndex_ = -1;
    QPoint lastGlobal_;
};

} // namespace grain
