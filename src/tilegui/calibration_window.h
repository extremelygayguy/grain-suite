// The printer-calibration wizard: print a target -> match it on screen ->
// compute the correction -> print the next target through it -> accept.
//
// A separate TOP-LEVEL window, NOT modal. Three reasons: preflight renders
// are detached threads that post back through queued connections and can
// raise a QMessageBox (tile_window.cpp renderPreflight) that would land
// behind a modal exec(); the match surface wants to go full-screen and be
// dragged to a display edge; and the user must be able to reach the main
// window while a sheet is in the printer. TileWindow parks its live
// preflight while this window lives (openCalibration) so the two are not
// fighting for cores during a visual match.
//
// The window owns a WORKING PrinterProfile for the session. Every printed
// sheet becomes one screen::CalRound appended to it, the LUT is re-derived
// from ALL retained rounds on every change (screen::fitTransfer), and
// nothing reaches TileWindow until the user accepts — at which point the
// profile is written to disk, bound to the print settings in QSettings, and
// emitted as transferApplied(). A half-finished session therefore cannot
// poison normal work: only `approved` profiles are ever auto-applied.
#pragma once
#include <QPointer>
#include <QString>
#include <QWidget>
#include <vector>

#include "screen/linearize.h"
#include "screen/printer_profile.h"
#include "tile/cal_sheet.h"

class QAbstractButton;
class QButtonGroup;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QStackedWidget;
class QVBoxLayout;

namespace grain {

class TileWindow;
class CalSheetWidget;
class PrintSettingsForm;

// Measured (d, mu) points with their sigma bars, the fitted response P, the
// 45-degree diagonal, and the resulting transfer T. Older rounds are drawn
// dimmer, matching their recency weight. No Q_OBJECT: it is file-local to
// calibration_window.cpp and needs no moc.
class ResponsePlot;

class CalibrationWindow : public QWidget {
    Q_OBJECT
public:
    explicit CalibrationWindow(TileWindow* owner);
    ~CalibrationWindow() override;

    enum Page { Setup = 0, Environment, PrintSheet, Match, Review, Decide,
                PageCount };

    // Re-read the OUTPUT panel + the live screen params and re-resolve the
    // stored profile against them. Cheap; called on construction and on
    // every PrintSettingsForm::changed().
    void refreshBinding();

signals:
    // TileWindow installs these into calLut_/calCutoff_ and re-renders.
    // `cutoff` is 0 when the user declined the recommended highlight cutoff.
    void transferApplied(const std::vector<float>& lut, float cutoff,
                         const QString& profilePath);
    void transferCleared();

private slots:
    void printTargetSheet();
    void beginMatching();
    void computeCorrection();
    void rematchOutliers();
    void printNextRound();
    void acceptAndSave();
    void discardRound();
    void dropOldestRound();
    void revertToPrevious();
    void resetToUncorrected();

private:
    QWidget* buildSetup();
    QWidget* buildEnvironment();
    QWidget* buildPrintSheet();
    QWidget* buildMatch();
    QWidget* buildReview();
    QWidget* buildDecide();
    void goTo(Page);

    // --- setup helpers ---
    void startFresh();      // round 1 uncorrected
    void continueExisting(); // round 1 through the stored LUT
    void loadProfileDialog();
    void applyGridChoice();  // grid combo -> ladder + duplicate indices
    void updateEnvironmentGate();
    void showTestField(bool white);

    // --- match helpers ---
    void onValueChanged(int patch, double v, int dir);
    void onSettle(int patch);
    void onProgress(int done, int total);
    void onSpread(int patch, double spreadLstar);
    void updateMatchBar();
    bool matchIsSufficient() const;   // both endpoints + >= 3 interior
    void beginSecondPass();

    // --- model ---
    tile::CalSheetSpec sheetSpec() const;
    // T_prev: the transfer the NEXT sheet must print through. Always 256
    // entries — round 1 stores an explicit identity so a round's device
    // coverages stay recoverable and dropping any round stays exact.
    std::vector<float> currentLut() const;
    void refit();                     // rounds -> fit_, or an error message
    void refreshReview();
    void refreshDecide();
    QString roundLine() const;        // "Round 2 — printing through …"
    void setPill(QLabel* pill, screen::BindStatus st, const QString& text);
    void say(const QString& msg);     // the window's own status line

