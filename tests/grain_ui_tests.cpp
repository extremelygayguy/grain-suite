#include <QApplication>
#include <QFile>
#include <QDir>
#include <QCheckBox>
#include <QDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QSettings>
#include <QSlider>
#include <QTemporaryDir>
#include <QTimer>
#include <QLabel>
#include <QStatusBar>
#include <QToolBar>
#include <QMenuBar>
#include <QMenu>
#include <QToolButton>
#include "gui/numeric_control.h"
#include "gui/style_kit.h"
#include <QUndoStack>
#include <iostream>
#include <stdexcept>

#include "core/pipeline.h"
#include "gui/file_safety.h"
#include "gui/job_lifecycle.h"
#include "gui/locked_bake.h"
#include "gui/main_window.h"
#include "gui/render_job_key.h"
#include "io/writer_fault_injection.h"

namespace grain {
struct MainWindowTestAccess {
    static nlohmann::json state(const MainWindow& w) { return w.stackJson(); }
    static void add(MainWindow& w) { w.addLayer("stochastic"); }
    static void remove(MainWindow& w) { w.removeLayer(); }
    static void reorder(MainWindow& w) { w.flow_->reorderRequested(0, 1); }
    static void duplicate(MainWindow& w) { w.flow_->duplicateRequested(0, true); }
    static void toggle(MainWindow& w) { w.flow_->enableToggled(0); }
    static void exportImage(MainWindow& w) { w.exportImage(); }
    static void base(MainWindow& w, double value) {
        w.baseJson_["gamma"] = value;
        w.rebuildStack();
    }
    static void diagnosticStatus(MainWindow& w, bool busy) {
        w.setPreviewLight(busy ? MainWindow::PreviewLight::Amber : MainWindow::PreviewLight::Green,
                          busy ? "draft — refining…" : "pixel-perfect (full-res)");
    }
    static void resetFixture(MainWindow& w) {
        w.baseJson_ = {{"gamma", 1.4}, {"contrast", 0.3}, {"saturation", 0.6},
                       {"hdr", {{"white", 0.2}}},
                       {"levels", {{"red", {{"inBlack", 0.2}}}}},
                       {"curveBlue", {{0,0},{0.5,0.7},{1,1}}}};
        w.rebuildBaseEditor(); w.rebuildStack();
    }
    static nlohmann::json baseState(MainWindow& w) { return w.baseJson_; }
    static QSlider* slider(MainWindow& w) { return w.editorHost_->findChild<QSlider*>(); }
};
}

