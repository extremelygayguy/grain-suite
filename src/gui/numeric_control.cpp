#include "gui/numeric_control.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLineEdit>
#include <QLocale>
#include <QMouseEvent>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QSignalBlocker>
#include <QSlider>
#include <QStyle>
#include <QStyleOptionSlider>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <climits>
#include <functional>

#include "core/numeric_control.h"
#include "core/numeric_edit.h"

namespace grain {

namespace {

// The one explicit locale adapter: the active decimal separator if it is a
// single ASCII character, else '.'. numeric_edit accepts exactly this one.
char decimalSeparator() {
    const QString p = QLocale().decimalPoint();
    if (p.size() == 1 && p[0].unicode() < 128) return p[0].toLatin1();
    return '.';
}

struct Modifiers {
    bool shift, option;
};

Modifiers modifiersOf(const QKeyEvent* k) {
    return {bool(k->modifiers() & Qt::ShiftModifier),
            bool(k->modifiers() & Qt::AltModifier)}; // Option on macOS
}

// Slider whose mouse and keyboard handling is routed entirely through the
// controller, so the click jump, drag and key steps all use one integer tick
// mapping instead of QAbstractSlider's own stepping.
class TickSlider : public QSlider {
public:
    struct Hooks {
        std::function<void()> begin;
        std::function<void(int64_t /*pos*/, int64_t /*span*/)> live;
        std::function<void()> end;
        std::function<void(int /*dir*/, bool /*shift*/, bool /*option*/)> nudge;
        std::function<void(bool /*toMax*/)> jumpToEnd;
    };

    TickSlider(Hooks hooks) : QSlider(Qt::Horizontal), hooks_(std::move(hooks)) {
        // Our mouse override skips QSlider's own press handling, so make
        // sure a click still gives the slider keyboard focus.
        setFocusPolicy(Qt::StrongFocus);
    }

protected:
    void mousePressEvent(QMouseEvent* e) override {
        if (e->button() != Qt::LeftButton) {
            e->ignore();
            return;
        }
        Geometry g = geometry();
        const int x = static_cast<int>(e->position().x());
        hooks_.begin();
        setSliderDown(true);
        if (g.handle.contains(e->position().toPoint())) {
            // Grabbing the handle keeps it where it is; only motion edits.
            grab_ = x - (g.handle.x() + g.handle.width() / 2);
        } else {
            grab_ = 0; // click on the track: jump to the click position
            hooks_.live(x - g.grooveX - g.handle.width() / 2, g.span);
        }
        e->accept();
    }

    void mouseMoveEvent(QMouseEvent* e) override {
        if (!isSliderDown()) return;
        Geometry g = geometry();
        const int x = static_cast<int>(e->position().x());
        hooks_.live(x - grab_ - g.grooveX - g.handle.width() / 2, g.span);
        e->accept();
    }

    void mouseReleaseEvent(QMouseEvent* e) override {
        if (e->button() != Qt::LeftButton || !isSliderDown()) return;
        setSliderDown(false);
        hooks_.end();
        e->accept();
    }

    void keyPressEvent(QKeyEvent* e) override {
        const Modifiers m = modifiersOf(e);
        switch (e->key()) {
        case Qt::Key_Up:
        case Qt::Key_Right:
            hooks_.nudge(+1, m.shift, m.option);
            return;
        case Qt::Key_Down:
        case Qt::Key_Left:
            hooks_.nudge(-1, m.shift, m.option);
            return;
        case Qt::Key_PageUp:
            hooks_.nudge(+1, true, false); // coarse step = Shift
            return;
        case Qt::Key_PageDown:
            hooks_.nudge(-1, true, false);
            return;
        case Qt::Key_Home:
            hooks_.jumpToEnd(false);
            return;
        case Qt::Key_End:
            hooks_.jumpToEnd(true);
            return;
        default:
            QSlider::keyPressEvent(e);
        }
    }

private:
    struct Geometry {
        QRect handle;
        int grooveX;
        int64_t span;
    };
    Geometry geometry() const {
        QStyleOptionSlider opt;
        initStyleOption(&opt);
        Geometry g;
        const QRect groove =
            style()->subControlRect(QStyle::CC_Slider, &opt, QStyle::SC_SliderGroove, this);
        g.handle = style()->subControlRect(QStyle::CC_Slider, &opt,
                                           QStyle::SC_SliderHandle, this);
        g.grooveX = groove.x();
        g.span = std::max(0, groove.width() - g.handle.width());
        return g;
    }

