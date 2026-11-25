// SPDX-License-Identifier: GPL-3.0-or-later
// Main window: opening files, project files, export, bits and BitDigger, signal properties.
#include "gui/MainWindow.h"

#include "core/Paths.h"
#include "core/Units.h"
#include "gui/ConstellationView.h"
#include "gui/OpenRawDialog.h"
#include "gui/Playback.h"
#ifdef SIGDIGGER_HAVE_DVBS2
#include "gui/Dvbs2Monitor.h"
#include "gui/Dvbs2Panel.h"
#endif
#include "gui/Panels.h"
#include "gui/Recipe.h"
#include "gui/SpectrogramView.h"
#include "gui/SpectrumView.h"
#include "gui/Theme.h"
#include "gui/TimeView.h"
#include "gui/ToolDialog.h"
#include "gui/ToolRegistry.h"

#include <QAction>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QInputDialog>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QProcess>
#include <QRadioButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStatusBar>
#include <QUrl>
#include <QVBoxLayout>

#include <cmath>

#include "gui/MainWindowUtil.h"

namespace sd {

using namespace mainwindow;

void MainWindow::openDialog(bool forceRaw) {
    QSettings s;
    const QString dir = s.value("files/lastDir").toString();
    const QString path = QFileDialog::getOpenFileName(this, forceRaw ? tr("Open Raw Samples") : tr("Open Signal"), dir, fileFilter());
    if (path.isEmpty()) return;
    s.setValue("files/lastDir", QFileInfo(path).absolutePath());
    if (!forceRaw) {
        openFile(path);
        return;
    }
    SignalFile f;
    std::string err;
    if (!probeSignalFile(path.toStdString(), f, &err)) {
        // A WAV or SigMF file can still be read as raw samples.
        f = SignalFile{};
        f.path = f.dataPath = path.toStdString();
    }
    f.container = Container::Raw;
    f.dataBytes = ~std::uint64_t{0};
    OpenRawDialog dialog(f, static_cast<std::uint64_t>(QFileInfo(path).size()), this);
    if (dialog.exec() != QDialog::Accepted) return;
    if (openSignal(dialog.result())) {
        saveProject(*current());
        addRecentFile(path);
    }
}

void MainWindow::addRecentFile(const QString& path) {
    m_recentFiles.removeAll(path);
    m_recentFiles.prepend(path);
    while (m_recentFiles.size() > kMaxRecent) m_recentFiles.removeLast();
    updateRecentMenu();
}

void MainWindow::updateRecentMenu() {
    if (!m_recentMenu) return;
    m_recentMenu->clear();
    for (const QString& p : m_recentFiles) {
        QAction* a = m_recentMenu->addAction(QDir::toNativeSeparators(p));
        connect(a, &QAction::triggered, this, [this, p] { openFile(p); });
    }
    m_recentMenu->setEnabled(!m_recentFiles.isEmpty());
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event) {
    if (event->mimeData()->hasUrls()) event->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent* event) {
    for (const QUrl& url : event->mimeData()->urls()) {
        if (url.isLocalFile()) openFile(url.toLocalFile());
    }
}

bool MainWindow::loadProject(const QString& dataPath, SignalFile& file, std::vector<Annotation>& annotations, QJsonObject& view) {
    for (bool fallback : {false, true}) {
        QFile f(projectPathFor(dataPath, fallback));
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
        if (root["app"].toString() != QStringLiteral("SigDigger")) continue;
        const QJsonObject fmt = root["format"].toObject();
        if (file.container == Container::Raw && !fmt.isEmpty()) {
            file.remembered = true;
            file.rateGuessed = false;
            file.frequencyGuessed = false;
            SampleFormat sf;
            if (SampleFormat::parse(fmt["name"].toString().toStdString(), sf)) {
                sf.swapIQ = fmt["swapIQ"].toBool();
                file.format = sf;
                file.info.complex = sf.complex;
            }
            file.info.sampleRate = fmt["sampleRate"].toDouble(file.info.sampleRate);
            file.info.centerFrequency = fmt["centerFrequency"].toDouble(file.info.centerFrequency);
            file.headerBytes = fmt["headerBytes"].toString().toULongLong();
        }
        const QJsonObject info = root["info"].toObject();
        if (file.container != Container::Raw && !info.isEmpty()) {
            file.info.sampleRate = info["sampleRate"].toDouble(file.info.sampleRate);
            file.info.centerFrequency = info["centerFrequency"].toDouble(file.info.centerFrequency);
            file.remembered = true;
        }
        annotations = annotationsFromJson(root["annotations"].toArray());
        view = root["view"].toObject();
        return true;
    }
    return false;
}

void MainWindow::saveProject(Document& doc) {
    if (doc.filePath.isEmpty()) return;
    const bool raw = doc.file.container == Container::Raw;
    if (!raw && doc.model->annotations().empty() && !doc.infoEdited) return; // nothing to remember
    QJsonObject root{{"app", "SigDigger"}, {"version", 1}};
    if (!raw && doc.infoEdited) {
        // SigMF / WAV: the header's rate and frequency, overridden by hand.
        root["info"] = QJsonObject{{"sampleRate", doc.model->info().sampleRate},
                                   {"centerFrequency", doc.model->info().centerFrequency}};
    }
    if (raw) {
        root["format"] = QJsonObject{{"name", qs(doc.file.format.name())},
                                     {"swapIQ", doc.file.format.swapIQ},
                                     {"sampleRate", doc.model->info().sampleRate},
                                     {"centerFrequency", doc.model->info().centerFrequency},
                                     {"headerBytes", QString::number(doc.file.headerBytes)}};
    }
    root["annotations"] = annotationsToJson(doc.model->annotations());
    const QByteArray bytes = QJsonDocument(root).toJson();
    for (bool fallback : {false, true}) {
        const QString path = projectPathFor(doc.filePath, fallback);
        QDir().mkpath(QFileInfo(path).absolutePath());
        QSaveFile f(path);
        if (f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size() && f.commit()) return;
    }
}

void MainWindow::exportSignal() {
    Document* d = current();
    if (!d) return;
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Save Signal As"));
    auto* form = new QFormLayout;
    auto* container = new QComboBox(&dialog);
    container->addItems({tr("SigMF (.sigmf-data + .sigmf-meta)"), tr("WAV (I/Q as stereo)"), tr("Raw samples")});
    auto* format = new QComboBox(&dialog);
    const auto formats = standardFormats();
    for (std::size_t i = 0; i < formats.size(); ++i) {
        if (formats[i].complex != d->model->info().complex) continue;
        format->addItem(qs(formats[i].description()), static_cast<int>(i));
    }
    auto* whole = new QRadioButton(tr("Whole signal"), &dialog);
    auto* sel = new QRadioButton(tr("Selection"), &dialog);
    sel->setEnabled(d->model->hasSelection());
    (d->model->hasSelection() ? sel : whole)->setChecked(true);
    auto* range = new QHBoxLayout;
    range->addWidget(whole);
    range->addWidget(sel);
    form->addRow(tr("Container:"), container);
    form->addRow(tr("Sample format:"), format);
    form->addRow(tr("Range:"), range);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    auto* layout = new QVBoxLayout(&dialog);
    layout->addLayout(form);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return;
    const int c = container->currentIndex();
    const ExportContainer ec = c == 0 ? ExportContainer::SigMF : c == 1 ? ExportContainer::Wav : ExportContainer::Raw;
    const SampleFormat sf = formats[static_cast<std::size_t>(format->currentData().toInt())];
    const QString ext = c == 0 ? QStringLiteral(".sigmf-meta") : c == 1 ? QStringLiteral(".wav") : QLatin1Char('.') + qs(sf.name());
    QSettings s;
    QString suggested = s.value("files/lastDir").toString() + QLatin1Char('/') + QFileInfo(d->title).completeBaseName() + ext;
    const QString path = QFileDialog::getSaveFileName(this, tr("Save Signal As"), suggested);
    if (path.isEmpty()) return;
    const SamplePos a = sel->isChecked() ? d->model->selectionStart() : 0;
    const SamplePos b = sel->isChecked() ? d->model->selectionEnd() : d->model->sampleCount();
    auto task = std::make_shared<Task>();
    task->label = tr("Saving %1").arg(QFileInfo(path).fileName());
    auto src = d->source;
    const SignalInfo info = d->model->info();
    const auto anns = d->model->annotations();
    auto err = std::make_shared<std::string>();
    auto ok = std::make_shared<bool>(false);
    Task* t = task.get();
    task->work = [=] { *ok = sd::exportSignal(*src, a, b, info, anns, path.toStdString(), ec, sf, t->control.get(), err.get()); };
    task->done = [this, ok, err, path] {
        if (!*ok) QMessageBox::warning(this, tr("Save"), qs(*err));
        else statusBar()->showMessage(tr("Saved %1").arg(QDir::toNativeSeparators(path)), 5000);
    };
    startTask(task);
}

bool MainWindow::writeBits(const QString& path, int rowBits, QString* error) {
    const Document* d = current();
    if (!d || !d->bits || d->bits->empty()) {
        if (error) *error = tr("This tab has no demodulated bits.");
        return false;
    }
    std::string err;
    if (!sd::exportBits(*d->bits, path.toStdString(), &err)) {
        if (error) *error = qs(err);
        return false;
    }
    // A BitDigger view file, so the bits open with a useful row width.
    if (rowBits > 0) {
        const QJsonObject root{{"app", "BitDigger"}, {"version", 1}, {"bookmarks", QJsonArray{}}, {"fields", QJsonArray{}},
                               {"view", QJsonObject{{"rowBits", rowBits}}}};
        QSaveFile f(path + QStringLiteral(".bitdigger"));
        if (f.open(QIODevice::WriteOnly)) {
            f.write(QJsonDocument(root).toJson());
            f.commit();
        }
    }
    return true;
}

void MainWindow::exportBits() {
    Document* d = current();
    if (!d || !d->bits) return;
    QSettings s;
    const QString suggested = s.value("files/lastDir").toString() + QLatin1Char('/') + QFileInfo(d->title).completeBaseName() + QStringLiteral(".bits");
    const QString path = QFileDialog::getSaveFileName(this, tr("Save Bits As"), suggested, tr("Bit files (*.bits *.bin);;All files (*)"));
    if (path.isEmpty()) return;
    QString err;
    if (!writeBits(path, s.value("bitdigger/rowBits", 128).toInt(), &err)) QMessageBox::warning(this, tr("Save Bits"), err);
    else statusBar()->showMessage(tr("Saved %L1 bits to %2").arg(d->bits->size()).arg(QDir::toNativeSeparators(path)), 5000);
}

QString MainWindow::findBitDigger(bool ask) {
    QSettings s;
    const QString saved = s.value("bitdigger/path").toString();
    if (!saved.isEmpty() && QFileInfo(saved).isExecutable()) return saved;
    const QString appDir = QCoreApplication::applicationDirPath();
#ifdef Q_OS_WIN
    const QString exe = QStringLiteral("BitDigger.exe");
    const QStringList candidates{appDir + "/" + exe, appDir + "/../../BitDigger/bin/" + exe,
                                 qEnvironmentVariable("ProgramFiles") + "/BitDigger/bin/" + exe,
                                 qEnvironmentVariable("LOCALAPPDATA") + "/Programs/BitDigger/bin/" + exe};
#else
    const QString exe = QStringLiteral("BitDigger");
    const QStringList candidates{appDir + "/" + exe, appDir + "/../../../BitDigger/build/release/src/app/" + exe,
                                 "/usr/local/bin/" + exe, "/opt/BitDigger/bin/" + exe, QDir::homePath() + "/.local/bin/" + exe};
#endif
    for (const QString& c : candidates) {
        if (QFileInfo(c).isExecutable()) return QFileInfo(c).absoluteFilePath();
    }
    const QString onPath = QStandardPaths::findExecutable(QStringLiteral("BitDigger"));
    if (!onPath.isEmpty()) return onPath;
    if (!ask) return {};
    if (QMessageBox::question(this, tr("BitDigger"),
                              tr("BitDigger was not found. Locate its executable?\n\nBitDigger is the bit-level analyzer "
                                 "that pairs with SigDigger (github.com/mohamadmovahed/BitDigger).")) != QMessageBox::Yes) {
        return {};
    }
    const QString path = QFileDialog::getOpenFileName(this, tr("Locate BitDigger"), QString(), tr("BitDigger (%1)").arg(exe));
    if (!path.isEmpty()) s.setValue("bitdigger/path", path);
    return path;
}

void MainWindow::openBitsInBitDigger() {
    Document* d = current();
    if (!d || !d->bits || d->bits->empty()) return;
    QSettings s;
    bool ok = false;
    const int rowBits = QInputDialog::getInt(this, tr("Open Bits in BitDigger"),
                                             tr("%L1 demodulated bits. Row width in BitDigger (bits):").arg(d->bits->size()),
                                             s.value("bitdigger/rowBits", 128).toInt(), 1, 1 << 20, 1, &ok);
    if (!ok) return;
    s.setValue("bitdigger/rowBits", rowBits);
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::TempLocation) + QStringLiteral("/SigDigger");
    QDir().mkpath(dir);
    QString base = QFileInfo(d->title).completeBaseName();
    base.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_.-]+")), QStringLiteral("_"));
    const QString path = dir + QLatin1Char('/') + base + QStringLiteral("-") +
                         QString::number(QDateTime::currentMSecsSinceEpoch()) + QStringLiteral(".bits");
    QString err;
    if (!writeBits(path, rowBits, &err)) {
        QMessageBox::warning(this, tr("BitDigger"), err);
        return;
    }
    const QString exe = findBitDigger(true);
    if (exe.isEmpty() || !QProcess::startDetached(exe, {path})) {
        QMessageBox::information(this, tr("BitDigger"),
                                 tr("The bits were saved to\n%1\nOpen that file in BitDigger.").arg(QDir::toNativeSeparators(path)));
        return;
    }
    statusBar()->showMessage(tr("Opened %L1 bits in BitDigger").arg(d->bits->size()), 5000);
}

