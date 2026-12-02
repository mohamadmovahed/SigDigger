// SPDX-License-Identifier: GPL-3.0-or-later
// GUI tests (offscreen): open a signal, render the views, select, run tools and recipes.
#define CATCH_CONFIG_RUNNER
#ifdef SIGDIGGER_HAVE_DVBS2
// Before any Qt header: dvbs2rx has a method named slots(), which Qt defines as a macro.
#include "Dvbs2Gen.h"
#endif
#include "gui/MainWindow.h"
#include "gui/OpenRawDialog.h"
#include "gui/Panels.h"
#include "gui/PlotUtil.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QLineEdit>
#include <QPushButton>
#include "gui/Playback.h"
#ifdef SIGDIGGER_HAVE_DVBS2
#include "gui/Dvbs2Monitor.h"
#include "gui/Dvbs2Panel.h"
#endif
#include "gui/Recipe.h"
#include "gui/SpectrogramView.h"
#include "gui/SpectrumView.h"
#include "gui/TimeView.h"
#include "gui/ToolDialog.h"
#include "gui/ToolRegistry.h"
#include "python/PythonEngine.h"
#include "gui/ConstellationView.h"
#include "agent/AgentServer.h"
#include "gui/AgentPanel.h"
#include "gui/ChatPanel.h"
#include "gui/LivePanel.h"
#include "gui/OverviewBar.h"
#include "sdr/LiveCapture.h"

#include "core/SignalFile.h"
#include "dsp/Demod.h"
#include "dsp/Fir.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_session.hpp>
#include <catch2/catch_test_macros.hpp>

#include <QApplication>
#include <QElapsedTimer>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QWheelEvent>
#include <QLabel>
#include <QToolButton>

#include <optional>
#include <QTimer>

#include <cmath>
#include <random>

using namespace sd;
using Catch::Approx;

namespace {

/// QPSK at 8 samples/symbol on a +100 kHz carrier, 1 MS/s, plus a tone at -300 kHz and noise, written as cf32.
QString writeTestSignal(const QString& dir) {
    const auto c = makeConstellation(Modulation::QPSK);
    std::mt19937 rng(4);
    std::uniform_int_distribution<int> sym(0, 3);
    std::normal_distribution<float> noise(0.0f, 0.02f);
    std::vector<cf> up(40000 * 8, cf(0, 0));
    for (std::size_t i = 0; i < 40000; ++i) up[i * 8] = c.points[static_cast<std::size_t>(sym(rng))];
    std::vector<cf> x = filterVector(up, designRrc(0.35, 8, 10));
    for (std::size_t i = 0; i < x.size(); ++i) {
        const double a = kTwoPi * 0.1 * static_cast<double>(i);
        const double b = -kTwoPi * 0.3 * static_cast<double>(i);
        x[i] = x[i] * 2.0f * cf(static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a))) +
               0.3f * cf(static_cast<float>(std::cos(b)), static_cast<float>(std::sin(b))) + cf(noise(rng), noise(rng));
    }
    MemorySignal src(x);
    const QString path = dir + "/test_1Msps.cf32";
    std::string err;
    exportSignal(src, 0, x.size(), {1e6, 0, true}, {}, path.toStdString(), ExportContainer::Raw, SampleFormat{SampleType::F32, true}, nullptr, &err);
    return path;
}

bool waitIdle(MainWindow& w, int ms = 20000) {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        SignalView* v = w.currentView();
        if (!w.jobRunning() && (!v || (!v->spectrogram()->renderBusy() && !v->spectrum()->renderBusy() && !v->timeView()->renderBusy()))) {
            // One more round for queued results.
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            return true;
        }
    }
    return false;
}

ParamValues defaults(const ITool& tool) {
    ParamValues v;
    for (const ParamDef& p : tool.params()) {
        if (p.type == ParamDef::Type::Real) v.setReal(p.id, p.defaultReal);
        else if (p.type == ParamDef::Type::Text || p.type == ParamDef::Type::SaveFile) v.setText(p.id, p.defaultText);
        else v.set(p.id, p.defaultValue);
    }
    return v;
}

} // namespace

TEST_CASE("open a raw file and render the views") {
    QTemporaryDir dir;
    const QString path = writeTestSignal(dir.path());
    MainWindow w;
    w.resize(1200, 800);
    w.show();
    REQUIRE(w.openFile(path, false));
    REQUIRE(w.documentCount() == 1);
    SignalModel* m = w.currentModel();
    REQUIRE(m);
    CHECK(m->sampleRate() == Approx(1e6)); // from the file name
    CHECK(m->sampleCount() == 320000);
    REQUIRE(waitIdle(w));
    SignalView* v = w.currentView();
    CHECK_FALSE(v->spectrogram()->image().isNull());
    REQUIRE(v->spectrum()->psd());
    // The spectrum peak is the QPSK signal near +100 kHz or the tone at -300 kHz.
    const Psd& psd = *v->spectrum()->psd();
    const auto k = static_cast<std::size_t>(std::max_element(psd.averageDb.begin(), psd.averageDb.end()) - psd.averageDb.begin());
    const double f = psd.binFrequency(k, 1e6);
    CHECK((std::abs(f - 1e5) < 80e3 || std::abs(f + 3e5) < 2e3));

    // Zoom and waterfall layout.
    m->zoomTime(0.1, 1000);
    CHECK(m->viewLength() == Approx(32000));
    v->setLayoutMode(SignalView::Layout::Waterfall);
    REQUIRE(waitIdle(w));
    CHECK(v->spectrogram()->image().height() > v->spectrogram()->image().width() / 4);
    m->setTimeMode(TimeMode::Frequency);
    REQUIRE(waitIdle(w));
}

