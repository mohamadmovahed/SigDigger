// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "gui/Dvbs2Monitor.h"

#include <QWidget>

#include <functional>
#include <map>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QSpinBox;

namespace sd {

/// Shows the DVB-S2 / S2X receiver's state while the signal is viewed or played (see Dvbs2Monitor): lock,
/// MODCOD, Es/N0, offsets, counters and the constellation of the last frame, with the receiver's settings.
class Dvbs2Panel : public QWidget {
    Q_OBJECT
public:
    explicit Dvbs2Panel(Dvbs2Monitor* monitor, QWidget* parent = nullptr);
    /// Supplies the current tab's measurements (symbol rate, carrier) for the "From measurements" button.
    void setMeasurementSource(std::function<std::map<std::string, double>()> source) { m_measurements = std::move(source); }
    /// The status text shown (tests).
    QString statusText() const;

private:
    void apply();
    void refresh();
    void fillFromMeasurements();
    /// Shows the monitor's settings in the fields (when they were changed elsewhere).
    void showSettings();
    bool m_showing = false;

    Dvbs2Monitor* m_monitor;
    std::function<std::map<std::string, double>()> m_measurements;
    QCheckBox* m_enable = nullptr;
    QCheckBox* m_wait = nullptr;
    QLineEdit* m_rate = nullptr;
    QLineEdit* m_carrier = nullptr;
    QComboBox* m_rolloff = nullptr;
    QSpinBox* m_gold = nullptr;
    QLabel* m_lock = nullptr;
    QLabel* m_status = nullptr;
    QWidget* m_plot = nullptr;
};

} // namespace sd