void MainWindow::signalProperties() {
    Document* d = current();
    if (!d) return;
    if (!d->filePath.isEmpty() && d->file.container == Container::Raw) {
        SignalFile f = d->file;
        f.info = d->model->info();
        OpenRawDialog dialog(f, static_cast<std::uint64_t>(QFileInfo(d->filePath).size()), this);
        dialog.setWindowTitle(tr("Signal Properties"));
        if (dialog.exec() != QDialog::Accepted) return;
        const SignalFile nf = dialog.result();
        if (nf.format == d->file.format && nf.headerBytes == d->file.headerBytes) {
            const SignalInfo info = nf.info;
            d->file = nf;
            d->file.info = d->model->info();
            setSignalInfo(*d, info);
            return;
        } else {
            // The samples are read differently: reopen in place.
            std::string err;
            auto src = openSignalFile(nf, &err);
            if (!src) {
                QMessageBox::warning(this, tr("Signal Properties"), qs(err));
                return;
            }
            const auto anns = d->model->annotations();
            const int index = m_current;
            m_playback->setModel(nullptr);
#ifdef SIGDIGGER_HAVE_DVBS2
            m_dvbs2->setModel(nullptr);
#endif
            m_stack->removeWidget(d->view);
            m_constellation->setModel(nullptr);
            m_measurements->setModel(nullptr);
            m_annotations->setModel(nullptr);
            delete d->view;
            delete d->model;
            d->source = src;
            d->file = nf;
            d->model = new SignalModel(src, nf.info);
            d->model->setAnnotations(anns);
            applyDisplaySettings(d->model);
            d->view = new SignalView(d->model, m_stack);
            d->view->setLayoutMode(m_layout);
            d->view->setSpectrumVisible(m_showSpectrum);
            d->view->setTimeVisible(m_showTime);
            connect(d->view, &SignalView::contextMenuRequested, this, &MainWindow::showContextMenu);
            connect(d->view, &SignalView::hoverText, m_statusHover, &QLabel::setText);
            m_stack->addWidget(d->view);
            onTabChanged(index);
        }
        saveProject(*d);
        updateStatus();
        return;
    }
    // Derived signal or self-describing file: sample rate and center frequency only.
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Signal Properties"));
    auto* form = new QFormLayout;
    auto* rate = new QLineEdit(QString::fromStdString(formatSI(d->model->info().sampleRate, 9)).remove(QLatin1Char(' ')), &dialog);
    auto* center = new QLineEdit(QString::fromStdString(formatSI(d->model->info().centerFrequency, 9)).remove(QLatin1Char(' ')), &dialog);
    form->addRow(tr("Sample rate:"), rate);
    form->addRow(tr("Center frequency:"), center);
    form->addRow(tr("Origin:"), new QLabel(d->origin, &dialog));
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    auto* layout = new QVBoxLayout(&dialog);
    layout->addLayout(form);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return;
    SignalInfo info = d->model->info();
    double r = 0, c = 0;
    if (parseSI(rate->text().toStdString(), r) && r > 0) info.sampleRate = r;
    if (parseSI(center->text().toStdString(), c)) info.centerFrequency = c;
    setSignalInfo(*d, info);
}