TEST_CASE("select a band, extract the channel, estimate and demodulate, save the recipe") {
    QTemporaryDir dir;
    const QString path = writeTestSignal(dir.path());
    MainWindow w;
    w.resize(1200, 800);
    w.show();
    REQUIRE(w.openFile(path, false));
    SignalModel* m = w.currentModel();
    m->setBand(100e3 - 90e3, 100e3 + 90e3);
    // Fill values come from the band.
    const ITool* channel = w.tools().find("filter.channel");
    REQUIRE(channel);
    ToolInput probe{*m->source(), m->info(), 0, m->sampleCount(), true, m->bandLow(), m->bandHigh(), {}};
    REQUIRE(fillValue(Fill::BandCenter, probe));
    CHECK(*fillValue(Fill::BandCenter, probe) == Approx(100e3));
    {
        ToolDialog dialog(*channel, probe, 0, 0);
        const ParamValues v = dialog.values();
        CHECK(v.real("center") == Approx(100e3));
        CHECK(v.real("bw") == Approx(180e3));
    }
    ParamValues cv = defaults(*channel);
    cv.setReal("center", 100e3);
    cv.setReal("bw", 180e3);
    cv.setReal("oversample", 500e3 / 180e3);
    REQUIRE(w.runToolWith(*channel, cv, false));
    REQUIRE(w.waitForJob());
    REQUIRE(w.documentCount() == 2);
    CHECK(w.currentModel()->sampleRate() == Approx(500e3).epsilon(1e-6));

    // Symbol rate estimate on the channel
    const ITool* rate = w.tools().find("analysis.symbolrate");
    REQUIRE(w.runToolWith(*rate, defaults(*rate), false));
    REQUIRE(w.waitForJob());
    const auto meas = w.currentMeasurements();
    REQUIRE(meas.count("symbol_rate"));
    CHECK(meas.at("symbol_rate") == Approx(125e3).epsilon(0.003));
    CHECK(w.reportText().contains("Symbol rate candidates"));

    // Demodulate QPSK: the rate is filled from the measurement.
    const ITool* psk = w.tools().find("demod.psk");
    ToolInput in2{*w.currentModel()->source(), w.currentModel()->info(), 0, w.currentModel()->sampleCount(), false, 0, 0, meas};
    ToolDialog pskDialog(*psk, in2, 0, 0);
    ParamValues pv = pskDialog.values();
    CHECK(pv.real("rate") == Approx(125e3).epsilon(0.003));
    pv.set("mod", 1);
    REQUIRE(w.runToolWith(*psk, pv, false));
    REQUIRE(w.waitForJob());
    REQUIRE(w.documentCount() == 3);
    REQUIRE(w.currentBits());
    CHECK(w.currentBits()->size() > 70000);
    CHECK(w.currentModel()->sampleRate() == Approx(125e3).epsilon(0.003));
    CHECK(w.reportText().contains("EVM"));

    // The tab's recipe has the three steps; run it again on the original signal.
    const QJsonArray recipe = w.currentRecipe();
    REQUIRE(recipe.size() == 3);
    CHECK(describeRecipe(recipe).size() == 3);
    QString err;
    REQUIRE(saveRecipe(dir.path(), "qpsk chain", recipe, &err));
    const auto list = listRecipes(dir.path());
    REQUIRE(list.size() == 1);
    const QJsonArray loaded = loadRecipe(list[0].second, &err);
    REQUIRE(loaded.size() == 3);
    w.setCurrentDocument(0);
    REQUIRE(w.runRecipeSteps(loaded, "qpsk chain"));
    REQUIRE(w.waitForJob());
    REQUIRE(w.documentCount() == 4);
    REQUIRE(w.currentBits());
    CHECK(w.currentBits()->size() > 70000);

    // Bits for BitDigger
    const QString bits = dir.path() + "/out.bits";
    REQUIRE(w.writeBits(bits, 64, &err));
    CHECK(QFileInfo(bits).size() == static_cast<qint64>((w.currentBits()->size() + 7) / 8));
    CHECK(QFileInfo::exists(bits + ".bitdigger"));
}

TEST_CASE("burst annotations and the example plugin") {
    QTemporaryDir dir;
    const QString path = writeTestSignal(dir.path());
    MainWindow w;
    w.show();
    REQUIRE(w.openFile(path, false));
    const ITool* bursts = w.tools().find("analysis.bursts");
    REQUIRE(bursts);
    ParamValues bv = defaults(*bursts);
    bv.setReal("threshold", 3.0);
    REQUIRE(w.runToolWith(*bursts, bv, false));
    REQUIRE(w.waitForJob());
    CHECK(w.reportText().contains("burst"));
#ifdef SIGDIGGER_TEST_PLUGIN_DIR
    ToolRegistry reg;
    const QStringList msgs = reg.loadPlugins({QStringLiteral(SIGDIGGER_TEST_PLUGIN_DIR)});
    INFO(msgs.join("\n").toStdString());
    REQUIRE(reg.find("example.power"));
#endif
}

