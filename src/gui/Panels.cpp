// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/Panels.h"

#include "core/Units.h"

#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QFormLayout>
#include <QInputDialog>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>

namespace sd {

namespace {
QString freq(double hz) {
    return QString::fromStdString(formatFrequency(hz, 6));
}
QString secs(double s) {
    return QString::fromStdString(formatTime(s, 6));
}
} // namespace

// ---- SignalPanel ---------------------------------------------------------------------------------------

namespace {
QString editText(double v) {
    return QString::fromStdString(formatSI(v, 9)).remove(QLatin1Char(' '));
}
} // namespace

SignalPanel::SignalPanel(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 6, 8, 6);
    m_name = new QLabel(this);
    m_name->setWordWrap(true);
    m_name->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_details = new QLabel(this);
    m_details->setWordWrap(true);
    m_details->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(m_name);
    layout->addWidget(m_details);
    auto* form = new QFormLayout;
    m_rate = new QLineEdit(this);
    m_rate->setToolTip(tr("Samples per second; SI suffixes allowed (2.4M, 250k). Press Enter to apply."));
    m_center = new QLineEdit(this);
    m_center->setToolTip(tr("RF frequency of 0 Hz in the signal (0 = unknown); SI suffixes allowed (433.92M). "
                            "Press Enter to apply."));
    form->addRow(tr("Sample rate:"), m_rate);
    form->addRow(tr("RF center:"), m_center);
    layout->addLayout(form);
    m_error = new QLabel(this);
    m_error->setStyleSheet(QStringLiteral("color: #c0392b"));
    m_error->hide();
    layout->addWidget(m_error);
    auto* row = new QHBoxLayout;
    m_apply = new QPushButton(tr("Apply"), this);
    m_apply->setToolTip(tr("Use the sample rate and center frequency above (remembered for the file)"));
    m_format = new QPushButton(tr("Format..."), this);
    m_format->setToolTip(tr("Change how the samples are read (format, byte order, header)"));
    row->addWidget(m_apply);
    row->addWidget(m_format);
    row->addStretch();
    layout->addLayout(row);
    layout->addStretch(1);
    connect(m_apply, &QPushButton::clicked, this, &SignalPanel::apply);
    connect(m_rate, &QLineEdit::returnPressed, this, &SignalPanel::apply);
    connect(m_center, &QLineEdit::returnPressed, this, &SignalPanel::apply);
    connect(m_format, &QPushButton::clicked, this, &SignalPanel::formatRequested);
    clear();
}

void SignalPanel::setSignal(const QString& name, const QString& details, const SignalInfo& info, bool canReformat) {
    m_has = true;
    m_info = info;
    m_name->setText(QStringLiteral("<b>%1</b>").arg(name.toHtmlEscaped()));
    m_details->setText(details);
    m_rate->setText(editText(info.sampleRate));
    m_center->setText(editText(info.centerFrequency));
    m_error->hide();
    for (QWidget* w : std::initializer_list<QWidget*>{m_rate, m_center, m_apply}) w->setEnabled(true);
    m_format->setEnabled(canReformat);
}

void SignalPanel::clear() {
    m_has = false;
    m_name->setText(tr("No signal."));
    m_details->clear();
    m_rate->clear();
    m_center->clear();
    m_error->hide();
    for (QWidget* w : std::initializer_list<QWidget*>{m_rate, m_center, m_apply, m_format}) w->setEnabled(false);
}

void SignalPanel::apply() {
    if (!m_has) return;
    double rate = 0, center = 0;
    if (!parseSI(m_rate->text().toStdString(), rate) || rate <= 0) {
        m_error->setText(tr("Enter a sample rate above 0, e.g. 2.4M."));
        m_error->show();
        return;
    }
    if (!parseSI(m_center->text().toStdString(), center)) {
        m_error->setText(tr("Enter a center frequency, e.g. 433.92M (0 = unknown)."));
        m_error->show();
        return;
    }
    m_error->hide();
    SignalInfo info = m_info;
    info.sampleRate = rate;
    info.centerFrequency = center;
    if (info == m_info) return;
    m_info = info;
    emit infoEdited(info);
}

// ---- MeasurementPanel --------------------------------------------------------------------------------

MeasurementPanel::MeasurementPanel(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 6, 8, 6);
    auto* row = new QHBoxLayout;
    row->addWidget(new QLabel(tr("Period cursors:"), this));
    m_periods = new QSpinBox(this);
    m_periods->setRange(0, 10000);
    m_periods->setSpecialValueText(tr("off"));
    m_periods->setToolTip(tr("Divide the selected time range into N equal parts. Stretch the selection until the lines "
                             "fall on symbol boundaries: N / duration is the symbol rate."));
    row->addWidget(m_periods);
    row->addStretch();
    layout->addLayout(row);
    m_label = new QLabel(this);
    m_label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_label->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    m_label->setWordWrap(true);
    layout->addWidget(m_label, 1);
    connect(m_periods, &QSpinBox::valueChanged, this, [this](int n) {
        if (m_model) m_model->setPeriods(n);
        emit periodsChanged(n);
    });
    refresh();
}

