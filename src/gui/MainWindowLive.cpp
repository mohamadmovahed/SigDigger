// SPDX-License-Identifier: GPL-3.0-or-later
// Main window: live SDR tabs (open, follow the newest samples, tune, record, snapshot, stop).
#include "gui/MainWindow.h"

#include "core/Units.h"
#include "gui/LivePanel.h"
#include "gui/MainWindowUtil.h"
#include "gui/Playback.h"
#include "gui/SpectrogramView.h"
#include "gui/SpectrumView.h"
#include "gui/TimeView.h"
#include "sdr/LiveCapture.h"
#include "sdr/SdrDevice.h"

#include <QDateTime>
#include <QDir>
#include <QDockWidget>
#include <QFileDialog>
#include <QMessageBox>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTimer>

#include <algorithm>
#include <cmath>

namespace sd {

using namespace mainwindow;

namespace {
constexpr std::uint64_t kMaxHistorySamples = std::uint64_t{1} << 27; // 1 GiB of complex floats
}

void MainWindow::createLiveDock() {
    m_sdrBackends = makeSdrBackends();
    m_livePanel = new LivePanel(this);
    m_liveDock = new QDockWidget(tr("Live"), this);
    m_liveDock->setObjectName("liveDock");
    m_liveDock->setWidget(m_livePanel);
    addDockWidget(Qt::RightDockWidgetArea, m_liveDock);
    tabifyDockWidget(m_signalDock, m_liveDock);
    m_signalDock->raise();
    m_liveDock->hide();

    connect(m_livePanel, &LivePanel::followChanged, this, [this](bool on) {
        if (Document* d = current(); d && d->live) d->follow = on;
        followLive();
    });
    connect(m_livePanel, &LivePanel::retuned, this, [this](double) {
        Document* d = current();
        if (!d || !d->live) return;
        SignalInfo info = d->model->info();
        info.centerFrequency = d->live->info().centerFrequency;
        d->model->setInfo(info);
        updateSignalPanel();
    });
    connect(m_livePanel, &LivePanel::recordRequested, this, [this] { toggleRecording(); });
    connect(m_livePanel, &LivePanel::snapshotRequested, this, [this] { snapshot(); });
    connect(m_livePanel, &LivePanel::stopRequested, this, &MainWindow::stopLive);

    m_liveTimer = new QTimer(this);
    m_liveTimer->setInterval(30);
    connect(m_liveTimer, &QTimer::timeout, this, &MainWindow::followLive);
    m_liveTimer->start();
}

void MainWindow::openLiveDialog() {
    std::vector<SdrBackend*> backends;
    for (const auto& b : m_sdrBackends) backends.push_back(b.get());
    LiveDialog dialog(backends, this);
    while (dialog.exec() == QDialog::Accepted) {
        QString error;
        if (openLive(*dialog.backend(), dialog.deviceArgs(), dialog.settings(), dialog.historySeconds(), &error) >= 0) return;
        QMessageBox::warning(this, tr("Open Live SDR"), error);
    }
}

int MainWindow::openLive(SdrBackend& backend, const QString& args, const SdrSettings& settings, double historySeconds,
                         QString* error) {
    std::string err;
    auto fail = [&](const QString& what) {
        if (error) *error = what + QStringLiteral(": ") + qs(err);
        return -1;
    };
    std::unique_ptr<SdrDevice> device = backend.open(args.toStdString(), &err);
    if (!device) return fail(tr("Cannot open the device"));
    if (!device->configure(settings, &err)) return fail(tr("Cannot configure the device"));
    const SdrSettings actual = device->settings();
    const auto history = static_cast<std::uint64_t>(
        std::clamp(historySeconds * actual.sampleRate, 65536.0, static_cast<double>(kMaxHistorySamples)));
    const QString title = tr("Live %1").arg(qs(formatFrequency(actual.centerFrequency)));
    auto capture = std::make_shared<LiveCapture>(std::move(device), history, title.toStdString());
    if (!capture->start(&err)) return fail(tr("Cannot start receiving"));

    auto doc = std::make_unique<Document>();
    doc->title = title;
    doc->origin = tr("Live from %1").arg(qs(capture->device().description()));
    doc->source = capture->signal();
    doc->model = new SignalModel(doc->source, capture->info());
    doc->live = capture;
    doc->liveWindow = std::min(static_cast<double>(history), actual.sampleRate * 0.5);
    const int index = addDocument(std::move(doc));
    m_liveDock->show();
    m_liveDock->raise();
    statusBar()->showMessage(tr("Receiving from %1").arg(qs(capture->device().description())), 4000);
    return index;
}

LiveCapture* MainWindow::currentCapture() const {
    const Document* d = current();
    return d ? d->live.get() : nullptr;
}

void MainWindow::followLive() {
    Document* d = current();
    if (!d || !d->live) return;
    m_livePanel->refresh();
    if (++m_liveTicks % 10 == 0) updateStatus(); // the sample count grows
    if (!d->follow || m_playback->isPlaying()) return;
    SignalModel* m = d->model;
    SignalView* v = d->view;
    if (v->spectrogram()->renderBusy() || v->spectrum()->renderBusy() || v->timeView()->renderBusy()) return; // never outrun the views
    const auto count = static_cast<double>(m->sampleCount());
    if (count < 16) return;
    if (d->liveSetLength > 0 && std::abs(m->viewLength() - d->liveSetLength) > 0.5) d->liveWindow = m->viewLength(); // zoomed
    const double len = std::min(d->liveWindow, count);
    double start = count - len;
    if (len == m->viewLength()) {
        // Step by whole spectrogram columns, so the spectrogram reuses what it has drawn (as during playback).
        const double q = v->spectrogram()->columnSamples();
        double delta = start - m->viewStart();
        if (q > 0 && delta < len) delta = std::floor(delta / q) * q;
        if (delta <= 0) return;
        start = m->viewStart() + delta;
    }
    m->setView(start, len);
    d->liveSetLength = m->viewLength();
}

int MainWindow::snapshot() {
    Document* d = current();
    if (!d) return -1;
    SignalModel* m = d->model;
    SamplePos a = 0, b = 0;
    if (m->hasSelection()) {
        a = m->selectionStart();
        b = m->selectionEnd();
    } else {
        a = static_cast<SamplePos>(std::max(0.0, std::floor(m->viewStart())));
        b = static_cast<SamplePos>(std::min(std::ceil(m->viewEnd()), static_cast<double>(m->sampleCount())));
    }
    if (d->live) a = std::max<SamplePos>(a, d->live->signal()->firstKept());
    if (b <= a) {
        statusBar()->showMessage(tr("Nothing to copy"), 3000);
        return -1;
    }
    SignalWriter writer;
    std::vector<cf> block(1 << 20);
    for (SamplePos p = a; p < b;) {
        const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(block.size(), b - p));
        const std::size_t got = d->source->read(p, block.data(), n);
        if (got == 0) break;
        writer.write(block.data(), got);
        p += got;
    }
    const QString when = d->live ? QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss")) : QString();
    const QString title = d->live ? tr("Snapshot %1").arg(when) : tr("Snapshot of %1").arg(d->title);
    const SignalInfo info = m->info();
    return addDerivedDocument(writer.finish(title.toStdString()), info, title,
                              tr("Samples %1 to %2 of %3").arg(a).arg(b).arg(d->title));
}