    TileWindow* owner_ = nullptr;
    QStackedWidget* pages_ = nullptr;
    QLabel* headline_ = nullptr;
    QLabel* statusPill_ = nullptr;
    QLabel* progressLabel_ = nullptr;

    // SETUP
    PrintSettingsForm* output_ = nullptr;
    QLabel* screenEcho_ = nullptr;
    QLabel* profilePill_ = nullptr;
    QLabel* profileDetail_ = nullptr;
    QPushButton* cutoffZeroBtn_ = nullptr;
    QPushButton* startFreshBtn_ = nullptr;
    QPushButton* continueBtn_ = nullptr;
    QPushButton* unsafeBtn_ = nullptr;
    QComboBox* modeBox_ = nullptr;
    QComboBox* gridBox_ = nullptr;
    QCheckBox* quickCheck_ = nullptr;
    QCheckBox* secondPassCheck_ = nullptr;
    QWidget* displayRow_ = nullptr;
    QComboBox* encodingBox_ = nullptr;

    // ENVIRONMENT
    QCheckBox* envCheck_[4] = {nullptr, nullptr, nullptr, nullptr};
    QButtonGroup* flareGroup_ = nullptr;
    QPushButton* envNextBtn_ = nullptr;

    // PRINT
    PrintSettingsForm* printOut_ = nullptr;
    QLabel* sheetPreview_ = nullptr;
    QLabel* roundLabel_ = nullptr;
    QPushButton* printBtn_ = nullptr;
    QPushButton* printedBtn_ = nullptr;

    // MATCH
    QWidget* serialGate_ = nullptr;
    QLabel* serialGateText_ = nullptr;
    CalSheetWidget* sheetView_ = nullptr;
    QLabel* matchBar_ = nullptr;
    QPushButton* computeBtn_ = nullptr;
    QPushButton* secondPassBtn_ = nullptr;

    // REVIEW
    ResponsePlot* plot_ = nullptr;
    QLabel* verdictPill_ = nullptr;
    QLabel* qualityTable_ = nullptr;
    QLabel* limitsLabel_ = nullptr;
    QLabel* duplicateLabel_ = nullptr;
    QLabel* outlierLabel_ = nullptr;
    QPushButton* rematchBtn_ = nullptr;
    QPushButton* dropOldestBtn_ = nullptr;
    QPushButton* nextRoundBtn_ = nullptr;
    QPushButton* acceptBtn_ = nullptr;
    QPushButton* discardBtn_ = nullptr;

    // DECIDE
    QLineEdit* nameEdit_ = nullptr;
    QLabel* bindTable_ = nullptr;
    QCheckBox* autoApplyCheck_ = nullptr;
    QCheckBox* cutoffCheck_ = nullptr;
    QPushButton* saveApplyBtn_ = nullptr;

    screen::PrinterProfile profile_;   // the session's working profile
    screen::BindResult bind_;          // stored profile vs. live settings
    QString foundPath_;                // where the stored profile came from
    bool haveStored_ = false;
    tile::CalSheetLayout sheet_;       // the sheet currently on paper
    screen::CalRound pending_;         // the round being matched
    screen::TransferFit fit_;
    bool fitOk_ = false;
    QString fitError_;
    // The measurements as the first pass left them, so an optional second
    // pass can revisit a cell without destroying the record it replaces
    // until the user actually re-settles it.
    std::vector<screen::PatchMeasurement> firstPass_;

    std::vector<double> ladder_;
    std::vector<int> dupIndices_;
    int gridCols_ = 5, gridRows_ = 4;
    int roundIndex_ = 0;               // 0-based; printed as ROUND N+1
    bool quickMode_ = false;           // one settle per patch
    bool secondPass_ = true;
    bool inSecondPass_ = false;
    bool startedUncorrected_ = true;
    bool printed_ = false;             // a sheet is in the user's hands
    screen::DisplayModel display_;
};

} // namespace grain
