// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/Dvbs2Panel.h"

#include "core/Units.h"
#include "gui/PlotUtil.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace sd {

namespace {

QString siText(double v) {
    return QString::fromStdString(formatSI(v, 9)).remove(QLatin1Char(' '));
}

/// Scatter plot of the monitor's constellation.
class ScatterPlot : public QWidget {
public:
    explicit ScatterPlot(Dvbs2Monitor* monitor, QWidget* parent) : QWidget(parent), m_monitor(monitor) {
        setMinimumSize(160, 160);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        const PlotColors c = plotColors();
        const int side = std::max(10, std::min(width(), height()) - 4);
        const QRectF r((width() - side) / 2.0, (height() - side) / 2.0, side, side);
        p.fillRect(r, c.background);
        p.setPen(c.grid);
        p.drawRect(r);
        p.drawLine(QPointF(r.center().x(), r.top()), QPointF(r.center().x(), r.bottom()));
        p.drawLine(QPointF(r.left(), r.center().y()), QPointF(r.right(), r.center().y()));
        const std::vector<cf> pts = m_monitor->isEnabled() ? m_monitor->constellation() : std::vector<cf>{};
        if (pts.empty()) {
            p.setPen(c.axisText);
            p.drawText(r, Qt::AlignCenter, tr("no frame yet"));
            return;
        }
        float scale = 1e-12f;
        for (cf v : pts) scale = std::max(scale, std::abs(v));
        scale *= 1.1f;
        QColor dot = c.trace;
        dot.setAlpha(150);
        p.setPen(Qt::NoPen);
        p.setBrush(dot);
        p.setRenderHint(QPainter::Antialiasing, true);
        for (cf v : pts) {
            p.drawEllipse(QPointF(r.center().x() + v.real() / scale * side / 2, r.center().y() - v.imag() / scale * side / 2), 1.6, 1.6);
        }
    }

private:
    Dvbs2Monitor* m_monitor;
};

} // namespace

Dvbs2Panel::Dvbs2Panel(Dvbs2Monitor* monitor, QWidget* parent) : QWidget(parent), m_monitor(monitor) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 6, 8, 6);
    m_enable = new QCheckBox(tr("Decode what is shown (follows playback)"), this);
    m_enable->setToolTip(tr("Runs the DVB-S2 / S2X receiver on the visible window and keeps it running while the "
                            "window moves (playback, scrolling). A jump restarts it."));
    layout->addWidget(m_enable);
    auto* form = new QFormLayout;
    m_rate = new QLineEdit(this);
    m_rate->setToolTip(tr("Symbol rate, SI suffixes allowed (27.5M, 5M). Press Enter to apply."));
    m_carrier = new QLineEdit(this);
    m_carrier->setToolTip(tr("Carrier offset from 0 Hz in the signal; the receiver finds up to about 15 % of the "
                             "symbol rate by itself. Press Enter to apply."));
    m_rolloff = new QComboBox(this);
    for (double r : dvbs2Rolloffs()) m_rolloff->addItem(QString::number(r, 'f', 2), r);
    m_gold = new QSpinBox(this);
    m_gold->setRange(0, 262141);
    m_gold->setToolTip(tr("PL scrambling code (Gold n); 0 for almost all broadcasts"));
    form->addRow(tr("Symbol rate:"), m_rate);
    form->addRow(tr("Carrier offset:"), m_carrier);
    form->addRow(tr("Roll-off:"), m_rolloff);
    form->addRow(tr("Gold code:"), m_gold);
    layout->addLayout(form);
    auto* row = new QHBoxLayout;
    auto* applyButton = new QPushButton(tr("Apply"), this);
    auto* fill = new QPushButton(tr("From Measurements"), this);
    fill->setToolTip(tr("Use the symbol rate and carrier measured on this signal (Estimate Symbol Rate, Carrier Analysis)"));
    row->addWidget(applyButton);
    row->addWidget(fill);
    row->addStretch();
    layout->addLayout(row);
    m_wait = new QCheckBox(tr("Playback waits for the decoder"), this);
    m_wait->setToolTip(tr("On: playback runs no faster than the decoder, so every frame is decoded. Off: playback "
                          "keeps its speed and the decoder skips ahead when it falls behind."));
    layout->addWidget(m_wait);
    m_lock = new QLabel(this);
    m_lock->setAlignment(Qt::AlignCenter);
    m_lock->setMinimumHeight(26);
    layout->addWidget(m_lock);
    m_status = new QLabel(this);
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_status->setWordWrap(true);
    m_status->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    layout->addWidget(m_status);
    m_plot = new ScatterPlot(monitor, this);
    layout->addWidget(m_plot, 1);

    // Settings from the last run.
    QSettings s;
    m_rate->setText(s.value("dvbs2/rate", QStringLiteral("5M")).toString());
    m_carrier->setText(s.value("dvbs2/carrier", QStringLiteral("0")).toString());
    m_rolloff->setCurrentIndex(std::clamp(s.value("dvbs2/rolloff", 2).toInt(), 0, m_rolloff->count() - 1));
    m_gold->setValue(s.value("dvbs2/gold", 0).toInt());
    m_wait->setChecked(s.value("dvbs2/wait", true).toBool());
    monitor->setWaitForDecoder(m_wait->isChecked());
    apply();

    connect(m_enable, &QCheckBox::toggled, this, [this](bool on) {
        if (m_showing) return;
        apply();
        m_monitor->setEnabled(on);
    });
    connect(m_wait, &QCheckBox::toggled, this, [this](bool on) {
        if (m_showing) return;
        m_monitor->setWaitForDecoder(on);
        QSettings().setValue("dvbs2/wait", on);
    });
    connect(monitor, &Dvbs2Monitor::settingsChanged, this, [this] {
        showSettings();
        refresh();
    });
    connect(applyButton, &QPushButton::clicked, this, &Dvbs2Panel::apply);
    connect(m_rate, &QLineEdit::returnPressed, this, &Dvbs2Panel::apply);
    connect(m_carrier, &QLineEdit::returnPressed, this, &Dvbs2Panel::apply);
    connect(m_rolloff, &QComboBox::currentIndexChanged, this, &Dvbs2Panel::apply);
    connect(m_gold, &QSpinBox::editingFinished, this, &Dvbs2Panel::apply);
    connect(fill, &QPushButton::clicked, this, &Dvbs2Panel::fillFromMeasurements);
    connect(monitor, &Dvbs2Monitor::updated, this, &Dvbs2Panel::refresh);
    refresh();
}

