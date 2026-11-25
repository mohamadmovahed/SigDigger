// SPDX-License-Identifier: GPL-3.0-or-later
// Live SDR input: the dialog that opens a receiver and the panel that controls a running capture.
#pragma once

#include "sdr/LiveCapture.h"
#include "sdr/SdrDevice.h"

#include <QDialog>
#include <QWidget>

#include <memory>
#include <vector>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QPushButton;

namespace sd {

/// Chooses a backend, a device and the receiver settings.
class LiveDialog : public QDialog {
    Q_OBJECT
public:
    explicit LiveDialog(const std::vector<SdrBackend*>& backends, QWidget* parent = nullptr);

    SdrBackend* backend() const;
    QString deviceArgs() const;
    QString deviceLabel() const;
    SdrSettings settings() const;
    /// Seconds of signal kept for viewing and analysis.
    double historySeconds() const;

    /// For tests: selects a backend by name.
    void selectBackend(const QString& name);

    void accept() override;

private:
    void refreshDevices();
    void saveSettings() const;
    bool parse(SdrSettings& s, double& history, QString* error) const;

    std::vector<SdrBackend*> m_backends;
    QComboBox* m_backend = nullptr;
    QComboBox* m_device = nullptr;
    QLineEdit* m_args = nullptr;
    QLineEdit* m_rate = nullptr;
    QLineEdit* m_frequency = nullptr;
    QLineEdit* m_bandwidth = nullptr;
    QDoubleSpinBox* m_gain = nullptr;
    QCheckBox* m_agc = nullptr;
    QLineEdit* m_antenna = nullptr;
    QLineEdit* m_history = nullptr;
    QLabel* m_error = nullptr;
};

/// Controls of the live tab: tuning, gain, following the newest samples, recording, snapshots, stop.
class LivePanel : public QWidget {
    Q_OBJECT
public:
    explicit LivePanel(QWidget* parent = nullptr);

    /// Shows a capture (null: no live tab is current).
    void setCapture(LiveCapture* capture, bool follow);
    LiveCapture* capture() const { return m_capture; }
    /// Updates the counters (called by a timer).
    void refresh();
    bool follow() const;
    void setFollow(bool on);
    bool openRecordingWhenDone() const;

signals:
    void followChanged(bool on);
    void retuned(double frequency); ///< after a successful tune
    void recordRequested();         ///< start or stop
    void snapshotRequested();
    void stopRequested();

private:
    void tune();
    void applyGain();

    LiveCapture* m_capture = nullptr;
    QLabel* m_device = nullptr;
    QLineEdit* m_frequency = nullptr;
    QDoubleSpinBox* m_gain = nullptr;
    QCheckBox* m_agc = nullptr;
    QCheckBox* m_follow = nullptr;
    QPushButton* m_record = nullptr;
    QCheckBox* m_openRecording = nullptr;
    QPushButton* m_snapshot = nullptr;
    QPushButton* m_stop = nullptr;
    QLabel* m_stats = nullptr;
    QLabel* m_error = nullptr;
};

} // namespace sd