void MeasurementPanel::setModel(SignalModel* model) {
    if (m_model) disconnect(m_model, nullptr, this, nullptr);
    m_model = model;
    if (model) {
        connect(model, &SignalModel::selectionChanged, this, &MeasurementPanel::refresh);
        connect(model, &SignalModel::cursorChanged, this, &MeasurementPanel::refresh);
        connect(model, &SignalModel::infoChanged, this, &MeasurementPanel::refresh);
        const QSignalBlocker block(m_periods);
        m_periods->setValue(model->periods());
    }
    refresh();
}

void MeasurementPanel::setMeasurements(const std::map<std::string, double>& m) {
    m_measurements = m;
    refresh();
}

QString MeasurementPanel::text() const {
    return m_label->text();
}

void MeasurementPanel::refresh() {
    if (!m_model) {
        m_label->setText(tr("No signal."));
        return;
    }
    const SignalModel& m = *m_model;
    const double fs = m.sampleRate();
    const double fc = m.info().centerFrequency;
    QString t = QStringLiteral("<table cellspacing=2>");
    auto row = [&](const QString& k, const QString& v) { t += QStringLiteral("<tr><td><b>%1</b></td><td>%2</td></tr>").arg(k, v); };
    if (m.hasCursor()) {
        row(tr("Cursor"), secs(m.cursorSample() / fs) + (m.cursorHasFrequency() ? QStringLiteral(", ") + freq(m.cursorFrequency() + fc) : QString()));
    }
    if (m.hasSelection()) {
        const double s0 = static_cast<double>(m.selectionStart()), s1 = static_cast<double>(m.selectionEnd());
        const double d = (s1 - s0) / fs;
        row(tr("Selection"), secs(s0 / fs) + QStringLiteral(" .. ") + secs(s1 / fs));
        row(tr("Duration"), secs(d) + tr("  (%L1 samples)").arg(static_cast<qulonglong>(s1 - s0)));
        if (d > 0) row(tr("1 / duration"), freq(1.0 / d));
        if (m.periods() > 0 && d > 0) {
            const double rate = m.periods() / d;
            row(tr("Period rate"), QString::fromStdString(formatSI(rate, 6)) + tr("Bd  (period %1, %2 samples)")
                                                                          .arg(secs(d / m.periods()))
                                                                          .arg((s1 - s0) / m.periods(), 0, 'f', 3));
        }
    } else {
        row(tr("Selection"), tr("none (drag in a view)"));
    }
    if (m.hasBand()) {
        row(tr("Band"), freq(m.bandLow() + fc) + QStringLiteral(" .. ") + freq(m.bandHigh() + fc));
        row(tr("Band center"), freq((m.bandLow() + m.bandHigh()) / 2 + fc) +
                                   (fc != 0 ? tr("  (offset %1)").arg(freq((m.bandLow() + m.bandHigh()) / 2)) : QString()));
        row(tr("Band width"), freq(m.bandHigh() - m.bandLow()));
    }
    for (const auto& [k, v] : m_measurements) {
        if (k == "symbol_rate") row(tr("Symbol rate"), QString::fromStdString(formatSI(v, 6)) + tr("Bd (estimated)"));
        else if (k == "carrier") row(tr("Carrier"), freq(v + fc) + (fc != 0 ? tr("  (offset %1)").arg(freq(v)) : QString()) + tr(" (estimated)"));
        else if (k == "bandwidth") row(tr("Bandwidth"), freq(v) + tr(" (estimated)"));
    }
    t += QStringLiteral("</table>");
    m_label->setText(t);
}

// ---- AnnotationPanel ---------------------------------------------------------------------------------