bool MainWindow::toggleRecording(const QString& requestedPath) {
    Document* d = current();
    if (!d || !d->live) return false;
    LiveCapture& cap = *d->live;
    if (cap.stats().recording) {
        const QString meta = qs(cap.stopRecording());
        statusBar()->showMessage(tr("Recorded %1").arg(QDir::toNativeSeparators(meta)), 5000);
        if (!meta.isEmpty() && m_livePanel->openRecordingWhenDone()) openFile(meta, false);
        return true;
    }
    QString path = requestedPath;
    if (path.isEmpty()) {
        const SignalInfo info = cap.info();
        const QString name = QStringLiteral("sigdigger-%1-%2.sigmf-meta")
                                 .arg(qs(formatFrequency(info.centerFrequency)).remove(QLatin1Char(' ')),
                                      QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")));
        const QString dir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
        path = QFileDialog::getSaveFileName(this, tr("Record to SigMF"), dir + QLatin1Char('/') + name,
                                            tr("SigMF recordings (*.sigmf-meta)"));
        if (path.isEmpty()) return false;
    }
    std::string err;
    if (!cap.startRecording(path.toStdString(), &err)) {
        statusBar()->showMessage(tr("Cannot record: %1").arg(qs(err)), 5000);
        return false;
    }
    m_livePanel->refresh();
    return true;
}

void MainWindow::stopLive() {
    Document* d = current();
    if (!d || !d->live) return;
    if (d->live->stats().recording) toggleRecording();
    d->live->stop(); // d stays valid: opening the recording adds a tab, it does not close this one
    m_livePanel->refresh();
}

} // namespace sd
