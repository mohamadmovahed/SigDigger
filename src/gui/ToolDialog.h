// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "plugin_api/SigDiggerPlugin.h"

#include <QDialog>

#include <functional>
#include <map>
#include <optional>

class QLabel;
class QRadioButton;
class QDialogButtonBox;

namespace sd {

/// The value a Fill hint gives for this input (band, measurements), if any.
std::optional<double> fillValue(Fill fill, const ToolInput& input);

/// Settings dialog generated from a tool's ParamDef list, plus the input range (whole signal or selection).
/// Real parameters with a Fill hint start from the selection / last measurement and have a button to apply it.
class ToolDialog : public QDialog {
    Q_OBJECT
public:
    /// `input` covers the whole signal and carries the band and measurements; `selStart`/`selEnd` is the time
    /// selection (empty = none).
    /// `viewStart`/`viewEnd` is the visible time window (offered as an input when it is not the whole signal).
    ToolDialog(const ITool& tool, const ToolInput& input, SamplePos selStart, SamplePos selEnd, QWidget* parent = nullptr,
               SamplePos viewStart = 0, SamplePos viewEnd = 0);

    ParamValues values() const;
    bool selectionOnly() const;
    bool visibleOnly() const;
    /// The chosen input range.
    void range(SamplePos& begin, SamplePos& end) const;
    /// Text of the first invalid field, or empty.
    QString inputError() const { return m_inputError; }

private:
    void validate();

    const ITool& m_tool;
    ToolInput m_input;
    std::vector<ParamDef> m_params;
    std::map<std::string, std::function<bool(ParamValues&)>> m_readers; // false = invalid text
    QRadioButton* m_selection = nullptr;
    QRadioButton* m_visible = nullptr;
    SamplePos m_viewStart = 0;
    SamplePos m_viewEnd = 0;
    QLabel* m_error = nullptr;
    QDialogButtonBox* m_buttons = nullptr;
    QString m_inputError;
    SamplePos m_selStart;
    SamplePos m_selEnd;
};

} // namespace sd