void MainWindow::setCurrentSignalInfo(const SignalInfo& info) {
    if (Document* d = current()) setSignalInfo(*d, info);
}

void MainWindow::setSignalInfo(Document& d, const SignalInfo& info) {
    const SignalInfo old = d.model->info();
    if (info.sampleRate <= 0) return;
    const double ratio = info.sampleRate / old.sampleRate;
    if (ratio != 1.0) {
        // Everything measured in Hz on this signal scales with the sample rate (the samples stay the same).
        std::vector<Annotation> anns = d.model->annotations();
        for (Annotation& a : anns) {
            a.freqLow *= ratio;
            a.freqHigh *= ratio;
        }
        d.model->setAnnotations(anns);
        for (auto& [key, value] : d.measurements) {
            if (key == "symbol_rate" || key == "carrier" || key == "bandwidth" || key == "cursor_rate") value *= ratio;
        }
    }
    d.model->setInfo(info);
    d.file.info = info;
    if (!d.filePath.isEmpty()) {
        d.infoEdited = true;
        saveProject(d);
    }
    if (&d == current()) {
        m_measurements->setMeasurements(d.measurements);
        updateSignalPanel();
        syncPlaybackBar();
    }
    updateStatus();
    statusBar()->showMessage(tr("Sample rate %1, center frequency %2")
                                 .arg(qs(formatRate(info.sampleRate)), qs(formatFrequency(info.centerFrequency, 6))),
                             4000);
}

void MainWindow::updateSignalPanel() {
    const Document* d = current();
    if (!d) {
        m_signalPanel->clear();
        return;
    }
    QString kind;
    if (d->filePath.isEmpty()) {
        kind = tr("Tool output: %1").arg(d->origin.toHtmlEscaped());
    } else {
        switch (d->file.container) {
        case Container::SigMF: kind = tr("SigMF recording"); break;
        case Container::Wav: kind = tr("WAV file"); break;
        case Container::Raw: kind = tr("Raw samples"); break;
        }
        kind += QStringLiteral(", ") + qs(d->file.format.description()).toHtmlEscaped();
        if (d->infoEdited) kind += tr("<br><span style='color:gray'>Rate / frequency set by hand (remembered)</span>");
    }
    const SignalInfo& i = d->model->info();
    const QString details = tr("%1<br>%L2 samples, %3%4")
                                .arg(kind)
                                .arg(d->model->sampleCount())
                                .arg(qs(formatTime(static_cast<double>(d->model->sampleCount()) / i.sampleRate)))
                                .arg(i.complex ? QString() : tr(", real-valued"));
    m_signalPanel->setSignal(d->title, details, i, !d->filePath.isEmpty() && d->file.container == Container::Raw);
}

} // namespace sd