TEST_CASE("playback moves a time window through the signal") {
    QTemporaryDir dir;
    const QString path = writeTestSignal(dir.path()); // 320000 samples at 1 MS/s = 0.32 s
    MainWindow w;
    w.resize(1200, 800);
    w.show();
    REQUIRE(w.openFile(path, false));
    SignalModel* m = w.currentModel();
    PlaybackController* p = w.playback();
    REQUIRE(p->model() == m);
    p->setWindowSeconds(0.02);
    CHECK(m->viewLength() == Approx(20000));
    CHECK(m->viewStart() == Approx(0));
    REQUIRE(waitIdle(w));

    // Steps by whole windows.
    p->stepForward();
    CHECK(m->viewStart() == Approx(20000));
    p->stepBack();
    CHECK(m->viewStart() == Approx(0));

    // A step that is a whole number of columns reuses the columns already computed.
    const double col = w.currentView()->spectrogram()->columnSamples();
    REQUIRE(col > 0);
    REQUIRE(p->advance(col * 10));
    CHECK(m->viewStart() == Approx(col * 10));
    REQUIRE(waitIdle(w));
    CHECK(w.currentView()->spectrogram()->lastReusedColumns() > 0);

    // Play at 0.1x real time for about half a second: the window moves about 50 ms of signal.
    p->rewind();
    p->setSpeed(0.1);
    p->play();
    CHECK(p->isPlaying());
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < 500) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    p->pause();
    const double moved = m->viewStart();
    CHECK(moved > 25000);
    CHECK(moved < 100000);
    CHECK(m->viewLength() == Approx(20000)); // the window keeps its length

    // At the end playback stops, or starts over with loop on.
    p->setSpeed(100.0);
    p->play();
    t.restart();
    while (p->isPlaying() && t.elapsed() < 5000) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK_FALSE(p->isPlaying());
    CHECK(m->viewEnd() == Approx(320000));
    p->setLoop(true);
    CHECK(p->advance(10000));
    CHECK(m->viewStart() < 1.0);

    // A tool on the visible window only.
    m->setView(100000, 20000);
    const ITool* params = w.tools().find("analysis.params");
    ParamValues v;
    for (const ParamDef& d : params->params()) {
        if (d.type == ParamDef::Type::Real) v.setReal(d.id, d.defaultReal);
        else v.set(d.id, d.defaultValue);
    }
    REQUIRE(w.runToolOnRange(*params, v, 100000, 120000));
    REQUIRE(w.waitForJob());
    CHECK(w.reportText().contains("20000 samples"));
    REQUIRE(w.currentRecipe().size() == 1);
    CHECK(w.currentRecipe()[0].toObject()["begin"].toString() == "100000");
}

TEST_CASE("spectrum and time plot keep updating while playing, even when they render slowly") {
    QTemporaryDir dir;
    const QString path = writeTestSignal(dir.path());
    MainWindow w;
    w.resize(1200, 800);
    w.show();
    REQUIRE(w.openFile(path, false));
    SignalModel* m = w.currentModel();
    // A large FFT makes the spectrum take longer than one playback frame.
    m->setFftSize(65536);
    PlaybackController* p = w.playback();
    p->setWindowSeconds(0.1);
    REQUIRE(waitIdle(w));
    SignalView* v = w.currentView();
    const int spectra = v->spectrum()->resultCount();
    const int plots = v->timeView()->resultCount();
    p->setSpeed(0.1); // slow enough not to reach the end
    p->play();
    QElapsedTimer t;
    t.start();
    // Wait for a few updates of each (fast in a release build, slow in an unoptimized one).
    while (t.elapsed() < 30000 && p->isPlaying() &&
           (v->spectrum()->resultCount() - spectra < 3 || v->timeView()->resultCount() - plots < 3)) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    CHECK(p->isPlaying()); // still playing: the updates below happened during playback
    const int spectraWhilePlaying = v->spectrum()->resultCount() - spectra;
    const int plotsWhilePlaying = v->timeView()->resultCount() - plots;
    p->pause();
    INFO("spectrum updates " << spectraWhilePlaying << ", time plot updates " << plotsWhilePlaying);
    CHECK(spectraWhilePlaying >= 3);
    CHECK(plotsWhilePlaying >= 3);
    REQUIRE(waitIdle(w));
}

TEST_CASE("a raw file asks for its format every time it is opened") {
    QTemporaryDir dir;
    // ci16 samples in a .data file: the extension says nothing about the format.
    std::vector<cf> x(48000);
    for (std::size_t i = 0; i < x.size(); ++i) x[i] = cf(0.5f * std::cos(0.1f * i), 0.5f * std::sin(0.1f * i));
    MemorySignal src(x);
    const QString path = dir.path() + "/capture.data";
    std::string err;
    REQUIRE(exportSignal(src, 0, x.size(), {1e6, 0, true}, {}, path.toStdString(), ExportContainer::Raw,
                         SampleFormat{SampleType::I16, true}, nullptr, &err));
    MainWindow w;
    w.show();
    int dialogs = 0;
    QString formatShown;
    // Answers the dialog when it appears: the first time picks ci16 at 48 kS/s, later only reads what it shows.
    auto answer = [&](bool choose) {
        QTimer::singleShot(100, [&, choose] {
            auto* d = qobject_cast<OpenRawDialog*>(QApplication::activeModalWidget());
            if (!d) return;
            ++dialogs;
            auto* format = d->findChild<QComboBox*>();
            if (choose) {
                for (int i = 0; i < format->count(); ++i) {
                    if (format->itemText(i).contains("(ci16_le)")) format->setCurrentIndex(i);
                }
                d->findChildren<QLineEdit*>()[0]->setText("48k");
            }
            formatShown = format->currentText();
            d->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click();
        });
    };
    answer(true);
    REQUIRE(w.openFile(path));
    CHECK(dialogs == 1);
    CHECK(w.currentModel()->sampleCount() == 48000);
    CHECK(w.currentModel()->sampleRate() == Approx(48e3));
    answer(false);
    REQUIRE(w.openFile(path));
    CHECK(dialogs == 2); // asked again
    CHECK(formatShown.contains("(ci16_le)")); // starting from the last choice
    CHECK(w.currentModel()->sampleRate() == Approx(48e3));
    // Self-describing files do not ask.
    const QString meta = dir.path() + "/capture2";
    REQUIRE(exportSignal(src, 0, x.size(), {1e6, 0, true}, {}, meta.toStdString(), ExportContainer::SigMF,
                         SampleFormat{SampleType::I16, true}, nullptr, &err));
    REQUIRE(w.openFile(meta + ".sigmf-meta"));
    CHECK(dialogs == 2);
}

