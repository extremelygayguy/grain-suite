#include "gui/histogram_panel.h"

#include <QPainter>
#include <QPainterPath>
#include <QTabBar>
#include <QVBoxLayout>

namespace grain {

namespace {
const QColor kChannelColor[4] = {QColor(200, 200, 205), QColor(235, 90, 80),
                                 QColor(110, 210, 110), QColor(110, 140, 245)};

void drawHistogram(QPainter& p, const QRect& r, const std::vector<float>& h,
                   const QColor& color, bool fill) {
    if (h.empty()) return;
    QPainterPath path;
    path.moveTo(r.left(), r.bottom());
    const int n = static_cast<int>(h.size());
    for (int i = 0; i < n; ++i) {
        double x = r.left() + (static_cast<double>(i) + 0.5) / n * r.width();
        double y = r.bottom() - h[static_cast<size_t>(i)] * (r.height() - 6);
        path.lineTo(x, y);
    }
    path.lineTo(r.right(), r.bottom());
    if (fill) {
        QColor fc = color;
        fc.setAlpha(70);
        p.fillPath(path, fc);
    }
    p.setPen(QPen(color, 1.0));
    p.setBrush(Qt::NoBrush);
    p.drawPath(path);
}
} // namespace

HistogramPanel::HistogramPanel(QWidget* parent) : QWidget(parent) {
    for (auto& h : hist_) h.assign(128, 0.0f);
    tabs_ = new QTabBar;
    tabs_->setDocumentMode(true);
    tabs_->setExpanding(false);
    for (const char* n : {"RGB", "R", "G", "B"})
        tabs_->addTab(QString::fromUtf8(n));
    QObject::connect(tabs_, &QTabBar::currentChanged, this, [this](int i) {
        channel_ = i;
        update();
    });
    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(6, 4, 6, 6);
    lay->addWidget(tabs_);
    lay->addStretch(1); // the histogram paints over this reserved space
    setMinimumHeight(120);
}

void HistogramPanel::setHistograms(
    const std::array<std::vector<float>, 4>& hist) {
    hist_ = hist;
    update();
}

void HistogramPanel::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    // Draw below the tab bar, using the live geometry so it reflows on resize.
    QRect r = contentsRect();
    r.setTop(tabs_->geometry().bottom() + 4);
    if (r.height() < 8 || r.width() < 8) return;

    p.fillRect(r, QColor(24, 24, 26));
    p.setPen(QColor(60, 60, 64));
    p.drawRect(r.adjusted(0, 0, -1, -1));

    if (channel_ == 0) {
        // RGB overlay: each colour channel, filled and additive.
        for (int c = 1; c <= 3; ++c)
            drawHistogram(p, r, hist_[static_cast<size_t>(c)],
                          kChannelColor[c], true);
    } else {
        drawHistogram(p, r, hist_[static_cast<size_t>(channel_)],
                      kChannelColor[channel_], true);
    }
}

} // namespace grain
