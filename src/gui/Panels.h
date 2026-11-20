// SPDX-License-Identifier: GPL-3.0-or-later
// Side panels: measurements (cursor, selection, band, period cursors), annotations, report.
#pragma once

#include "gui/SignalModel.h"

#include <QPointer>
#include <QWidget>

#include <map>

class QLabel;
class QLineEdit;
class QPushButton;
class QPlainTextEdit;
class QSpinBox;
class QTableWidget;

namespace sd {

/// The signal's file and format, with its sample rate and RF center frequency editable (Enter or Apply).
class SignalPanel : public QWidget {
    Q_OBJECT
public:
    explicit SignalPanel(QWidget* parent = nullptr);
    /// Shows a signal; `canReformat` enables the Format button (raw files).
    void setSignal(const QString& name, const QString& details, const SignalInfo& info, bool canReformat);
    void clear();

signals:
    /// The user changed the sample rate and/or center frequency.
    void infoEdited(const SignalInfo& info);
    /// The user wants to change how the samples are read (raw files).
    void formatRequested();

private:
    void apply();

    SignalInfo m_info;
    bool m_has = false;
    QLabel* m_name = nullptr;
    QLabel* m_details = nullptr;
    QLineEdit* m_rate = nullptr;
    QLineEdit* m_center = nullptr;
    QLabel* m_error = nullptr;
    QPushButton* m_apply = nullptr;
    QPushButton* m_format = nullptr;
};

/// Cursor position, selection, band and the symbol rate from the period cursors, plus the values tools
/// measured (symbol rate, carrier).
class MeasurementPanel : public QWidget {
    Q_OBJECT
public:
    explicit MeasurementPanel(QWidget* parent = nullptr);
    void setModel(SignalModel* model);
    void setMeasurements(const std::map<std::string, double>& m);
    QString text() const;

signals:
    /// The period cursor count changed (the main window also stores it as "cursor_rate").
    void periodsChanged(int n);

private:
    void refresh();

    QPointer<SignalModel> m_model;
    std::map<std::string, double> m_measurements;
    QLabel* m_label = nullptr;
    QSpinBox* m_periods = nullptr;
};

/// Table of annotations (SigMF annotations, detected bursts, user marks). Click selects one in the views,
/// double click selects its range; Add marks the current selection.
class AnnotationPanel : public QWidget {
    Q_OBJECT
public:
    explicit AnnotationPanel(QWidget* parent = nullptr);
    void setModel(SignalModel* model);
    int rowCount() const;

signals:
    void zoomTo(SamplePos start, SamplePos end);

private:
    void refresh();
    void addFromSelection();
    void removeSelected();

    QPointer<SignalModel> m_model;
    QTableWidget* m_table = nullptr;
    bool m_updating = false;
};

/// Text reports of tools, newest at the bottom.
class ReportPanel : public QWidget {
    Q_OBJECT
public:
    explicit ReportPanel(QWidget* parent = nullptr);
    void setText(const QString& text);
    QString text() const;

private:
    QPlainTextEdit* m_text = nullptr;
};

} // namespace sd
