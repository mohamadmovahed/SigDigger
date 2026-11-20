// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/OpenRawDialog.h"

#include "core/Units.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

namespace sd {

OpenRawDialog::OpenRawDialog(const SignalFile& file, std::uint64_t fileBytes, QWidget* parent)
    : QDialog(parent), m_file(file), m_bytes(fileBytes) {
    setWindowTitle(tr("Open Raw Samples"));
    QString text = tr("<b>%1</b> has no header that describes its samples. How are they stored?")
                       .arg(QFileInfo(QString::fromStdString(file.path)).fileName().toHtmlEscaped());
    if (file.remembered) text += tr("<br><span style='color:gray'>The settings last used for this file are filled in.</span>");
    auto* intro = new QLabel(text, this);
    intro->setWordWrap(true);
    auto* form = new QFormLayout;
    m_format = new QComboBox(this);
    int current = 0;
    const auto formats = standardFormats();
    for (std::size_t i = 0; i < formats.size(); ++i) {
        m_format->addItem(QString::fromStdString(formats[i].description()), static_cast<int>(i));
        if (formats[i].type == file.format.type && formats[i].complex == file.format.complex) current = static_cast<int>(i);
    }
    m_format->setCurrentIndex(current);
    form->addRow(tr("Sample format:"), m_format);
    m_bigEndian = new QCheckBox(tr("Big endian"), this);
    m_bigEndian->setChecked(file.format.bigEndian);
    m_swap = new QCheckBox(tr("Q before I"), this);
    m_swap->setChecked(file.format.swapIQ);
    auto* opts = new QHBoxLayout;
    opts->addWidget(m_bigEndian);
    opts->addWidget(m_swap);
    opts->addStretch();
    form->addRow(QString(), opts);
    m_rate = new QLineEdit(QString::fromStdString(formatSI(file.info.sampleRate, 9)).remove(QLatin1Char(' ')), this);
    m_rate->setToolTip(tr("Samples per second; SI suffixes allowed (2.4M, 250k)"));
    form->addRow(file.rateGuessed ? tr("Sample rate (from the name):") : tr("Sample rate:"), m_rate);
    m_center = new QLineEdit(QString::fromStdString(formatSI(file.info.centerFrequency, 9)).remove(QLatin1Char(' ')), this);
    m_center->setToolTip(tr("RF frequency of 0 Hz in the recording (0 = unknown); SI suffixes allowed (433.92M)"));
    form->addRow(file.frequencyGuessed ? tr("Center frequency (from the name):") : tr("Center frequency:"), m_center);
    m_header = new QSpinBox(this);
    m_header->setRange(0, 1 << 30);
    m_header->setValue(static_cast<int>(file.headerBytes));
    m_header->setSuffix(tr(" bytes"));
    form->addRow(tr("Skip header:"), m_header);
    m_info = new QLabel(this);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    m_ok = buttons->button(QDialogButtonBox::Ok);
    m_ok->setText(tr("Open"));
    auto* layout = new QVBoxLayout(this);
    layout->addWidget(intro);
    layout->addLayout(form);
    layout->addWidget(m_info);
    layout->addWidget(buttons);
    setMinimumWidth(460);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(m_format, &QComboBox::currentIndexChanged, this, &OpenRawDialog::updateInfo);
    connect(m_bigEndian, &QCheckBox::toggled, this, &OpenRawDialog::updateInfo);
    connect(m_rate, &QLineEdit::textChanged, this, &OpenRawDialog::updateInfo);
    connect(m_center, &QLineEdit::textChanged, this, &OpenRawDialog::updateInfo);
    connect(m_header, &QSpinBox::valueChanged, this, &OpenRawDialog::updateInfo);
    updateInfo();
}

bool OpenRawDialog::read(SignalFile& f) const {
    f = m_file;
    const auto formats = standardFormats();
    f.format = formats[static_cast<std::size_t>(m_format->currentData().toInt())];
    f.format.bigEndian = m_bigEndian->isChecked();
    f.format.swapIQ = m_swap->isChecked();
    f.info.complex = f.format.complex;
    f.headerBytes = static_cast<std::uint64_t>(m_header->value());
    double rate = 0, center = 0;
    if (!parseSI(m_rate->text().toStdString(), rate) || rate <= 0) return false;
    if (!parseSI(m_center->text().toStdString(), center)) return false;
    f.info.sampleRate = rate;
    f.info.centerFrequency = center;
    return true;
}

void OpenRawDialog::updateInfo() {
    SignalFile f;
    const bool ok = read(f);
    m_bigEndian->setEnabled(f.format.componentBytes() > 1);
    m_swap->setEnabled(f.format.complex);
    m_ok->setEnabled(ok);
    if (!ok) {
        m_info->setText(tr("<span style='color:#c0392b'>Enter a sample rate above 0 and a center frequency.</span>"));
        return;
    }
    const std::uint64_t data = m_bytes > f.headerBytes ? m_bytes - f.headerBytes : 0;
    const std::uint64_t samples = data / f.format.sampleBytes();
    m_info->setText(tr("%L1 samples, %2").arg(samples).arg(QString::fromStdString(formatTime(static_cast<double>(samples) / f.info.sampleRate))));
}

SignalFile OpenRawDialog::result() const {
    SignalFile f;
    read(f);
    return f;
}

} // namespace sd