void Dvbs2Panel::showSettings() {
    m_showing = true;
    const Dvbs2Settings s = m_monitor->settings();
    double typed = 0;
    if (!parseSI(m_rate->text().toStdString(), typed) || typed != s.symbolRate) m_rate->setText(siText(s.symbolRate));
    if (!parseSI(m_carrier->text().toStdString(), typed) || typed != s.carrierOffset) m_carrier->setText(siText(s.carrierOffset));
    const auto rolloffs = dvbs2Rolloffs();
    for (std::size_t i = 0; i < rolloffs.size(); ++i) {
        if (std::abs(rolloffs[i] - s.rolloff) < 1e-9) m_rolloff->setCurrentIndex(static_cast<int>(i));
    }
    m_gold->setValue(s.gold);
    m_enable->setChecked(m_monitor->isEnabled());
    m_wait->setChecked(m_monitor->waitForDecoder());
    m_showing = false;
}

void Dvbs2Panel::apply() {
    if (m_showing) return;
    Dvbs2Settings s = m_monitor->settings();
    double rate = 0, carrier = 0;
    if (parseSI(m_rate->text().toStdString(), rate) && rate > 0) s.symbolRate = rate;
    if (parseSI(m_carrier->text().toStdString(), carrier)) s.carrierOffset = carrier;
    s.rolloff = m_rolloff->currentData().toDouble();
    s.gold = m_gold->value();
    QSettings st;
    st.setValue("dvbs2/rate", m_rate->text());
    st.setValue("dvbs2/carrier", m_carrier->text());
    st.setValue("dvbs2/rolloff", m_rolloff->currentIndex());
    st.setValue("dvbs2/gold", m_gold->value());
    if (!(s == m_monitor->settings())) m_monitor->setSettings(s);
    refresh();
}

void Dvbs2Panel::fillFromMeasurements() {
    if (!m_measurements) return;
    const auto m = m_measurements();
    if (const auto it = m.find("symbol_rate"); it != m.end()) m_rate->setText(siText(it->second));
    if (const auto it = m.find("carrier"); it != m.end()) m_carrier->setText(siText(it->second));
    apply();
}

QString Dvbs2Panel::statusText() const {
    return m_status->text();
}