TEST_CASE("the sample rate and center frequency can be edited and are remembered") {
    QTemporaryDir dir;
    std::vector<cf> x(48000, cf(0.1f, 0.0f));
    MemorySignal src(x);
    const QString base = dir.path() + "/rec";
    std::string err;
    const std::vector<Annotation> anns{{1000, 2000, -1000.0, 1000.0, "mark", ""}};
    REQUIRE(exportSignal(src, 0, x.size(), {48000.0, 100e6, true}, anns, base.toStdString(), ExportContainer::SigMF,
                         SampleFormat{SampleType::F32, true}, nullptr, &err));
    {
        MainWindow w;
        w.show();
        REQUIRE(w.openFile(base + ".sigmf-meta"));
        REQUIRE(w.currentModel()->sampleRate() == Approx(48000.0));
        // Edit in the Signal panel and apply.
        auto* panel = w.findChild<SignalPanel*>();
        REQUIRE(panel);
        const auto edits = panel->findChildren<QLineEdit*>();
        REQUIRE(edits.size() == 2);
        edits[0]->setText("96k");
        edits[1]->setText("433.92M");
        for (QPushButton* b : panel->findChildren<QPushButton*>()) {
            if (b->text() == "Apply") b->click();
        }
        SignalModel* m = w.currentModel();
        CHECK(m->sampleRate() == Approx(96000.0));
        CHECK(m->info().centerFrequency == Approx(433.92e6));
        CHECK(m->sampleCount() == 48000); // same samples, now 0.5 s
        REQUIRE(m->annotations().size() == 1);
        CHECK(m->annotations()[0].freqHigh == Approx(2000.0)); // band scaled with the rate
        // Through the window API too, e.g. back to 48 kS/s keeps the new center frequency.
        w.setCurrentSignalInfo({64000.0, 433.92e6, true});
        CHECK(m->sampleRate() == Approx(64000.0));
        CHECK(m->annotations()[0].freqHigh == Approx(2000.0 * 64.0 / 96.0));
    }
    // Reopened later: the edited values are used instead of the SigMF header's.
    MainWindow w2;
    w2.show();
    REQUIRE(w2.openFile(base + ".sigmf-meta"));
    CHECK(w2.currentModel()->sampleRate() == Approx(64000.0));
    CHECK(w2.currentModel()->info().centerFrequency == Approx(433.92e6));
}

namespace {
/// Fraction of pixel columns in the right 30 % of a plot that are only background (not drawn).
double undrawnColumns(QWidget* w, const QRect& r) {
    const QImage img = w->grab().toImage();
    const QColor bg = plotColors().background;
    int bad = 0, all = 0;
    for (int x = r.left() + r.width() * 7 / 10; x < r.right() - 2; x += 3) {
        int column = 0, rows = 0;
        for (int y = r.top() + 2; y < r.bottom() - 2; y += 3, ++rows) column += QColor(img.pixel(x, y)) == bg;
        bad += column > rows * 9 / 10;
        ++all;
    }
    return all ? static_cast<double>(bad) / all : 0.0;
}
} // namespace

TEST_CASE("playback never shows undrawn parts of the spectrogram or time plot") {
    QTemporaryDir dir;
    const QString path = writeTestSignal(dir.path());
    MainWindow w;
    w.resize(1200, 800);
    w.show();
    REQUIRE(w.openFile(path, false));
    SignalModel* m = w.currentModel();
    m->setFftSize(65536); // a slow spectrogram: it cannot follow the requested speed
    PlaybackController* p = w.playback();
    p->setWindowSeconds(0.04);
    REQUIRE(waitIdle(w));
    SignalView* v = w.currentView();
    p->setSpeed(0.2);
    p->play();
    QElapsedTimer t;
    t.start();
    double worst = 0.0;
    int frames = 0;
    // At least 8 frames and some movement (fast in a release build, slow in an unoptimized one).
    while (p->isPlaying() && t.elapsed() < 30000 && (frames < 8 || m->viewStart() == 0.0)) {
        QElapsedTimer s;
        s.start();
        while (s.elapsed() < 80) QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        worst = std::max({worst, undrawnColumns(v->spectrogram(), v->spectrogram()->plotRect()),
                          undrawnColumns(v->timeView(), v->timeView()->plotRect())});
        ++frames;
    }
    const double moved = m->viewStart();
    p->pause();
    CHECK(frames >= 8);
    CHECK(worst == 0.0);
    CHECK(moved > 0.0); // it did move (as fast as the views could draw)
    REQUIRE(waitIdle(w));
}