AnnotationPanel::AnnotationPanel(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    m_table = new QTableWidget(0, 4, this);
    m_table->setHorizontalHeaderLabels({tr("Label"), tr("Start"), tr("Duration"), tr("Band")});
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->verticalHeader()->setVisible(false);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);
    layout->addWidget(m_table, 1);
    auto* row = new QHBoxLayout;
    auto* add = new QPushButton(tr("Add Selection"), this);
    add->setToolTip(tr("Mark the selected time range (and band) as an annotation"));
    auto* remove = new QPushButton(tr("Remove"), this);
    auto* go = new QPushButton(tr("Select"), this);
    go->setToolTip(tr("Select the annotation's range and band in the views"));
    row->addWidget(add);
    row->addWidget(remove);
    row->addWidget(go);
    row->addStretch();
    layout->addLayout(row);
    connect(add, &QPushButton::clicked, this, &AnnotationPanel::addFromSelection);
    connect(remove, &QPushButton::clicked, this, &AnnotationPanel::removeSelected);
    connect(m_table, &QTableWidget::currentCellChanged, this, [this](int r) {
        if (!m_updating && m_model) m_model->setHighlightedAnnotation(r);
    });
    auto select = [this] {
        const int r = m_table->currentRow();
        if (!m_model || r < 0 || static_cast<std::size_t>(r) >= m_model->annotations().size()) return;
        const Annotation& a = m_model->annotations()[static_cast<std::size_t>(r)];
        m_model->setSelection(a.start, a.start + a.length);
        if (a.hasBand()) {
            m_model->setBand(a.freqLow, a.freqHigh);
        } else {
            m_model->clearBand();
        }
        emit zoomTo(a.start, a.start + a.length);
    };
    connect(go, &QPushButton::clicked, this, select);
    connect(m_table, &QTableWidget::cellDoubleClicked, this, [select](int, int column) {
        if (column != 0) select();
    });
    connect(m_table, &QTableWidget::cellChanged, this, [this](int r, int c) {
        if (m_updating || !m_model || c != 0 || static_cast<std::size_t>(r) >= m_model->annotations().size()) return;
        Annotation a = m_model->annotations()[static_cast<std::size_t>(r)];
        a.label = m_table->item(r, 0)->text().toStdString();
        m_model->updateAnnotation(static_cast<std::size_t>(r), a);
    });
}

void AnnotationPanel::setModel(SignalModel* model) {
    if (m_model) disconnect(m_model, nullptr, this, nullptr);
    m_model = model;
    if (model) connect(model, &SignalModel::annotationsChanged, this, &AnnotationPanel::refresh);
    refresh();
}

int AnnotationPanel::rowCount() const {
    return m_table->rowCount();
}

void AnnotationPanel::refresh() {
    m_updating = true;
    m_table->setRowCount(0);
    if (m_model) {
        const auto& anns = m_model->annotations();
        const double fs = m_model->sampleRate();
        const double fc = m_model->info().centerFrequency;
        m_table->setRowCount(static_cast<int>(std::min<std::size_t>(anns.size(), 100000)));
        for (int r = 0; r < m_table->rowCount(); ++r) {
            const Annotation& a = anns[static_cast<std::size_t>(r)];
            m_table->setItem(r, 0, new QTableWidgetItem(QString::fromStdString(a.label)));
            auto ro = [](const QString& s) {
                auto* it = new QTableWidgetItem(s);
                it->setFlags(it->flags() & ~Qt::ItemIsEditable);
                return it;
            };
            m_table->setItem(r, 1, ro(secs(static_cast<double>(a.start) / fs)));
            m_table->setItem(r, 2, ro(secs(static_cast<double>(a.length) / fs)));
            m_table->setItem(r, 3, ro(a.hasBand() ? freq(a.freqLow + fc) + QStringLiteral(" .. ") + freq(a.freqHigh + fc) : tr("all")));
            if (!a.comment.empty()) m_table->item(r, 0)->setToolTip(QString::fromStdString(a.comment));
        }
        if (m_model->highlightedAnnotation() >= 0 && m_model->highlightedAnnotation() < m_table->rowCount()) {
            m_table->setCurrentCell(m_model->highlightedAnnotation(), 0);
        }
    }
    m_table->resizeColumnsToContents();
    m_updating = false;
}

void AnnotationPanel::addFromSelection() {
    if (!m_model || !m_model->hasSelection()) return;
    bool ok = false;
    const QString label = QInputDialog::getText(this, tr("Add Annotation"), tr("Label:"), QLineEdit::Normal,
                                                tr("Mark %1").arg(m_model->annotations().size() + 1), &ok);
    if (!ok) return;
    Annotation a;
    a.start = m_model->selectionStart();
    a.length = m_model->selectionEnd() - m_model->selectionStart();
    if (m_model->hasBand()) {
        a.freqLow = m_model->bandLow();
        a.freqHigh = m_model->bandHigh();
    }
    a.label = label.toStdString();
    m_model->addAnnotations({a});
}

void AnnotationPanel::removeSelected() {
    const int r = m_table->currentRow();
    if (m_model && r >= 0) m_model->removeAnnotation(static_cast<std::size_t>(r));
}

// ---- ReportPanel -----------------------------------------------------------------------------------------

ReportPanel::ReportPanel(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    m_text = new QPlainTextEdit(this);
    m_text->setReadOnly(true);
    m_text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_text->setPlaceholderText(tr("Reports of analysis tools appear here."));
    m_text->setLineWrapMode(QPlainTextEdit::NoWrap);
    layout->addWidget(m_text);
}

void ReportPanel::setText(const QString& text) {
    m_text->setPlainText(text);
    m_text->moveCursor(QTextCursor::End);
    m_text->ensureCursorVisible();
}

QString ReportPanel::text() const {
    return m_text->toPlainText();
}

} // namespace sd
