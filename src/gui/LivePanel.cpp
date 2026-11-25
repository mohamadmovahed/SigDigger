// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/LivePanel.h"

#include "core/Units.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QVBoxLayout>

namespace sd {

namespace {

QString qs(const std::string& s) {
    return QString::fromStdString(s);
}

bool parseField(const QLineEdit* e, double& out) {
    return parseSI(e->text().trimmed().toStdString(), out);
}

} // namespace

// ---- LiveDialog ----------------------------------------------------------------------------------------

LiveDialog::LiveDialog(const std::vector<SdrBackend*>& backends, QWidget* parent) : QDialog(parent), m_backends(backends) {
    setWindowTitle(tr("Open Live SDR"));
    QSettings st;
    st.beginGroup("live");

    m_backend = new QComboBox(this);
    for (SdrBackend* b : m_backends) m_backend->addItem(qs(b->name()));
    m_device = new QComboBox(this);
    m_device->setMinimumWidth(320);
    auto* refresh = new QPushButton(tr("Find"), this);
    refresh->setToolTip(tr("Look for devices again"));
    auto* deviceRow = new QHBoxLayout;
    deviceRow->addWidget(m_device, 1);
    deviceRow->addWidget(refresh);
    m_args = new QLineEdit(this);

    m_rate = new QLineEdit(st.value("rate", "2.4M").toString(), this);
    m_frequency = new QLineEdit(st.value("frequency", "100M").toString(), this);
    m_bandwidth = new QLineEdit(st.value("bandwidth", "0").toString(), this);
    m_bandwidth->setToolTip(tr("Analog filter bandwidth; 0 = the device's default for the sample rate"));
    m_gain = new QDoubleSpinBox(this);
    m_gain->setRange(-20, 100);
    m_gain->setSuffix(QStringLiteral(" dB"));
    m_gain->setValue(st.value("gain", 30.0).toDouble());
    m_agc = new QCheckBox(tr("Automatic gain"), this);
    m_agc->setChecked(st.value("agc", false).toBool());
    connect(m_agc, &QCheckBox::toggled, m_gain, &QWidget::setDisabled);
    m_gain->setDisabled(m_agc->isChecked());
    m_antenna = new QLineEdit(st.value("antenna").toString(), this);
    m_antenna->setPlaceholderText(tr("default"));
    m_history = new QLineEdit(st.value("history", "2 s").toString(), this);
    m_history->setToolTip(tr("Seconds of signal kept in memory for viewing, snapshots and tools (at most 1 GiB)"));
    m_error = new QLabel(this);
    m_error->setStyleSheet(QStringLiteral("color: #d04040"));
    m_error->setWordWrap(true);

    auto* form = new QFormLayout;
    form->addRow(tr("Backend:"), m_backend);
    form->addRow(tr("Device:"), deviceRow);
    form->addRow(tr("Device arguments:"), m_args);
    form->addRow(tr("Sample rate:"), m_rate);
    form->addRow(tr("Center frequency:"), m_frequency);
    form->addRow(tr("Bandwidth:"), m_bandwidth);
    auto* gainRow = new QHBoxLayout;
    gainRow->addWidget(m_gain);
    gainRow->addWidget(m_agc);
    form->addRow(tr("Gain:"), gainRow);
    form->addRow(tr("Antenna:"), m_antenna);
    form->addRow(tr("History:"), m_history);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Start"));
    connect(buttons, &QDialogButtonBox::accepted, this, &LiveDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto* layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(m_error);
    layout->addWidget(buttons);

    connect(m_backend, &QComboBox::currentIndexChanged, this, [this] {
        if (SdrBackend* b = backend()) m_args->setPlaceholderText(qs(b->argsHint()));
        refreshDevices();
    });
    connect(refresh, &QPushButton::clicked, this, &LiveDialog::refreshDevices);
    connect(m_device, &QComboBox::currentIndexChanged, this, [this](int i) {
        if (i >= 0) m_args->setText(m_device->itemData(i).toString());
    });
    const int remembered = m_backend->findText(st.value("backend").toString());
    if (remembered >= 0 && remembered != m_backend->currentIndex()) {
        m_backend->setCurrentIndex(remembered); // also finds its devices
    } else {
        if (SdrBackend* b = backend()) m_args->setPlaceholderText(qs(b->argsHint()));
        refreshDevices();
    }
    const QString args = st.value("args").toString();
    if (!args.isEmpty() && m_backend->currentText() == st.value("backend").toString()) m_args->setText(args);
}

SdrBackend* LiveDialog::backend() const {
    const int i = m_backend->currentIndex();
    return i >= 0 && i < static_cast<int>(m_backends.size()) ? m_backends[static_cast<std::size_t>(i)] : nullptr;
}

void LiveDialog::selectBackend(const QString& name) {
    m_backend->setCurrentIndex(m_backend->findText(name));
}

QString LiveDialog::deviceArgs() const {
    return m_args->text().trimmed();
}

QString LiveDialog::deviceLabel() const {
    const int i = m_device->currentIndex();
    if (i >= 0 && m_device->itemData(i).toString() == deviceArgs()) return m_device->itemText(i);
    return deviceArgs().isEmpty() ? m_backend->currentText() : deviceArgs();
}

void LiveDialog::refreshDevices() {
    SdrBackend* b = backend();
    m_device->clear();
    if (!b) return;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const auto devices = b->enumerate();
    QApplication::restoreOverrideCursor();
    for (const SdrDeviceInfo& d : devices) m_device->addItem(qs(d.label), qs(d.args));
    m_error->setText(devices.empty() ? tr("No %1 device found. Connect one and press Find, or type its arguments.")
                                           .arg(m_backend->currentText())
                                     : QString());
}

bool LiveDialog::parse(SdrSettings& s, double& history, QString* error) const {
    if (!parseField(m_rate, s.sampleRate) || s.sampleRate <= 0) {
        *error = tr("Sample rate: enter a number such as 2.4M");
        return false;
    }
    if (!parseField(m_frequency, s.centerFrequency)) {
        *error = tr("Center frequency: enter a number such as 433.92M");
        return false;
    }
    if (!parseField(m_bandwidth, s.bandwidth) || s.bandwidth < 0) {
        *error = tr("Bandwidth: enter a number (0 = automatic)");
        return false;
    }
    if (!parseField(m_history, history) || history <= 0) {
        *error = tr("History: enter a duration such as 2 s");
        return false;
    }
    s.gain = m_gain->value();
    s.agc = m_agc->isChecked();
    s.antenna = m_antenna->text().trimmed().toStdString();
    return true;
}

SdrSettings LiveDialog::settings() const {
    SdrSettings s;
    double h = 0;
    QString e;
    parse(s, h, &e);
    return s;
}

double LiveDialog::historySeconds() const {
    SdrSettings s;
    double h = 2.0;
    QString e;
    parse(s, h, &e);
    return h;
}

void LiveDialog::accept() {
    SdrSettings s;
    double h = 0;
    QString e;
    if (!parse(s, h, &e)) {
        m_error->setText(e);
        return;
    }
    saveSettings();
    QDialog::accept();
}

void LiveDialog::saveSettings() const {
    QSettings st;
    st.beginGroup("live");
    st.setValue("backend", m_backend->currentText());
    st.setValue("args", m_args->text());
    st.setValue("rate", m_rate->text());
    st.setValue("frequency", m_frequency->text());
    st.setValue("bandwidth", m_bandwidth->text());
    st.setValue("gain", m_gain->value());
    st.setValue("agc", m_agc->isChecked());
    st.setValue("antenna", m_antenna->text());
    st.setValue("history", m_history->text());
}

// ---- LivePanel -----------------------------------------------------------------------------------------

LivePanel::LivePanel(QWidget* parent) : QWidget(parent) {
    m_device = new QLabel(this);
    m_device->setWordWrap(true);
    m_frequency = new QLineEdit(this);
    m_frequency->setToolTip(tr("Center frequency; press Enter to tune"));
    m_gain = new QDoubleSpinBox(this);
    m_gain->setRange(-20, 100);
    m_gain->setSuffix(QStringLiteral(" dB"));
    m_gain->setKeyboardTracking(false);
    m_agc = new QCheckBox(tr("AGC"), this);
    m_follow = new QCheckBox(tr("Follow the newest samples"), this);
    m_follow->setChecked(true);
    m_follow->setToolTip(tr("Keep showing the end of the capture (off: the view stays where it is, to look at the "
                            "history)"));
    m_record = new QPushButton(tr("Record"), this);
    m_record->setToolTip(tr("Record everything received from now on to a SigMF file"));
    m_openRecording = new QCheckBox(tr("Open the recording when it stops"), this);
    m_openRecording->setChecked(true);
    m_snapshot = new QPushButton(tr("Snapshot"), this);
    m_snapshot->setToolTip(tr("Copy the selection (or the visible part) to a new tab, for tools and recipes"));
    m_stop = new QPushButton(tr("Stop"), this);
    m_stop->setToolTip(tr("Stop receiving (the tab keeps the history)"));
    m_stats = new QLabel(this);
    m_stats->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_error = new QLabel(this);
    m_error->setStyleSheet(QStringLiteral("color: #d04040"));
    m_error->setWordWrap(true);

    auto* form = new QFormLayout;
    form->addRow(tr("Frequency:"), m_frequency);
    auto* gainRow = new QHBoxLayout;
    gainRow->addWidget(m_gain, 1);
    gainRow->addWidget(m_agc);
    form->addRow(tr("Gain:"), gainRow);
    auto* buttons = new QHBoxLayout;
    buttons->addWidget(m_record);
    buttons->addWidget(m_snapshot);
    buttons->addWidget(m_stop);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(m_device);
    layout->addLayout(form);
    layout->addWidget(m_follow);
    layout->addLayout(buttons);
    layout->addWidget(m_openRecording);
    layout->addWidget(m_stats);
    layout->addWidget(m_error);
    layout->addStretch(1);

    connect(m_frequency, &QLineEdit::returnPressed, this, &LivePanel::tune);
    connect(m_gain, &QDoubleSpinBox::valueChanged, this, &LivePanel::applyGain);
    connect(m_agc, &QCheckBox::toggled, this, &LivePanel::applyGain);
    connect(m_follow, &QCheckBox::toggled, this, &LivePanel::followChanged);
    connect(m_record, &QPushButton::clicked, this, &LivePanel::recordRequested);
    connect(m_snapshot, &QPushButton::clicked, this, &LivePanel::snapshotRequested);
    connect(m_stop, &QPushButton::clicked, this, &LivePanel::stopRequested);
    setCapture(nullptr, true);
}

void LivePanel::setCapture(LiveCapture* capture, bool follow) {
    m_capture = capture;
    m_error->clear();
    for (QWidget* w : std::initializer_list<QWidget*>{m_frequency, m_gain, m_agc, m_follow, m_record, m_snapshot, m_stop}) {
        w->setEnabled(capture != nullptr);
    }
    {
        const QSignalBlocker b(m_follow);
        m_follow->setChecked(follow);
    }
    if (!capture) {
        m_device->setText(tr("No live tab. File > Open Live SDR... starts one."));
        m_stats->clear();
        return;
    }
    const SdrSettings s = capture->device().settings();
    m_device->setText(QStringLiteral("<b>%1</b>").arg(qs(capture->device().description()).toHtmlEscaped()));
    m_frequency->setText(qs(formatFrequency(s.centerFrequency, 6)));
    {
        const QSignalBlocker b1(m_gain), b2(m_agc);
        const SdrCapabilities caps = capture->device().capabilities();
        if (caps.gain.max > caps.gain.min) m_gain->setRange(caps.gain.min, caps.gain.max);
        m_gain->setValue(s.gain);
        m_agc->setChecked(s.agc);
        m_agc->setVisible(caps.hasAgc);
        m_gain->setDisabled(s.agc);
    }
    refresh();
}

bool LivePanel::follow() const {
    return m_follow->isChecked();
}

void LivePanel::setFollow(bool on) {
    m_follow->setChecked(on);
}

bool LivePanel::openRecordingWhenDone() const {
    return m_openRecording->isChecked();
}

void LivePanel::refresh() {
    if (!m_capture) return;
    const CaptureStats s = m_capture->stats();
    const double rate = m_capture->info().sampleRate;
    QString text = tr("%1 at %2\nReceived %3 (%4)")
                       .arg(s.running ? tr("Receiving") : tr("Stopped"), qs(formatRate(rate)),
                            qs(formatSI(static_cast<double>(s.samples))) + tr(" samples"),
                            qs(formatTime(rate > 0 ? static_cast<double>(s.samples) / rate : 0.0)));
    if (s.overflows > 0) text += tr("\nOverflows: %1 (the computer did not keep up)").arg(s.overflows);
    if (s.recording || s.recorded > 0) {
        text += tr("\n%1 %2 MB").arg(s.recording ? tr("Recording:") : tr("Recorded:"))
                    .arg(static_cast<double>(s.recorded) * 8.0 / 1e6, 0, 'f', 1);
        if (s.recordLost > 0) text += tr(", %1 samples lost (disk too slow)").arg(s.recordLost);
    }
    m_stats->setText(text);
    m_record->setText(s.recording ? tr("Stop Recording") : tr("Record"));
    m_record->setEnabled(s.running || s.recording);
    for (QWidget* w : std::initializer_list<QWidget*>{m_frequency, m_gain, m_agc, m_stop}) w->setEnabled(s.running);
    m_error->setText(qs(s.error));
}

void LivePanel::tune() {
    if (!m_capture) return;
    double f = 0;
    if (!parseField(m_frequency, f)) {
        m_error->setText(tr("Enter a frequency such as 433.92M"));
        return;
    }
    std::string error;
    if (!m_capture->tune(f, &error)) {
        m_error->setText(qs(error));
        return;
    }
    m_error->clear();
    const double actual = m_capture->info().centerFrequency;
    m_frequency->setText(qs(formatFrequency(actual, 6)));
    emit retuned(actual);
}

void LivePanel::applyGain() {
    if (!m_capture) return;
    m_gain->setDisabled(m_agc->isChecked());
    std::string error;
    if (!m_capture->setGain(m_gain->value(), m_agc->isChecked(), &error)) m_error->setText(qs(error));
}

} // namespace sd
