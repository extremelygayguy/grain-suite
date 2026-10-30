// The print-settings block, lifted verbatim out of
// TileWindow::buildOutputGroup() so the calibration window drives the SAME
// component rather than a second dialog. Both instances bind to the same
// TileWindow members and the same QSettings keys, so a media change made
// in either place is immediately true in the other.
//
// There is no Cmd-P print dialog anywhere in this app by explicit design
// (tile_window.cpp printPoster: "Settings come straight from the
// persistent OUTPUT panel — no popup"). "Reuse the print settings dialog"
// therefore resolves to reusing THIS widget: one settings store, one
// lpoptions query, no second dialog to drift out of step.
//
// This also removes a live hazard the old code carried: the five combos
// were raw pointers into a widget tree that rebuildControls() deleteLater()s
// on every unit change, preset load, undo and tab switch. The owner now
// holds one QPointer to the form and delegates through it, and the form
// owns its own children, so a stale pointer cannot be dereferenced.
//
// QUALITY IS RESOLUTION. Resolution is not a settable CUPS option on these
// driverless queues (lpoptions offers none; the queue advertises only
// printer-resolution-supported = 600dpi), but the PPD maps the quality
// keyword straight onto HWResolution — Draft 300, Normal 600, High 1200.
// A user who renders a 1200 dpi plane and submits it at Normal has the
// printer downsample it, which destroys the screen (measured: 242 distinct
// greys where there should be 2). So the form reads the queue's own PPD and
// labels each quality choice with the resolution it really selects; when the
// PPD exposes no such mapping it falls back to the bare keyword and says
// nothing, because a guess here would be worse than silence.
#pragma once
#include <QPointer>
#include <QString>
#include <QWidget>
#include <functional>
#include <vector>

#include "io/print_cups.h"

class QComboBox;
class QLineEdit;
class QSpinBox;

namespace grain {

class PrintSettingsForm : public QWidget {
    Q_OBJECT
public:
    // Non-owning pointers into TileWindow's app-wide print members. The
    // form never owns print state: it is a view onto the one store, which
    // is what makes two live instances impossible to desynchronize.
    // Every pointer must be non-null and must outlive the form.
    struct Model {
        QString* queue;
        QString* quality;
        QString* media;
        QString* source;
        int* copies;
        QString* sheets;
        PrinterCaps* caps;
    };

    // Calibration mode hides Copies and Sheets (a calibration sheet is
    // always exactly one page, and a second copy would be measured against
    // the wrong round) and leaves the submit button to the owner.
    enum class Mode { Poster, Calibration };

    // `reloadCaps` re-queries the queue and clamps the saved choices
    // (TileWindow::reloadPrintCaps); `persist` writes the members to
    // QSettings (TileWindow::savePrintSettings). They are callbacks rather
    // than signals so the ordering queue-change -> reload -> repopulate ->
    // persist stays synchronous and identical to the pre-extraction code.
    PrintSettingsForm(Model m, Mode mode,
                      const std::vector<PrinterInfo>& printers,
                      std::function<void()> reloadCaps,
                      std::function<void()> persist,
                      QWidget* parent = nullptr);
    ~PrintSettingsForm() override;

    // Repopulate quality/media/source from *caps and re-sync every widget
    // from the model. Safe to call at any time and as often as you like;
    // it emits nothing, so it cannot loop.
    void refreshChoices();

    // Disable every control while a job is in flight. Sticky: refreshChoices
    // will not re-enable a control behind setBusy(true)'s back.
    void setBusy(bool busy);

    // The device resolution the CURRENT quality keyword selects, per the
    // queue's PPD, or 0 when the PPD exposes no mapping. Callers that render
    // at a chosen dpi should compare against this before submitting.
    int selectedDpi() const;

    // Select the queue quality whose PPD resolution exactly matches `dpi`.
    // Returns false when the queue exposes no exact mapping. This is used by
    // the print path to prevent a pre-screened plane being resampled.
    bool selectDpi(int dpi);

signals:
    // Any value edited AND already written through to the model + QSettings,
    // so a handler may re-read the model immediately. Not emitted for the
    // page-range field (it is session-only, changes per keystroke, and
    // cannot affect a profile binding), and never emitted from
    // refreshChoices().
    void changed();

private:
    void syncFromModel();      // model -> widgets, signals blocked
    void updateQualityNote();  // the "quality is resolution" tooltip
    void notifyPeers();        // keep every other live form in step

    Model m_{};
    Mode mode_ = Mode::Poster;
    std::function<void()> reloadCaps_;
    std::function<void()> persist_;

    // Children of this widget, so they die with it — no rebuild hazard.
    QComboBox* printerBox_ = nullptr;
    QComboBox* qualityBox_ = nullptr;
    QComboBox* mediaBox_ = nullptr;
    QComboBox* sourceBox_ = nullptr;
    QSpinBox* copiesSpin_ = nullptr;
    QLineEdit* sheetsEdit_ = nullptr;

    bool busy_ = false;
};

} // namespace grain