void Dvbs2Panel::refresh() {
    const PlotColors c = plotColors();
    if (!m_monitor->isEnabled() || !m_monitor->model()) {
        m_lock->setText(tr("Off"));
        m_lock->setStyleSheet(QStringLiteral("border-radius: 6px; color: %1; border: 1px solid %1;").arg(c.axisText.name()));
        m_status->setText(m_monitor->model() ? tr("Tick the box above to decode the signal shown.") : tr("No signal."));
        m_plot->update();
        return;
    }
    const Dvbs2Status st = m_monitor->status();
    const QString error = m_monitor->error();
    QString lockText;
    QColor color;
    if (!error.isEmpty()) {
        lockText = tr("Settings problem");
        color = QColor("#c0392b");
    } else if (st.locked) {
        const std::string name = !st.modcod.empty() ? st.modcod : st.headerModcod;
        lockText = tr("LOCKED  %1").arg(QString::fromStdString(name));
        color = QColor("#2f9e44");
    } else if (st.framesDetected > 0) {
        lockText = tr("Lock lost, searching");
        color = QColor("#e67700");
    } else {
        lockText = tr("Searching");
        color = QColor("#e67700");
    }
    m_lock->setText(lockText);
    m_lock->setStyleSheet(QStringLiteral("border-radius: 6px; font-weight: 600; color: white; background: %1;").arg(color.name()));
    const SignalModel* model = m_monitor->model();
    const double fs = model->sampleRate();
    QString t = QStringLiteral("<table cellspacing=2>");
    auto row = [&](const QString& k, const QString& v) { t += QStringLiteral("<tr><td><b>%1</b></td><td>%2</td></tr>").arg(k, v); };
    if (!error.isEmpty()) row(tr("Problem"), error.toHtmlEscaped());
    if (!st.modcod.empty()) {
        row(tr("MODCOD"), QString::fromStdString(st.modcod) + (st.pilots ? tr(", pilots") : QString()) +
                              (st.streamType.empty() ? QString() : QStringLiteral(", ") + QString::fromStdString(st.streamType)));
    }
    if (st.framesDetected > 0) {
        row(tr("Es/N0"), QStringLiteral("%1 dB").arg(static_cast<double>(st.esn0Db), 0, 'f', 1));
        row(tr("Carrier"), QString::fromStdString(formatFrequency(st.carrierHz + model->info().centerFrequency, 6)) +
                               (model->info().centerFrequency != 0 ? tr(" (offset %1)").arg(QString::fromStdString(formatFrequency(st.carrierHz, 6))) : QString()));
        row(tr("Symbol clock"), QStringLiteral("%1 ppm").arg(st.clockPpm, 0, 'f', 1));
        row(tr("LDPC"), tr("%1 iterations").arg(static_cast<double>(st.ldpcIterations), 0, 'f', 1));
    }
    const std::uint64_t waiting = st.framesDetected > st.framesOk + st.framesFailed + st.dummyFrames + st.unsupportedFrames
                                      ? st.framesDetected - st.framesOk - st.framesFailed - st.dummyFrames - st.unsupportedFrames
                                      : 0;
    if (st.modcod.empty() && !st.headerModcod.empty()) row(tr("MODCOD"), QString::fromStdString(st.headerModcod) + tr(" (from the frame headers)"));
    row(tr("Frames"), tr("%L1 found, %L2 at the decoder, %L3 decoded, %L4 FEC failures, %L5 dummy, %L6 unsupported")
                          .arg(st.framesDetected)
                          .arg(waiting)
                          .arg(st.framesOk)
                          .arg(st.framesFailed)
                          .arg(st.dummyFrames)
                          .arg(st.unsupportedFrames));
    if (st.tsPackets > 0 || st.tsCrcErrors > 0) row(tr("TS packets"), tr("%L1 (%L2 CRC errors)").arg(st.tsPackets).arg(st.tsCrcErrors));
    if (st.headerErrors > 0 || st.syncLosses > 0) row(tr("Errors"), tr("%L1 BBHEADER, %L2 sync losses").arg(st.headerErrors).arg(st.syncLosses));
    const double decoded = static_cast<double>(m_monitor->decodedTo()) / fs;
    const double behind = static_cast<double>(m_monitor->target() > m_monitor->decodedTo() ? m_monitor->target() - m_monitor->decodedTo() : 0) / fs;
    QString pos = tr("decoded up to %1").arg(QString::fromStdString(formatTime(decoded, 6)));
    if (behind > 0) pos += tr(", %1 behind the view").arg(QString::fromStdString(formatTime(behind, 3)));
    if (m_monitor->skips() > 0) pos += tr(", skipped ahead %1 times").arg(m_monitor->skips());
    row(tr("Position"), pos);
    t += QStringLiteral("</table>");
    m_status->setText(t);
    m_plot->update();
}

} // namespace sd
