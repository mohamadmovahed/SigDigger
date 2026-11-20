// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/ToolDialog.h"

#include "core/Units.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QSettings>
#include <QSpinBox>
#include <QVBoxLayout>

#include <cmath>

namespace sd {

namespace {
QString qs(const std::string& s) {
    return QString::fromStdString(s);
}

/// Compact text for a real value: SI prefix without unit ("2.4M", "-12.5k", "0.35").
QString realText(double v) {
    if (v == 0.0) return QStringLiteral("0");
    const double a = std::abs(v);
    auto num = [](double x) { return QString::number(x, 'g', 10); };
    if (a >= 1e9) return num(v / 1e9) + QLatin1Char('G');
    if (a >= 1e6) return num(v / 1e6) + QLatin1Char('M');
    if (a >= 1e4) return num(v / 1e3) + QLatin1Char('k');
    return num(v);
}

QString fillName(Fill f) {
    switch (f) {
    case Fill::BandCenter: return QObject::tr("center of the selected band");
    case Fill::BandWidth: return QObject::tr("width of the selected band");
    case Fill::BandLow: return QObject::tr("lower edge of the selected band");
    case Fill::BandHigh: return QObject::tr("upper edge of the selected band");
    case Fill::SymbolRate: return QObject::tr("measured symbol rate");
    case Fill::Carrier: return QObject::tr("measured carrier");
    case Fill::SampleRate: return QObject::tr("sample rate");
    case Fill::None: break;
    }
    return {};
}
} // namespace

std::optional<double> fillValue(Fill fill, const ToolInput& in) {
    auto meas = [&](const char* key) -> std::optional<double> {
        const auto it = in.measurements.find(key);
        if (it != in.measurements.end() && it->second != 0.0) return it->second;
        return std::nullopt;
    };
    switch (fill) {
    case Fill::BandCenter: return in.hasBand ? std::optional<double>(in.bandCenter()) : std::nullopt;
    case Fill::BandWidth: return in.hasBand ? std::optional<double>(in.bandWidth()) : std::nullopt;
    case Fill::BandLow: return in.hasBand ? std::optional<double>(in.bandLow) : std::nullopt;
    case Fill::BandHigh: return in.hasBand ? std::optional<double>(in.bandHigh) : std::nullopt;
    case Fill::SymbolRate:
        if (auto v = meas("cursor_rate")) return v;
        return meas("symbol_rate");
    case Fill::Carrier:
        if (auto v = meas("carrier")) return v;
        return in.hasBand ? std::optional<double>(in.bandCenter()) : std::nullopt;
    case Fill::SampleRate: return in.info.sampleRate;
    case Fill::None: break;
    }
    return std::nullopt;
}

ToolDialog::ToolDialog(const ITool& tool, const ToolInput& input, SamplePos selStart, SamplePos selEnd, QWidget* parent,
                       SamplePos viewStart, SamplePos viewEnd)
    : QDialog(parent), m_tool(tool), m_input(input), m_params(tool.params()), m_viewStart(viewStart), m_viewEnd(viewEnd),
      m_selStart(selStart), m_selEnd(selEnd) {
    const ToolInfo info = tool.info();
    setWindowTitle(qs(info.name));
    QSettings settings;
    settings.beginGroup("tools/" + qs(info.id));

    auto* description = new QLabel(qs(info.description), this);
    description->setWordWrap(true);
    auto* form = new QFormLayout;

    for (const ParamDef& p : m_params) {
        const QString key = qs(p.id);
        QWidget* editor = nullptr;
        switch (p.type) {
        case ParamDef::Type::Integer: {
            auto* spin = new QSpinBox(this);
            spin->setRange(static_cast<int>(std::max<std::int64_t>(p.min, INT32_MIN)),
                           static_cast<int>(std::min<std::int64_t>(p.max, INT32_MAX)));
            spin->setValue(settings.value(key, static_cast<qlonglong>(p.defaultValue)).toInt());
            m_readers[p.id] = [spin, id = p.id](ParamValues& v) {
                v.set(id, spin->value());
                return true;
            };
            connect(spin, &QSpinBox::valueChanged, this, &ToolDialog::validate);
            editor = spin;
            break;
        }
        case ParamDef::Type::Real: {
            auto* row = new QWidget(this);
            auto* layout = new QHBoxLayout(row);
            layout->setContentsMargins(0, 0, 0, 0);
            auto* edit = new QLineEdit(row);
            double initial = settings.value(key, p.defaultReal).toDouble();
            const std::optional<double> fv = fillValue(p.fill, m_input);
            if (fv && p.fill != Fill::SampleRate) initial = *fv; // a selection / measurement beats the last value
            edit->setText(realText(initial));
            edit->setToolTip(qs(p.tooltip).isEmpty() ? tr("Number, SI suffixes allowed: 2.4M, 12.5k, 1e6")
                                                     : qs(p.tooltip) + tr("\nSI suffixes allowed: 2.4M, 12.5k"));
            layout->addWidget(edit, 1);
            if (!p.unit.empty()) layout->addWidget(new QLabel(qs(p.unit), row));
            if (p.fill != Fill::None) {
                auto* fill = new QPushButton(tr("Fill"), row);
                fill->setToolTip(fv ? tr("Use the %1: %2").arg(fillName(p.fill), realText(*fv))
                                    : tr("Nothing to fill from (the %1 is not available)").arg(fillName(p.fill)));
                fill->setEnabled(fv.has_value());
                connect(fill, &QPushButton::clicked, this, [edit, v = fv.value_or(0.0)] { edit->setText(realText(v)); });
                layout->addWidget(fill);
            }
            m_readers[p.id] = [edit, p](ParamValues& v) {
                double x = 0.0;
                if (!parseSI(edit->text().toStdString(), x) || x < p.minReal || x > p.maxReal) return false;
                v.setReal(p.id, x);
                return true;
            };
            connect(edit, &QLineEdit::textChanged, this, &ToolDialog::validate);
            editor = row;
            break;
        }
        case ParamDef::Type::Boolean: {
            auto* check = new QCheckBox(qs(p.label), this);
            check->setChecked(settings.value(key, p.defaultValue != 0).toBool());
            m_readers[p.id] = [check, id = p.id](ParamValues& v) {
                v.set(id, check->isChecked() ? 1 : 0);
                return true;
            };
            connect(check, &QCheckBox::toggled, this, &ToolDialog::validate);
            check->setToolTip(qs(p.tooltip));
            form->addRow(check);
            continue;
        }
        case ParamDef::Type::Choice: {
            auto* combo = new QComboBox(this);
            for (const std::string& c : p.choices) combo->addItem(qs(c));
            combo->setCurrentIndex(std::clamp(settings.value(key, static_cast<qlonglong>(p.defaultValue)).toInt(), 0,
                                              std::max(0, combo->count() - 1)));
            m_readers[p.id] = [combo, id = p.id](ParamValues& v) {
                v.set(id, combo->currentIndex());
                return true;
            };
            connect(combo, &QComboBox::currentIndexChanged, this, &ToolDialog::validate);
            editor = combo;
            break;
        }
        case ParamDef::Type::SaveFile: {
            auto* row = new QWidget(this);
            auto* layout = new QHBoxLayout(row);
            layout->setContentsMargins(0, 0, 0, 0);
            auto* edit = new QLineEdit(row);
            edit->setText(settings.value(key, qs(p.defaultText)).toString());
            auto* browse = new QPushButton(tr("Browse..."), row);
            layout->addWidget(edit, 1);
            layout->addWidget(browse);
            const QString filter = p.choices.empty() ? tr("All files (*)") : qs(p.choices.front());
            connect(browse, &QPushButton::clicked, this, [this, edit, filter] {
                const QString path = QFileDialog::getSaveFileName(this, tr("Save As"), edit->text(), filter);
                if (!path.isEmpty()) edit->setText(QDir::toNativeSeparators(path));
            });
            m_readers[p.id] = [edit, id = p.id](ParamValues& v) {
                v.setText(id, QDir::fromNativeSeparators(edit->text().trimmed()).toStdString());
                return true;
            };
            connect(edit, &QLineEdit::textChanged, this, &ToolDialog::validate);
            editor = row;
            break;
        }
        case ParamDef::Type::Text: {
            auto* edit = new QLineEdit(this);
            edit->setText(settings.value(key, qs(p.defaultText)).toString());
            m_readers[p.id] = [edit, id = p.id](ParamValues& v) {
                v.setText(id, edit->text().toStdString());
                return true;
            };
            connect(edit, &QLineEdit::textChanged, this, &ToolDialog::validate);
            editor = edit;
            break;
        }
        }
        editor->setToolTip(editor->toolTip().isEmpty() ? qs(p.tooltip) : editor->toolTip());
        form->addRow(qs(p.label) + QStringLiteral(":"), editor);
    }

    // Input range
    auto* scope = new QWidget(this);
    auto* row = new QHBoxLayout(scope);
    row->setContentsMargins(0, 0, 0, 0);
    auto* whole = new QRadioButton(tr("Whole signal"), scope);
    const double dur = static_cast<double>(selEnd - selStart) / input.info.sampleRate;
    m_selection = new QRadioButton(selEnd > selStart ? tr("Selection (%1)").arg(qs(formatTime(dur))) : tr("Selection"), scope);
    m_selection->setEnabled(selEnd > selStart);
    const bool partView = viewEnd > viewStart && (viewStart > input.begin || viewEnd < input.end);
    m_visible = new QRadioButton(partView ? tr("Visible window (%1)").arg(qs(formatTime(static_cast<double>(viewEnd - viewStart) / input.info.sampleRate)))
                                          : tr("Visible window"),
                                 scope);
    m_visible->setEnabled(partView);
    m_visible->setToolTip(tr("Only the part of the signal shown in the views (e.g. while playing)"));
    // Estimation tools work on a part of the signal: without a selection they start on the visible window.
    const bool estimator = info.category == "Analysis" && info.id != "analysis.bursts";
    (selEnd > selStart ? m_selection : (estimator && partView ? m_visible : whole))->setChecked(true);
    row->addWidget(whole);
    row->addWidget(m_selection);
    row->addWidget(m_visible);
    row->addStretch();
    form->addRow(tr("Input:"), scope);
    if (input.hasBand) {
        auto* band = new QLabel(tr("Selected band: %1 .. %2 (width %3)")
                                    .arg(qs(formatFrequency(input.bandLow, 6)), qs(formatFrequency(input.bandHigh, 6)),
                                         qs(formatFrequency(input.bandWidth(), 6))),
                                this);
        band->setStyleSheet(QStringLiteral("color: palette(placeholder-text)"));
        form->addRow(QString(), band);
    }

    m_error = new QLabel(this);
    m_error->setStyleSheet(QStringLiteral("color: #c0392b"));
    m_error->setWordWrap(true);
    m_buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    m_buttons->button(QDialogButtonBox::Ok)->setText(tr("Run"));

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(description);
    layout->addLayout(form);
    layout->addWidget(m_error);
    layout->addWidget(m_buttons);
    setMinimumWidth(460);

    connect(whole, &QRadioButton::toggled, this, &ToolDialog::validate);
    connect(m_visible, &QRadioButton::toggled, this, &ToolDialog::validate);
    connect(m_buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(m_buttons, &QDialogButtonBox::accepted, this, [this, id = qs(info.id)] {
        QSettings s;
        s.beginGroup("tools/" + id);
        const ParamValues v = values();
        for (const ParamDef& p : m_params) {
            if (p.type == ParamDef::Type::Text || p.type == ParamDef::Type::SaveFile) s.setValue(qs(p.id), qs(v.text(p.id)));
            else if (p.type == ParamDef::Type::Real) s.setValue(qs(p.id), v.real(p.id));
            else s.setValue(qs(p.id), static_cast<qlonglong>(v.integer(p.id)));
        }
        accept();
    });
    validate();
}

ParamValues ToolDialog::values() const {
    ParamValues v;
    for (const auto& [id, read] : m_readers) read(v);
    return v;
}

bool ToolDialog::selectionOnly() const {
    return m_selection->isChecked();
}

bool ToolDialog::visibleOnly() const {
    return m_visible->isChecked();
}

void ToolDialog::range(SamplePos& begin, SamplePos& end) const {
    if (selectionOnly()) {
        begin = m_selStart;
        end = m_selEnd;
    } else if (visibleOnly()) {
        begin = m_viewStart;
        end = m_viewEnd;
    } else {
        begin = m_input.begin;
        end = m_input.end;
    }
}

void ToolDialog::validate() {
    ParamValues v;
    m_inputError.clear();
    for (const ParamDef& p : m_params) {
        const auto it = m_readers.find(p.id);
        if (it != m_readers.end() && !it->second(v)) {
            m_inputError = tr("%1: enter a number between %2 and %3")
                               .arg(qs(p.label), realText(std::max(p.minReal, -1e15)), realText(std::min(p.maxReal, 1e15)));
            break;
        }
    }
    std::string error = m_inputError.toStdString();
    if (error.empty()) {
        ToolInput in = m_input;
        range(in.begin, in.end);
        error = m_tool.validate(v, in);
    }
    m_error->setText(qs(error));
    m_error->setVisible(!error.empty());
    m_buttons->button(QDialogButtonBox::Ok)->setEnabled(error.empty());
}

} // namespace sd
