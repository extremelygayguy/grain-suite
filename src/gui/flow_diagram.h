// Live signal-flow diagram: a read-only picture of exactly what the engine
// does with the current stack. Drawn vertically to mirror the layer list:
//  - a source "rail" on the left (the image, or the latest checkpoint),
//  - chain layers sit inline on the chain line (they read/modify the
//    running composite),
//  - tap layers hang off the rail with an arrow in (they render from the
//    rail's image and their result sums into the chain),
//  - a layer set to input:composite draws as a checkpoint: the chain is
//    materialized and becomes the new rail.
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
    };

    explicit FlowDiagram(QWidget* parent = nullptr);
    void setItems(std::vector<Item> items);

    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent*) override;

private:
    std::vector<Item> items_;
};

} // namespace grain
