// A live output histogram: RGB overlay plus Red/Green/Blue channel tabs.
// Same setHistograms API as the Levels/Curve editors, but self-contained and
// resizable — it computes its draw rect from the current geometry so it
// reflows when the panel is dragged larger or smaller.
#pragma once
#include <QWidget>
#include <array>
#include <vector>

class QTabBar;

namespace grain {

class HistogramPanel : public QWidget {
public:
    explicit HistogramPanel(QWidget* parent = nullptr);

    // hist[0]=luma, 1..3 = R,G,B; arbitrary bin count, values 0..1.
    void setHistograms(const std::array<std::vector<float>, 4>& hist);

protected:
    void paintEvent(QPaintEvent*) override;

private:
    QTabBar* tabs_;
    std::array<std::vector<float>, 4> hist_;
    int channel_ = 0; // 0 = RGB overlay, 1..3 = R,G,B
};

} // namespace grain
