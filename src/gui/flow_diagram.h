// The Signal Flow diagram IS the stack control: a live picture of the
// engine's routing that you edit directly.
//  - click a layer box to select it (its settings open below),
//  - drag a box up/down to reorder (insertion marker shows the drop),
//  - click the dot on a box to enable/disable the layer,
//  - right-click for enable/remove; Delete removes the selection.
// Drawing: green source rail; chain layers inline on the gray chain; tap
// layers on amber branches with sum-joins; input:composite layers as blue
// checkpoints that restart the rail.
#pragma once
#include <QWidget>
#include <vector>

namespace grain {

class FlowDiagram : public QWidget {
    Q_OBJECT
public:
    enum class Kind { Inline, Tap, Adjustment };
    struct Item {
        QString name;
        Kind kind = Kind::Inline;
        bool checkpoint = false; // input: composite — restarts the rail
        bool enabled = true;
        bool gated = false; // Blend If active: gate diamond on the output
        int layerIndex = -1; // index into the stack; -1 = decorative row
    };

    explicit FlowDiagram(QWidget* parent = nullptr);
    void setItems(std::vector<Item> items);
    void setSelectedLayer(int layerIndex);
    int selectedLayer() const { return selected_; }

    QSize sizeHint() const override;

signals:
    void layerSelected(int layerIndex);
    // Move layer `from` so it ends up at stack position `to`.
    void reorderRequested(int from, int to);
    void enableToggled(int layerIndex);
    void removeRequested(int layerIndex);

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void contextMenuEvent(QContextMenuEvent*) override;

private:
    QRectF boxRect(size_t i) const;   // layer box of item i
    QRectF dotRect(size_t i) const;   // enable dot of item i
    int itemAt(const QPointF& p) const; // item index or -1
    int insertionSlot(double y) const;  // 0..layerCount drop position
    int layerCount() const;

    std::vector<Item> items_;
    int selected_ = -1; // layerIndex
    // drag state
    int dragItem_ = -1;
    QPointF pressPos_;
    bool dragging_ = false;
    double dragY_ = 0.0;
};

} // namespace grain
