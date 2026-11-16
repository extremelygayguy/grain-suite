// The Signal Flow diagram IS the stack control: a live picture of the
// engine's routing that you edit directly.
//  - click a layer box to select it (its settings open below),
//  - drag a box up/down to reorder (insertion marker shows the drop),
//  - click the dot on a box to enable/disable the layer,
//  - right-click for enable/remove; Delete removes the selection.
// Drawing (per design/components/flow-diagram.html): one vertical spine
// with every stage centered on it — green source at the top, salmon output
// at the foot, grey arrowed segments between. Taps loop out right on amber
// branches and rejoin at a "+" sum; input:composite stages are blue boxes
// labelled "· composite"; a Blend If gate is a teal diamond on the spine.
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
        bool locked = false;   // render below is baked to a checkpoint file
        bool lockable = false; // shows the lock control (expensive layers)
        int layerIndex = -1; // index into the stack; -1 = decorative row
    };

    explicit FlowDiagram(QWidget* parent = nullptr);
    void setItems(std::vector<Item> items);
    // The source stage shows the loaded file: name + vitals ("12000 × 8400
    // · 100.8 MP · 16-bit"). Empty name reverts to the generic label.
    void setSource(const QString& name, const QString& info);
    void setSelectedLayer(int layerIndex);
    int selectedLayer() const { return selected_; }

    QSize sizeHint() const override;

signals:
    void layerSelected(int layerIndex);
    // Move layer `from` so it ends up at stack position `to`.
    void reorderRequested(int from, int to);
    void enableToggled(int layerIndex);
    void removeRequested(int layerIndex);
    void lockToggled(int layerIndex);
    // Copy a layer above itself; reseed = give the copy a fresh seed so
    // it lays down a different draw of the same texture.
    void duplicateRequested(int layerIndex, bool reseed);

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void contextMenuEvent(QContextMenuEvent*) override;

private:
    double spineX() const;
    QRectF boxRect(size_t i) const;   // layer box of item i
    QRectF dotRect(size_t i) const;   // enable dot of item i
    QRectF delRect(size_t i) const;   // × remove control, right edge
    QRectF lockRect(size_t i) const;  // bake lock control, right edge
    int itemAt(const QPointF& p) const; // item index or -1
    int insertionSlot(double y) const;  // 0..layerCount drop position
    int layerCount() const;

    std::vector<Item> items_;
    QString sourceName_ = QStringLiteral("source image");
    QString sourceInfo_;
    int selected_ = -1; // layerIndex
    // drag state
    int dragItem_ = -1;
    QPointF pressPos_;
    bool dragging_ = false;
    double dragY_ = 0.0;
};

} // namespace grain
