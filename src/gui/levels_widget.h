// Histogram-backed levels editor: RGB/Red/Green/Blue channel tabs,
// draggable input black/mid/white handles below the histogram, output
// black/white handles above it (with mapping lines), plus numeric boxes.
#pragma once
#include <QWidget>
#include <array>
#include <vector>

class QTabBar;
class QSpinBox;
class QDoubleSpinBox;

namespace grain {

class LevelsWidget : public QWidget {
    Q_OBJECT
public:
    struct Values {
        double inBlack = 0.0;
        double inWhite = 1.0;
        double gamma = 1.0; // mid handle
        double outBlack = 0.0;
        double outWhite = 1.0;
        bool isIdentity() const {
            return inBlack == 0.0 && inWhite == 1.0 && gamma == 1.0 &&
                   outBlack == 0.0 && outWhite == 1.0;
        }
    };

    explicit LevelsWidget(QWidget* parent = nullptr);

    // hist[0]=luma, 1..3 = R,G,B; arbitrary bin count, values 0..1.
    void setHistograms(const std::array<std::vector<float>, 4>& hist);
    // channel: 0 = RGB master, 1..3 = R,G,B
    void setValues(int channel, const Values& v);
    Values values(int channel) const { return vals_[channel]; }
    void resetAll();
    // Single-channel mode (Tile Studio's gray pipeline): collapses the
    // channel tabs to one "Gray" tab; only channel 0 is meaningful.
    void setMonochrome();

signals:
    void valuesChanged();

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;

private:
    enum class Handle { None, InBlack, Mid, InWhite, OutBlack, OutWhite };
    QRect histRect() const;
    Handle hitTest(const QPointF& p) const;
    void syncSpins();
    void spinChanged();

    QTabBar* tabs_;
    QSpinBox* outB_;
    QSpinBox* outW_;
    QSpinBox* inB_;
    QDoubleSpinBox* mid_;
    QSpinBox* inW_;
    std::array<std::vector<float>, 4> hist_;
    Values vals_[4];
    int channel_ = 0;
    Handle drag_ = Handle::None;
    bool syncing_ = false;
};

} // namespace grain