namespace {
void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
QByteArray read(const QString& path) {
    QFile file(path);
    check(file.open(QIODevice::ReadOnly), "open saved file");
    return file.readAll();
}
template<class F> void mustFail(F fn, const char* message) {
    bool failed = false;
    try { fn(); } catch (const std::exception&) { failed = true; }
    check(failed, message);
}
}

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    if (!qgetenv("GRAIN_UI_CAPTURE").isEmpty()) grain::applyStudioTheme(app);
    QTemporaryDir dir;
    if (!dir.isValid()) return 1;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.path());
    app.setOrganizationName("GrainUiTests");
    app.setApplicationName("EditingSafety");
    using namespace grain;
    using Access = MainWindowTestAccess;
    try {
        std::atomic<int> jobs{7};
        int successes = 0;
        int errors = 0;
        for (int failPoint = 0; failPoint < 3; ++failPoint) {
            runGuardedGuiJob(
                jobs,
                [&] {
                    if (failPoint == 0)
                        throw std::runtime_error("before render");
                    volatile int rendered = 1;
                    (void)rendered;
                    if (failPoint == 1)
                        throw std::runtime_error("during render");
                    if (failPoint == 2)
                        throw std::runtime_error("before publication");
                    ++successes;
                },
                [&](const std::string&) { ++errors; });
            check(jobs.load() == 7, "failed job releases its scoped token");
        }
        check(errors == 3 && successes == 0,
              "failed jobs report errors and never emit success");
        runGuardedGuiJob(jobs, [&] { ++successes; },
                         [&](const std::string&) { ++errors; });
        check(jobs.load() == 7 && successes == 1 && errors == 3,
              "successful job also releases exactly one token");

        const RenderViewKey view{10, 20, 640, 480, 2, 320, 240};
        const RenderJobKey submitted{11, 4, view, RenderQuality::Draft, 7, 30};
        check(renderResultIsCurrent(submitted, submitted),
              "identical render request is current");
        RenderJobKey edited = submitted;
        ++edited.editRevision;
        ++edited.requestEpoch; // accepted before its replacement job starts
        check(!renderResultIsCurrent(submitted, edited),
              "edit invalidates a submitted result during debounce");
        RenderJobKey otherDocument = submitted;
        otherDocument.documentId = 12;
        otherDocument.decoderRevision = 1;
        ++otherDocument.requestEpoch;
        check(!renderResultIsCurrent(submitted, otherDocument),
              "adopting another document rejects the old result");
        RenderJobKey staleExact = submitted;
        staleExact.quality = RenderQuality::Exact;
        RenderJobKey newExact = staleExact;
        ++newExact.requestEpoch;
        check(!renderResultIsCurrent(staleExact, newExact),
              "stale exact result is ineligible for cache and viewport");
        check(sameRenderCacheIdentity(staleExact, newExact),
              "an already-published identical render remains cacheable");

        LockedBakeKey bakeA;
        bakeA.documentId = 41;
        bakeA.decoderRevision = 3;
        bakeA.snapshotId = 9;
        bakeA.canonicalPrefix = "prefix-P";
        bakeA.lookVersion = 2;
        LockedBakeKey bakeB = bakeA;
        ++bakeB.documentId;
        check(!(bakeA == bakeB),
              "same prefix on another document cannot reuse a bake");
        bakeB = bakeA;
        ++bakeB.snapshotId;
        check(!(bakeA == bakeB),
              "a new decode of the document cannot reuse a bake");

        QString artifactA, artifactB;
        {
            LockedBakeArtifact a(dir.path());
            LockedBakeArtifact b(dir.path());
            artifactA = a.path();
            artifactB = b.path();
            check(artifactA != artifactB,
                  "simultaneous bake artifacts have unique paths");
            check(QFile::exists(artifactA) && QFile::exists(artifactB),
                  "owned bake artifacts exist while retained");
        }
        check(!QFile::exists(artifactA) && !QFile::exists(artifactB),
              "bake artifacts are removed by ownership release");

        const GrainStack prefix = loadStackFromJson(R"({
          "grainLayers":[{"type":"stochastic","parameters":{"seed":1},
                           "input":"original"}]})");
        const GrainStack compositeSuffix = loadStackFromJson(R"({
          "grainLayers":[{"type":"stochastic","parameters":{"seed":2},
                           "input":"composite"}]})");
        const GrainStack originalSuffix = loadStackFromJson(R"({
          "grainLayers":[{"type":"stochastic","parameters":{"seed":2},
                           "input":"original"}]})");
        ImageInfo cacheInfo;
        cacheInfo.channels = 3;
        cacheInfo.bitDepth = 16;
        check(canUseLockedCheckpoint(prefix, compositeSuffix, cacheInfo),
              "planner checkpoint permits a composite-only suffix cache");
        check(!canUseLockedCheckpoint(prefix, originalSuffix, cacheInfo),
              "Original-context suffix bypasses the baked composite");
        cacheInfo.icc = {1, 2, 3};
        check(!canUseLockedCheckpoint(prefix, compositeSuffix, cacheInfo),
              "ICC source bypasses a compatibility cache round trip");

        // The allowed cache path is exactly the planner's checkpoint: full
        // render and prefix-TIFF-then-suffix must decode to the same UNORM16
        // samples on a small fixture.
        const QString lockSource = dir.filePath("lock-source.tif");
        const QString fullOutput = dir.filePath("lock-full.tif");
        const QString stageOutput = dir.filePath("lock-stage.tif");
        const QString cachedOutput = dir.filePath("lock-cached.tif");
        const float lockPixels[] = {
            0.10f, 0.20f, 0.30f, 0.40f, 0.50f, 0.60f,
            0.70f, 0.80f, 0.90f, 0.25f, 0.50f, 0.75f};
        {
            WriterOptions options;
            options.bitDepth = 16;
            auto writer = openWriter(lockSource.toStdString(), 2, 2, 3, options);
            writer->writeRows(2, lockPixels);
            writer->finish();
        }
        auto renderFile = [](const QString& input, const QString& output,
                             const GrainStack& stack) {
            auto reader = openReader(input.toStdString());
            WriterOptions options;
            options.bitDepth = 16;
            auto writer = openWriter(output.toStdString(), reader->info().width,
                                     reader->info().height,
                                     reader->info().channels, options);
            ColorManager color(reader->info().icc, reader->info().channels);
            applyGrain(*reader, *writer, stack, color, {});
            writer->finish();
        };
        GrainStack fullStack = prefix;
        fullStack.layers.insert(fullStack.layers.end(),
                                compositeSuffix.layers.begin(),
                                compositeSuffix.layers.end());
        renderFile(lockSource, fullOutput, fullStack);
        renderFile(lockSource, stageOutput, prefix);
        renderFile(stageOutput, cachedOutput, compositeSuffix);
        auto fullReader = openReader(fullOutput.toStdString());
        auto cachedReader = openReader(cachedOutput.toStdString());
        float fullPixels[12], cachedPixels[12];
        fullReader->readRows(2, fullPixels);
        cachedReader->readRows(2, cachedPixels);
        for (int i = 0; i < 12; ++i)
            check(fullPixels[i] == cachedPixels[i],
                  "locked and unlocked checkpoint pixels are equal");

        const QString preset = dir.filePath("look.json");
        saveFileAtomically(preset, "original");
        saveFileAtomically(preset, "replacement");
        check(read(preset) == "replacement", "atomic save replaces complete file");
        mustFail([&] { saveFileAtomically(dir.filePath("missing/look.json"), "data"); },
                 "save must report an inaccessible destination");
        mustFail([&] { saveFileAtomically(dir.path(), "data"); },
                 "save must reject a directory");

        for (const QString& suffix : {"png", "PNG", "tif", "TIF", "tiff", "TiFf"}) {
            const QString output = dir.filePath("photo.v2." + suffix);
            const QString plate = grainPlatePath(output);
            check(plate == dir.filePath("photo.v2_plate." + suffix), "plate naming preserves extension and dots");
            saveFileAtomically(output, "previous image");
            saveFileAtomically(plate, "previous plate");
            QString abandoned;
            {
                StagedImageExport pending(output);
                abandoned = pending.path();
                saveFileAtomically(abandoned, "incomplete render");
                check(read(output) == "previous image", "render must not touch destination");
            }
            check(!QFile::exists(abandoned), "aborted render cleans its temporary file");
            check(read(output) == "previous image", "aborted render preserves old output");
            StagedImageExport image(output), grain(plate);
            const float pixels[] = {0.2f, 0.4f, 0.6f};
            for (auto* staged : {&image, &grain}) {
                auto writer = openWriter(staged->path().toStdString(), 1, 1, 3, {});
                writer->writeRows(1, pixels);
                writer->finish();
                writer->finish(); // explicit finalization is idempotent
            }
            image.commit();
            check(read(plate) == "previous plate", "image commit never overwrites plate");
            grain.commit();
            for (const QString& path : {output, plate}) {
                auto reader = openReader(path.toStdString());
                float decoded[3];
                reader->readRows(1, decoded);
                check(std::abs(decoded[1] - 0.4f) < 0.001f, "committed image decodes correctly");
            }
        }

        for (const auto& failure : {
                 std::pair{QStringLiteral("png"),
                           testing::WriterFaultPoint::PngFlush},
                 std::pair{QStringLiteral("png"),
                           testing::WriterFaultPoint::PngClose},
                 std::pair{QStringLiteral("tif"),
                           testing::WriterFaultPoint::TiffFlush}}) {
            const QString output =
                dir.filePath(QStringLiteral("finish-failure.") + failure.first);
            saveFileAtomically(output, "previous destination");
            StagedImageExport staged(output);
            auto writer = openWriter(staged.path().toStdString(), 1, 1, 3, {});
            const float pixels[] = {0.2f, 0.4f, 0.6f};
            writer->writeRows(1, pixels);
            testing::failNextWriterOperation(failure.second);
            mustFail([&] { writer->finish(); },
                     "final writer failure must propagate");
            check(read(output) == "previous destination",
                  "failed finalization preserves previous destination");
            writer->finish(); // failed finalization still closes exactly once
        }

        {
            // The real press/release/double-click/release sequence must reset
            // as one gesture, with no intermediate track-jump undo entry.
            NumericControl control(*findParameterSpec("base", "contrast"), 0.6);
            control.resize(320, 28); control.show(); app.processEvents();
            auto* slider = control.findChild<QSlider*>();
            int commits = 0;
            QObject::connect(&control, &NumericControl::valueCommitted, [&] (double) { ++commits; });
            auto click = [&](QEvent::Type type, Qt::MouseButtons buttons) {
                QPointF at(8, slider->height()/2);
                QMouseEvent event(type, at, at, Qt::LeftButton, buttons, Qt::NoModifier);
                QApplication::sendEvent(slider, &event);
            };
            click(QEvent::MouseButtonPress, Qt::LeftButton);
            click(QEvent::MouseButtonRelease, Qt::NoButton);
            click(QEvent::MouseButtonDblClick, Qt::LeftButton);
            click(QEvent::MouseButtonRelease, Qt::NoButton);
            check(control.value()==0 && commits==1, "double-click resets to zero in one commit");
            NumericControl gamma(*findParameterSpec("base", "gamma"), 1.8);
            auto* gammaSlider = gamma.findChild<QSlider*>();
            QMouseEvent dbl(QEvent::MouseButtonDblClick, QPointF(5,5), QPointF(5,5),
                            Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(gammaSlider, &dbl);
            check(gamma.value()==1, "gamma resets to neutral one, not invalid zero");
            check(control.findChildren<QToolButton*>().isEmpty(), "numeric rows have no nudge or reset buttons");
        }
        {
            MainWindow ui;
            Access::resetFixture(ui);
            auto* history = ui.findChild<QUndoStack*>();
            const auto before = Access::state(ui);
            auto* tone = ui.findChild<QToolButton*>("resetSection_tone");
            check(tone, "Tone has a section reset");
            const int count = history->count();
            tone->click(); app.processEvents();
            const auto base = Access::baseState(ui);
            check(!base.contains("gamma") && !base.contains("contrast"), "Tone reset clears all tone values");
            check(base["saturation"]==0.6 && base["hdr"]["white"]==0.2, "Tone reset leaves other sections alone");
            check(history->count()==count+1, "section reset is one undo command");
            history->undo();
            check(Access::state(ui)==before, "undo restores entire section exactly");
            for (const char* id : {"hdr", "levels", "curve", "color"}) {
                ui.findChild<QToolButton*>(QStringLiteral("resetSection_")+id)->click();
                app.processEvents();
                check(Access::state(ui)!=before, "section reset changes its values");
                history->undo();
                check(Access::state(ui)==before, "section reset preserves exact undo");
            }
            auto* control = ui.findChildren<NumericControl*>().front();
            control->valueCommitted(control->spec().max);
            const auto modified = Access::state(ui);
            ui.findChild<QToolButton*>("resetSection_layer")->click();
            check(Access::state(ui)["grainLayers"][0]["parameters"]["stockProfile"] ==
                  modified["grainLayers"][0]["parameters"]["stockProfile"], "grain reset preserves stock");
            check(Access::state(ui)["grainLayers"][0]["parameters"]["seed"] ==
                  modified["grainLayers"][0]["parameters"]["seed"], "grain reset preserves seed");
            history->undo();
            check(Access::state(ui)==modified, "grain reset is undoable as one edit");
        }
        {
            MainWindow ui;
            auto* footer = ui.findChild<QStatusBar*>("diagnosticBar");
            auto* status = ui.findChild<QLabel*>("renderDiagnostics");
            auto* info = ui.findChild<QLabel*>("sourceDiagnostics");
            check(footer && footer->maximumHeight()==22 && !info->wordWrap(), "diagnostics stay one compact row");
            const auto before = Access::state(ui);
            Access::diagnosticStatus(ui, true);
            ui.findChild<Viewport*>()->setStatusProgress(42);
            check(!status->text().contains("refining"), "status remains in the floating pill");
            Access::diagnosticStatus(ui, false);
            check(!status->text().contains("pixel-perfect"), "footer contains diagnostics rather than duplicate status");
            check(Access::state(ui)==before, "diagnostics leave editing settings unchanged");
        }
        {
            MainWindow ui;
            check(ui.findChildren<QToolBar*>().isEmpty(), "commands no longer occupy an in-window toolbar");
            auto* preview = ui.findChild<QAction*>("togglePreview");
            const auto look = Access::state(ui);
            check(preview && preview->isCheckable() && preview->shortcut()==QKeySequence(Qt::Key_Space), "Preview menu retains Space shortcut");
            preview->trigger(); preview->trigger();
            check(Access::state(ui)==look, "Preview menu toggle does not edit the look");
            QStringList commands;
            for (auto* menu : ui.findChildren<QMenu*>())
                for (auto* action : menu->actions()) commands << action->text();
            check(commands.contains("Load Preset…") && commands.contains("Save Preset…") &&
                  commands.contains("Export…") && commands.contains("Send to Laser Raster Engine"),
                  "file commands remain available in menus");
            auto* pixels = ui.findChild<NumericControl*>("filmGrainSizePixels");
            check(pixels && !pixels->isEnabled(), "legacy size waits for actual source dimensions");
            const QString widePath = dir.filePath("wide-pixel-test.tif");
            {
                WriterOptions options; options.bitDepth=16;
                auto writer = openWriter(widePath.toStdString(), 34944, 2, 3, options);
                std::vector<float> rows(34944*2*3,0.5f);
                writer->writeRows(2,rows.data()); writer->finish();
            }
            check(ui.openImagePath(widePath), "load source for pixel-size conversion");
            check(Access::state(ui)==look, "displaying legacy grain in px leaves its rendering settings unchanged");
            pixels = ui.findChild<NumericControl*>("filmGrainSizePixels");
            check(pixels->isEnabled() && std::string(pixels->spec().units)=="px" &&
                  std::abs(pixels->value()-2.135)<0.00001, "pixel value uses actual full-resolution image width");
            pixels->setValue(3.5); pixels->valueCommitted(3.5);
            check(Access::state(ui)["grainLayers"][0]["parameters"]["grainSizePx"]==3.5,
                  "pixel edit stores an explicit source-pixel pitch");
            auto* history = ui.findChild<QUndoStack*>(); history->undo();
            check(Access::state(ui)==look, "undo restores exact legacy size settings");
            history->redo();
            const QString pixelPreset = dir.filePath("pixel-grain.json");
            saveFileAtomically(pixelPreset,QByteArray::fromStdString(Access::state(ui).dump()));
            check(ui.loadPresetPath(pixelPreset), "pixel-sized preset loads");
            check(ui.findChild<NumericControl*>("filmGrainSizePixels")->value()==3.5,
                  "pixel size survives preset round trip");
            check(ui.openImagePath(lockSource), "open second image size");
            check(ui.findChild<NumericControl*>("filmGrainSizePixels")->value()==3.5,
                  "explicit pixel grain stays the same size across source resolutions");
        }
        {
            MainWindow ui;
            auto* gamma = ui.findChild<NumericControl*>("base_gamma");
            auto* slider = gamma->findChild<QSlider*>();
            check(gamma->value()==0 && slider->value()*2==slider->minimum()+slider->maximum(),
                  "Gamma is neutral zero at the slider midpoint");
            const auto initial = Access::state(ui);
            gamma->valueCommitted(-0.8);
            check(std::abs(Access::baseState(ui)["gamma"].get<double>()-0.2)<1e-10,
                  "negative Gamma retains the original darker endpoint");
            ui.findChild<QUndoStack*>()->undo();
            check(Access::state(ui)==initial, "Gamma undo preserves exact original settings");
            ui.findChild<NumericControl*>("base_gamma")->valueCommitted(2);
            check(Access::baseState(ui)["gamma"]==3, "positive Gamma retains the original brighter endpoint");
            ui.findChild<NumericControl*>("base_gamma")->valueCommitted(0.2);
            check(std::abs(Access::baseState(ui)["gamma"].get<double>()-1.2)<1e-12,
                  "Gamma offset +0.2 means gamma 1.2");
            ui.findChild<NumericControl*>("base_gamma")->valueCommitted(-0.2);
            check(std::abs(Access::baseState(ui)["gamma"].get<double>()-0.8)<1e-12,
                  "Gamma offset -0.2 means gamma 0.8");
            ui.findChild<NumericControl*>("base_gamma")->valueCommitted(0);
            check(Access::baseState(ui)["gamma"]==1, "Gamma offset zero is true identity gamma");
            Access::resetFixture(ui);
            const auto legacy = Access::state(ui);
            check(ui.findChild<NumericControl*>("base_gamma")->value()==0.4, "legacy gamma 1.4 displays exactly offset 0.4");
            check(Access::state(ui)==legacy, "display conversion does not modify a legacy look");
            auto* hi = ui.findChild<NumericControl*>("base_hdr.highlight");
            auto* sh = ui.findChild<NumericControl*>("base_hdr.shadow");
            check(hi->spec().min==-1 && sh->spec().min==-1, "both HDR controls allow negative values");
            hi->valueCommitted(0.5);
            check(Access::baseState(ui)["hdr"]["highlight"]==-0.5, "rightward Highlights means brighter");
            sh->valueCommitted(-0.5);
            check(Access::baseState(ui)["hdr"]["shadow"]==-0.5, "leftward Shadows means darker");
            ui.findChild<QUndoStack*>()->undo();
            ui.findChild<QUndoStack*>()->undo();
            check(Access::state(ui)==legacy, "signed HDR edits undo without changing prior tone settings");
        }
        MainWindow window;
        if (const QByteArray capture = qgetenv("GRAIN_UI_CAPTURE"); !capture.isEmpty()) {
            window.show(); app.processEvents();
            check(window.grab().save(QString::fromUtf8(capture)), "save interface preview");
        }
        auto* history = window.findChild<QUndoStack*>();
        check(history && !history->canUndo(), "initial look is not an undo action");
        const auto initial = Access::state(window);
        auto roundTrip = [&](auto edit) {
            const auto before = Access::state(window);
            edit();
            const auto after = Access::state(window);
            check(before != after, "edit changes look");
            history->undo();
            check(Access::state(window) == before, "undo restores exact settings");
            history->redo();
            check(Access::state(window) == after, "redo restores exact settings");
        };
        roundTrip([&] { Access::add(window); });
        roundTrip([&] { Access::duplicate(window); });
        roundTrip([&] { Access::reorder(window); });
        roundTrip([&] { Access::toggle(window); });
        roundTrip([&] { Access::remove(window); });
        roundTrip([&] { Access::base(window, 1.25); });
        saveFileAtomically(preset, QByteArray::fromStdString(initial.dump()));
        roundTrip([&] { check(window.loadPresetPath(preset), "load valid preset"); });

        // Drive a real slider drag through many values in one mouse
        // gesture: one Undo must return all the way to the original value.
        // Commit-only wiring (NumericControl/TickSlider): the press begins
        // the gesture, moves are live-only, and the release commits once.
        const auto beforeDrag = Access::state(window);
        const int count = history->count();
        auto* slider = Access::slider(window);
        check(slider, "layer has a slider");
        slider->resize(400, 22); // real geometry so track positions map
        const QPoint pressAt(slider->width() - 10, slider->height() / 2);
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(pressAt),
                          QPointF(pressAt), Qt::LeftButton, Qt::LeftButton,
                          Qt::NoModifier);
        QApplication::sendEvent(slider, &press);
        for (int i = 1; i <= 6; ++i) {
            const QPoint at(pressAt.x() - i * 8, pressAt.y());
            QMouseEvent move(QEvent::MouseMove, QPointF(at), QPointF(at),
                             Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(slider, &move);
        }
        const QPoint relAt(pressAt.x() - 6 * 8, pressAt.y());
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(relAt),
                            QPointF(relAt), Qt::LeftButton, Qt::NoButton,
                            Qt::NoModifier);
        QApplication::sendEvent(slider, &release);
        check(history->count() == count + 1, "one drag is one undo command");
        const auto afterDrag = Access::state(window);
        history->undo();
        check(Access::state(window) == beforeDrag, "undo whole slider gesture");
        history->redo();
        check(Access::state(window) == afterDrag, "redo whole slider gesture");
        history->undo();
        Access::base(window, 1.4);
        check(!history->canRedo(), "a new edit discards the redo branch");
        while (history->canUndo()) history->undo();
        check(Access::state(window) == initial, "full history returns to initial look");

        // Exercise the real export dialog with ONLY the plate already on
        // disk. Cancelling its overwrite prompt must leave both files alone.
        check(window.openImagePath(dir.filePath("photo.v2.PNG")), "open source for export dialog");
        const QString exportPath = dir.filePath("new-output.PNG");
        const QString existingPlate = grainPlatePath(exportPath);
        saveFileAtomically(existingPlate, "keep this plate");
        bool askedAboutPlate = false;
        QTimer::singleShot(0, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            check(dialog, "export dialog opens");
            dialog->findChild<QLineEdit*>("exportPath")->setText(exportPath);
            dialog->findChild<QCheckBox*>("exportGrainPlate")->setChecked(true);
            QTimer::singleShot(0, [&] {
                auto* question = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                check(question, "existing plate triggers overwrite confirmation");
                askedAboutPlate = question->text().contains(existingPlate);
                question->done(QMessageBox::No);
            });
            dialog->accept();
        });
        Access::exportImage(window);
        check(askedAboutPlate, "confirmation names the actual plate destination");
        check(read(existingPlate) == "keep this plate" && !QFile::exists(exportPath),
              "declining plate overwrite changes neither destination");
        std::cout << "Grain editing history, gesture grouping, preset replacement and atomic file safety passed.\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
    return 0;
}