#ifdef SIGDIGGER_HAVE_DVBS2
TEST_CASE("the DVB-S2 panel decodes what is played") {
    QTemporaryDir dir;
    // QPSK 1/2 short frames carrying a transport stream, 1 MBd at 4 MS/s, about 0.5 s.
    const test::Sent sent = test::transmit("QPSK 1/2", dvbs2rx::FrameSize::kShort, false, 60, 4, 0.20, 0.002, 10.0);
    MemorySignal src(sent.iq);
    const QString path = dir.path() + "/dvbs2_4Msps.cf32";
    std::string err;
    REQUIRE(exportSignal(src, 0, sent.iq.size(), {4e6, 0, true}, {}, path.toStdString(), ExportContainer::Raw,
                         SampleFormat{SampleType::F32, true}, nullptr, &err));
    MainWindow w;
    w.resize(1400, 900);
    w.show();
    REQUIRE(w.openFile(path, false));
    Dvbs2Monitor* mon = w.dvbs2Monitor();
    REQUIRE(mon);
    REQUIRE(w.dvbs2Panel());
    Dvbs2Settings s = mon->settings();
    s.symbolRate = 1e6;
    s.carrierOffset = 0.0;
    s.rolloff = 0.20;
    s.gold = 0;
    mon->setSettings(s);
    mon->setWaitForDecoder(true);
    SignalModel* m = w.currentModel();
    PlaybackController* p = w.playback();
    p->setWindowSeconds(0.02);
    REQUIRE(waitIdle(w));
    mon->setEnabled(true);
    // The panel shows settings made elsewhere.
    {
        const auto edits = w.dvbs2Panel()->findChildren<QLineEdit*>();
        REQUIRE(edits.size() >= 2); // symbol rate, carrier (and the Gold code spin box's own editor)
        CHECK(edits[0]->text() == "1M");
        CHECK(edits[1]->text() == "0");
        CHECK(w.dvbs2Panel()->findChildren<QCheckBox*>()[0]->isChecked());
    }

    // While playing, frames are decoded close behind the view (not only at the end of the signal).
    p->setSpeed(0.05);
    p->play();
    QElapsedTimer early;
    early.start();
    while (mon->status().framesOk == 0 && early.elapsed() < 20000) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK(mon->status().framesOk > 0);
    CHECK(m->viewEnd() < 0.6 * static_cast<double>(m->sampleCount())); // long before the end
    CHECK(mon->status().headerModcod == "QPSK 1/2");
    p->pause();

    // Play to the end: playback waits for the decoder, so every frame is decoded.
    p->setSpeed(1.0);
    p->play();
    QElapsedTimer t;
    t.start();
    while (p->isPlaying() && t.elapsed() < 60000) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK_FALSE(p->isPlaying());
    t.restart();
    while (mon->busy() && t.elapsed() < 20000) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 200);
    Dvbs2Status st = mon->status();
    INFO(w.dvbs2Panel()->statusText().toStdString());
    CHECK(st.modcod == "QPSK 1/2");
    CHECK(st.framesOk >= 50); // all but the frames needed to acquire
    CHECK(st.framesFailed == 0);
    CHECK(st.tsPackets > 200);
    CHECK(st.carrierHz == Approx(8000.0).margin(300)); // 0.002 cycles/sample at 4 MS/s
    CHECK(mon->decodedTo() == m->sampleCount());
    CHECK_FALSE(mon->constellation().empty());
    CHECK(w.dvbs2Panel()->statusText().contains("QPSK 1/2"));

    // A jump back restarts the decoder at the new place.
    p->rewind();
    CHECK(mon->decodedTo() < 100000);
    t.restart();
    while (mon->busy() && t.elapsed() < 20000) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK(mon->decodedTo() == static_cast<SamplePos>(m->viewEnd()));
    CHECK(mon->status().framesOk < st.framesOk); // counting started again

    // Off: nothing is decoded any more.
    mon->setEnabled(false);
    p->stepForward();
    CHECK_FALSE(mon->busy());
}
#endif

TEST_CASE("Max speed plays as fast as the views draw, skipping nothing; the constellation follows") {
    QTemporaryDir dir;
    const QString path = writeTestSignal(dir.path());
    MainWindow w;
    w.resize(1200, 800);
    w.show();
    REQUIRE(w.openFile(path, false));
    SignalModel* m = w.currentModel();
    PlaybackController* p = w.playback();
    p->setWindowSeconds(0.02);
    REQUIRE(waitIdle(w));
    ConstellationView* c = w.constellationView();
    REQUIRE(c->isVisible());

    p->setSpeed(0.0001); // ignored in best effort
    p->setBestEffort(true);
    double last = m->viewStart();
    double maxStep = 0.0;
    int steps = 0;
    std::vector<cf> firstPoints;
    bool constellationMoved = false;
    QObject::connect(m, &SignalModel::viewChanged, &w, [&] {
        maxStep = std::max(maxStep, m->viewStart() - last);
        last = m->viewStart();
        ++steps;
    });
    p->play();
    QElapsedTimer t;
    t.start();
    while (p->isPlaying() && t.elapsed() < 60000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        if (firstPoints.empty() && c->pointCount() > 0 && m->viewStart() > 0) firstPoints = c->points();
        if (!firstPoints.empty() && c->points() != firstPoints) constellationMoved = true;
    }
    CHECK_FALSE(p->isPlaying());                  // reached the end on its own, far faster than 0.0001x
    CHECK(m->viewEnd() == Approx(320000));
    // Steps of about 1/8 window (plus the rounding to whole spectrogram columns): every sample is shown.
    CHECK(maxStep <= m->viewLength() * 0.15);
    CHECK(steps >= 100);
    CHECK(constellationMoved);
    CHECK(c->pointCount() > 0);
    p->setBestEffort(false);
}