    Hooks hooks_;
    int grab_ = 0;
};

// Stepper button that remembers the keyboard modifiers held when it was
// clicked (Shift = x10, Option/Alt = /10), read from the mouse event itself.
class StepButton : public QToolButton {
public:
    Qt::KeyboardModifiers clickModifiers() const { return mods_; }

protected:
    void mouseReleaseEvent(QMouseEvent* e) override {
        mods_ = e->modifiers();
        QToolButton::mouseReleaseEvent(e); // emits clicked()
    }

private:
    Qt::KeyboardModifiers mods_;
};

// Up/Down on the numeric field nudge (Shift/Option honoured); Escape
// restores the displayed value.
class FieldKeys : public QObject {
public:
    FieldKeys(QObject* parent, std::function<void(int, bool, bool)> nudge,
              std::function<void()> revert)
        : QObject(parent), nudge_(std::move(nudge)), revert_(std::move(revert)) {}

protected:
    bool eventFilter(QObject*, QEvent* ev) override {
        if (ev->type() != QEvent::KeyPress) return false;
        auto* k = static_cast<QKeyEvent*>(ev);
        const Modifiers m = modifiersOf(k);
        if (k->key() == Qt::Key_Up) {
            nudge_(+1, m.shift, m.option);
            return true;
        }
        if (k->key() == Qt::Key_Down) {
            nudge_(-1, m.shift, m.option);
            return true;
        }
        if (k->key() == Qt::Key_Escape) {
            revert_();
            return true;
        }
        return false;
    }

private:
    std::function<void(int, bool, bool)> nudge_;
    std::function<void()> revert_;
};

} // namespace

NumericControl::NumericControl(const ParameterSpec& spec, double value,
                               QWidget* parent)
    : QWidget(parent), ctl_(std::make_unique<NumericController>(spec, value)) {
    auto* lay = new QHBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(4);

    TickSlider::Hooks hooks;
    hooks.begin = [this] { ctl_->beginGesture(); };
    hooks.live = [this](int64_t pos, int64_t span) {
        const int64_t ticks =
            NumericController::ticksFromSliderPosition(pos, span, ctl_->spec());
        if (ctl_->liveToTicks(ticks)) {
            sync();
            emit valueLive(ctl_->value());
        }
    };
    hooks.end = [this] {
        if (auto v = ctl_->endGesture()) emit valueCommitted(*v);
    };
    hooks.nudge = [this](int dir, bool shift, bool option) {
        nudgeBy(dir, shift, option);
    };
    hooks.jumpToEnd = [this](bool toMax) {
        auto r = ctl_->commitTicks(toMax ? ctl_->spec().maxTicks()
                                         : ctl_->spec().minTicks());
        sync();
        if (r.changed) announce(r.value);
    };
    slider_ = new TickSlider(std::move(hooks));
    slider_->setRange(0, static_cast<int>(std::min<int64_t>(ctl_->sliderRange(), INT_MAX)));

    edit_ = new QLineEdit;
    edit_->setMinimumWidth(64);
    edit_->setMaximumWidth(84);
    edit_->setAlignment(Qt::AlignRight);
    // Digits, optional sign (only if the range goes negative) and - for a
    // continuous control - the single locale decimal separator. Counts get
    // no separator at all: they can never be typed fractional.
    const QString sep = QRegularExpression::escape(QString(QChar(decimalSeparator())));
    const QString sign = ctl_->spec().min < 0 ? QStringLiteral("[+-]?") : QStringLiteral("[+]?");
    const QString frac = ctl_->spec().isCount() ? QString() : QStringLiteral("(%1[0-9]*)?").arg(sep);
    edit_->setValidator(new QRegularExpressionValidator(
        QRegularExpression(QStringLiteral("^%1[0-9]*%2$").arg(sign, frac)), edit_));
    edit_->installEventFilter(new FieldKeys(
        edit_,
        [this](int dir, bool shift, bool option) { nudgeBy(dir, shift, option); },
        [this] { sync(); }));
    connect(edit_, &QLineEdit::editingFinished, this, [this] {
        NumericController::Result r;
        auto outcome = ctl_->commitText(edit_->text().toStdString(),
                                        decimalSeparator(), &r);
        sync(); // restores the display when rejected/unchanged, else shows the snap
        if (outcome == NumericController::TextOutcome::Committed) announce(r.value);
    });

    // Visible up/down steppers (the affordance QDoubleSpinBox used to give),
    // stacked like spin-box arrows. They never take focus, and each click is
    // one nudge with the click's Shift/Option modifiers.
    auto makeStep = [this](Qt::ArrowType arrow, const char* name, int dir) {
        auto* b = new StepButton;
        b->setObjectName(QLatin1String(name));
        b->setArrowType(arrow);
        b->setAutoRaise(true);
        b->setFocusPolicy(Qt::NoFocus);
        b->setFixedSize(16, 11);
        b->setStyleSheet(QStringLiteral("QToolButton { padding: 0px; }"));
        b->setToolTip(QStringLiteral("Step (Shift = \u00d710, Option = \u00f710)"));
        connect(b, &QToolButton::clicked, this, [this, b, dir] {
            const auto m = b->clickModifiers();
            nudgeBy(dir, bool(m & Qt::ShiftModifier), bool(m & Qt::AltModifier));
        });
        return b;
    };
    stepUp_ = makeStep(Qt::UpArrow, "numericStepUp", +1);
    stepDown_ = makeStep(Qt::DownArrow, "numericStepDown", -1);
    auto* steps = new QVBoxLayout;
    steps->setContentsMargins(0, 0, 0, 0);
    steps->setSpacing(0);
    steps->addWidget(stepUp_);
    steps->addWidget(stepDown_);

    reset_ = new QToolButton;
    reset_->setObjectName(QStringLiteral("numericReset"));
    reset_->setText(QStringLiteral("↺"));
    reset_->setAutoRaise(true);
    reset_->setToolTip(QStringLiteral("Reset to %1").arg(QString::fromStdString(
        formatTicks(ctl_->spec().defaultTicks(), ctl_->spec(), decimalSeparator()))));
    connect(reset_, &QToolButton::clicked, this, [this] {
        auto r = ctl_->reset();
        sync();
        if (r.changed) announce(r.value);
    });

    lay->addWidget(slider_, 1);
    lay->addWidget(edit_);
    lay->addLayout(steps);
    lay->addWidget(reset_);
    sync();
}

NumericControl::~NumericControl() {
    // Children are deleted by ~QWidget AFTER our members (ctl_) are gone, and
    // a focused field emits editingFinished as it dies - whose handler uses
    // ctl_. Silence it first (this is what a rebuilt editor panel hits).
    if (edit_) {
        edit_->blockSignals(true);
        edit_->disconnect(this);
    }
}

const ParameterSpec& NumericControl::spec() const { return ctl_->spec(); }
double NumericControl::value() const { return ctl_->value(); }

void NumericControl::setValue(double v) {
    ctl_->setValueSilently(v);
    sync();
}

void NumericControl::sync() {
    {
        QSignalBlocker block(slider_);
        slider_->setValue(static_cast<int>(
            std::min<int64_t>(ctl_->sliderPosition(), INT_MAX)));
    }
    // The exact value is shown; an imported off-grid value is never re-rounded.
    edit_->setText(QString::fromStdString(ctl_->text(decimalSeparator())));
}

void NumericControl::nudgeBy(int direction, bool shift, bool option) {
    auto r = ctl_->nudge(direction, shift, option);
    sync();
    if (r.changed) announce(r.value);
}

void NumericControl::announce(double value) {
    emit valueLive(value);
    emit valueCommitted(value);
}

} // namespace grain