TEST_CASE("hand tool, overview bar, visible span and spectrum settings") {
    QTemporaryDir dir;
    const QString path = writeTestSignal(dir.path());
    MainWindow w;
    w.resize(1200, 800);
    w.show();
    REQUIRE(w.openFile(path, false));
    REQUIRE(w.openFile(path, false)); // a second tab: settings apply to every tab
    REQUIRE(w.documentCount() == 2);
    SignalModel* m = w.currentModel();
    SignalView* v = w.currentView();
    m->setView(100000, 20000);
    REQUIRE(waitIdle(w));

    // Status bar: the visible time span.
    CHECK(w.viewSpanText() == "Showing 100 ms .. 120 ms (20 ms)");
    CHECK(w.findChild<QLabel*>("statusView")->text() == w.viewSpanText());

    SECTION("hand tool: dragging moves through time instead of selecting") {
        w.setHandTool(true);
        CHECK(m->handTool());
        TimeView* t = v->timeView();
        const QRect r = t->plotRect();
        const QPoint a(r.center().x(), r.center().y()), b(a.x() - r.width() / 2, a.y());
        QTest::mousePress(t, Qt::LeftButton, {}, a);
        QTest::mouseMove(t, b);
        QTest::mouseRelease(t, Qt::LeftButton, {}, b);
        CHECK_FALSE(m->hasSelection());
        CHECK(m->viewStart() == Approx(110000).margin(200)); // half a window later
        CHECK(m->viewLength() == Approx(20000));
        // The same in the spectrogram (time) and the spectrum (frequency).
        SpectrogramView* sg = v->spectrogram();
        const QRect sr = sg->plotRect();
        QTest::mousePress(sg, Qt::LeftButton, {}, sr.center());
        QTest::mouseMove(sg, sr.center() + QPoint(sr.width() / 4, 0));
        QTest::mouseRelease(sg, Qt::LeftButton, {}, sr.center() + QPoint(sr.width() / 4, 0));
        CHECK(m->viewStart() == Approx(105000).margin(300));
        CHECK_FALSE(m->hasSelection());
        // Every tab, and off again.
        w.setCurrentDocument(1);
        CHECK(w.currentModel()->handTool());
        w.setHandTool(false);
        CHECK_FALSE(w.currentModel()->handTool());
        w.setCurrentDocument(0);
        QTest::mousePress(t, Qt::LeftButton, {}, a);
        QTest::mouseMove(t, b);
        QTest::mouseRelease(t, Qt::LeftButton, {}, b);
        CHECK(m->hasSelection()); // dragging selects again
    }
    SECTION("overview bar: shows and moves the visible part") {
        OverviewBar* o = v->overview();
        QElapsedTimer t;
        t.start();
        while (o->envelopeColumns() == 0 && t.elapsed() < 10000) QTest::qWait(20);
        CHECK(o->envelopeColumns() == 1024);
        const QRectF wr = o->windowRect();
        CHECK(wr.width() > 2);
        // Click elsewhere: the window jumps there (centered).
        const QPoint far(static_cast<int>(wr.right()) + 200, o->height() / 3);
        QTest::mouseClick(o, Qt::LeftButton, {}, far);
        CHECK(m->viewStart() > 120000);
        CHECK(m->viewLength() == Approx(20000));
        // Drag the window back to the start.
        const double before = m->viewStart();
        const QPoint grab = o->windowRect().center().toPoint();
        QTest::mousePress(o, Qt::LeftButton, {}, grab);
        QTest::mouseMove(o, QPoint(0, grab.y()));
        QTest::mouseRelease(o, Qt::LeftButton, {}, QPoint(0, grab.y()));
        CHECK(m->viewStart() < before);
        CHECK(m->viewStart() == Approx(0));
        // Double click: everything.
        QTest::mouseDClick(o, Qt::LeftButton, {}, grab);
        CHECK(m->viewLength() == Approx(320000));
    }
    SECTION("spectrum: traces, averaging, hold and vertical axis") {
        SpectrumView* sp = v->spectrum();
        REQUIRE(sp->psd());
        REQUIRE(sp->averageTrace().size() == sp->psd()->size());
        for (std::size_t i = 0; i < sp->averageTrace().size(); i += 97) {
            CHECK(sp->minTrace()[i] <= sp->averageTrace()[i] + 0.01f);
            CHECK(sp->averageTrace()[i] <= sp->maxTrace()[i] + 0.01f);
        }
        // Persistent max hold keeps the extremes while the window moves.
        SpectrumSettings st = w.spectrumSettings();
        st.minHold = true;
        st.persistentHold = true;
        w.setSpectrumSettings(st);
        const std::vector<float> max1 = sp->maxTrace();
        m->setView(200000, 20000);
        REQUIRE(waitIdle(w));
        const std::vector<float> max2 = sp->maxTrace();
        REQUIRE(max2.size() == max1.size());
        for (std::size_t i = 0; i < max1.size(); i += 53) CHECK(max2[i] >= max1[i] - 0.01f);
        // Averaging: the new average lies between the old and the current one.
        st.persistentHold = false;
        st.averaging = 0.5;
        w.setSpectrumSettings(st);
        CHECK(w.currentView()->spectrum()->settings().averaging == 0.5);
        w.setCurrentDocument(1);
        CHECK(w.currentView()->spectrum()->settings().averaging == 0.5); // every tab
        w.setCurrentDocument(0);
        // Manual vertical axis, from settings ...
        st.autoRange = false;
        st.rangeLow = -90;
        st.rangeHigh = -10;
        w.setSpectrumSettings(st);
        CHECK(sp->rangeLow() == -90.0f);
        CHECK(sp->rangeHigh() == -10.0f);
        // ... or the wheel over the dB axis (zooms around the pointer), and a double click back to automatic.
        const QRect r = sp->plotRect();
        const QPoint axis(r.left() / 2, r.center().y());
        QWheelEvent wheel(axis, sp->mapToGlobal(axis), QPoint(), QPoint(0, 120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(sp, &wheel);
        CHECK(sp->rangeHigh() - sp->rangeLow() < 80.0f);
        CHECK_FALSE(w.spectrumSettings().autoRange);
        QTest::mouseDClick(sp, Qt::LeftButton, {}, axis);
        CHECK(w.spectrumSettings().autoRange);
        // Traces off.
        st = w.spectrumSettings();
        st.maxHold = false;
        w.setSpectrumSettings(st);
        CHECK_FALSE(sp->settings().maxHold);
        CHECK(w.findChild<QAction*>() != nullptr);
        // The settings popup opens from the corner button.
        sp->settingsButton()->click();
        QTest::qWait(50);
        CHECK(w.findChild<QWidget*>("spectrumSettingsPanel") != nullptr);
    }
}

TEST_CASE("AI agents work on the window's tabs with the user's permission") {
    QTemporaryDir dir;
    const QString path = writeTestSignal(dir.path());
    MainWindow w;
    w.show();
    REQUIRE(w.openFile(path, false));
    agent::AgentServer* server = w.agentServer();
    REQUIRE(server);
    auto callSync = [&](const QString& name, const QJsonObject& args, bool approve = true) {
        std::optional<agent::CallResult> result;
        server->callTool(name, args, [&](const agent::CallResult& r) { result = r; });
        QElapsedTimer t;
        t.start();
        while (!result && t.elapsed() < 30000) {
            if (w.agentPanel()->pendingApprovals() > 0) w.agentPanel()->answerFirst(approve);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        }
        REQUIRE(result);
        return *result;
    };

    // Snapshots of the tabs: what the agents read.
    const auto tabs = w.tabs();
    REQUIRE(tabs.size() == 1);
    CHECK(tabs[0].current);
    CHECK(tabs[0].info.sampleRate == 1e6);
    agent::CallResult r = callSync("list_tabs", {});
    CHECK(r.text.contains("tab 1 (current)"));
    r = callSync("spectrum", {{"bins", 0}});
    INFO(r.text.toStdString());
    CHECK(r.text.contains("Strongest bin: -10.6 dB at -300.049 kHz")); // the test signal's tone

    // View actions are allowed by default and change the views.
    SignalModel* m = w.currentModel();
    r = callSync("select", {{"start", 1000}, {"length", 5000}, {"band_low", "50k"}, {"band_high", "150k"}});
    INFO(r.text.toStdString());
    CHECK_FALSE(r.isError);
    CHECK(m->selectionStart() == 1000);
    CHECK(m->selectionEnd() == 6000);
    CHECK(m->hasBand());
    CHECK(m->bandLow() == 50e3);
    r = callSync("annotate", {{"start", 2000}, {"length", 100}, {"label", "found it"}});
    CHECK_FALSE(r.isError);
    REQUIRE(m->annotations().size() >= 1);
    CHECK(m->annotations().back().label == "found it");
    r = callSync("set_view", {{"start_time", 0.01}, {"duration", "5m"}});
    CHECK_FALSE(r.isError);
    CHECK(m->viewStart() == Approx(10000));
    CHECK(m->viewLength() == Approx(5000));

    // Opening a tab asks the user: declined, then allowed.
    const QJsonObject demod{{"tool", "demod.psk"}, {"band_low", "50k"}, {"band_high", "150k"},
                            {"params", QJsonObject{{"mod", "QPSK"}, {"rate", "125k"}, {"carrier", "100k"}}}};
    r = callSync("open_tool_output", demod, false);
    CHECK(r.isError);
    CHECK(w.documentCount() == 1);
    r = callSync("open_tool_output", demod, true);
    INFO(r.text.toStdString());
    CHECK_FALSE(r.isError);
    CHECK(r.text.contains("Opened tab 2"));
    REQUIRE(w.documentCount() == 2);
    CHECK(w.currentIndex() == 1);
    CHECK(w.currentBits());
    CHECK(w.currentRecipe().size() == 1); // recorded as a recipe step
    r = callSync("read_bits", {{"length", 32}});
    CHECK_FALSE(r.isError);

    // The chat panel's sample links select in the current tab.
    w.setCurrentDocument(0);
    emit w.chatPanel()->selectSamples(300, 200);
    CHECK(w.currentModel()->selectionStart() == 300);
    CHECK(w.currentModel()->selectionEnd() == 500);
    CHECK(ChatPanel::linkify("see samples 10-20 and `samples 1-2`").contains("(sd://samples/10/20)"));
    CHECK_FALSE(ChatPanel::linkify("`samples 1-2`").contains("sd://"));
}

TEST_CASE("a live tab follows the receiver, records, takes snapshots and stops") {
    MainWindow w;
    w.show();
    SdrBackend* sim = nullptr;
    for (const auto& b : w.sdrBackends()) {
        if (b->name() == "Simulated") sim = b.get();
    }
    REQUIRE(sim);
    SdrSettings s;
    s.sampleRate = 1e6;
    s.centerFrequency = 100e6;
    QString error;
    const int tab = w.openLive(*sim, {}, s, 2.0, &error);
    INFO(error.toStdString());
    REQUIRE(tab >= 0);
    LiveCapture* cap = w.currentCapture();
    REQUIRE(cap);
    CHECK(w.livePanel()->capture() == cap);
    SignalModel* m = w.currentModel();
    CHECK(m->info().centerFrequency == 100e6);

    // The view grows to half a second and then moves with the newest samples.
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < 15000 && !(m->viewLength() >= 499000 && m->sampleCount() > 800000)) QTest::qWait(20);
    CHECK(m->viewLength() >= 499000);
    const double start1 = m->viewStart();
    t.restart();
    while (t.elapsed() < 10000 && m->viewStart() <= start1 + 100000) QTest::qWait(20);
    CHECK(m->viewStart() > start1 + 100000);
    CHECK(static_cast<double>(m->sampleCount()) - m->viewEnd() < 0.5e6);

    // Follow off: the view stays.
    w.livePanel()->setFollow(false);
    QTest::qWait(100);
    const double frozen = m->viewStart();
    QTest::qWait(300);
    CHECK(m->viewStart() == frozen);
    w.livePanel()->setFollow(true);

    // Snapshot of a selection: a normal tab tools can run on.
    const int docs = w.documentCount();
    const auto end = static_cast<SamplePos>(m->viewEnd());
    m->setSelection(end - 100000, end);
    const int snap = w.snapshot();
    REQUIRE(snap == docs);
    CHECK(w.currentModel()->sampleCount() == 100000);
    CHECK(w.currentCapture() == nullptr);
    CHECK(w.currentModel()->info().sampleRate == 1e6);

    // Record, then the recording opens as a tab.
    w.setCurrentDocument(tab);
    QTemporaryDir dir;
    REQUIRE(w.toggleRecording(dir.filePath("capture.sigmf-meta")));
    t.restart(); // progress-based: slow (debug, loaded) machines generate the simulated signal slower
    while (t.elapsed() < 15000 && cap->stats().recorded <= 150000) QTest::qWait(20);
    REQUIRE(w.toggleRecording());
    CHECK(w.documentCount() == docs + 2);
    CHECK(w.currentModel()->sampleCount() > 100000);
    CHECK(w.currentModel()->info().centerFrequency == 100e6);

    w.setCurrentDocument(tab);
    QMetaObject::invokeMethod(w.livePanel(), "stopRequested");
    CHECK_FALSE(cap->running());
    const auto count = cap->signal()->sampleCount();
    QTest::qWait(100);
    CHECK(cap->signal()->sampleCount() == count);
}

#ifdef SIGDIGGER_TEST_MODULE_DIR
TEST_CASE("Python tools and the console work in the window") {
    PythonEngine::setModuleDirectory(SIGDIGGER_TEST_MODULE_DIR); // before the window loads the module
    qputenv("SIGDIGGER_SCRIPT_PATH", SIGDIGGER_TEST_SCRIPTS_DIR);
    QTemporaryDir dir;
    const QString path = writeTestSignal(dir.path());
    MainWindow w;
    w.show();
    REQUIRE(PythonEngine::instance().isAvailable());
    REQUIRE(w.openFile(path, false));
    const ITool* power = w.tools().find("python.power_report");
    REQUIRE(power);
    REQUIRE(w.runToolWith(*power, defaults(*power), false));
    REQUIRE(w.waitForJob());
    CHECK(w.reportText().contains("Mean power"));

    const ITool* decimate = w.tools().find("python.decimate");
    REQUIRE(decimate);
    const int before = w.documentCount();
    REQUIRE(w.runToolWith(*decimate, defaults(*decimate), false));
    REQUIRE(w.waitForJob());
    CHECK(w.documentCount() == before + 1);

    auto& py = PythonEngine::instance();
    CHECK(py.execute("sd.select(10, 30); sd.selection()") == "(10, 30)\n");
    CHECK(py.execute("s = sd.open_samples(sd.signal().samples(0, 100), name='py'); len(sd.signal())") == "100\n");
    CHECK(w.documentCount() == before + 2);
    w.reloadPythonTools(); // tools are replaced, not duplicated
    CHECK(w.tools().find("python.decimate"));
    qunsetenv("SIGDIGGER_SCRIPT_PATH");
}
#endif

int main(int argc, char* argv[]) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QApplication::setOrganizationName("SigDiggerTests");
    QApplication::setApplicationName("SigDiggerTests");
    QStandardPaths::setTestModeEnabled(true);
    QSettings().clear();
    return Catch::Session().run(argc, argv);
}
