// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/SignalFile.h"

#include <QDialog>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QSpinBox;
class QPushButton;

namespace sd {

/// Asks how to read a raw sample file: sample format, byte order, I/Q order, sample rate, center frequency and
/// header bytes. Starts from the guesses in `file` (extension, file name) and shows the resulting length.
class OpenRawDialog : public QDialog {
    Q_OBJECT
public:
    OpenRawDialog(const SignalFile& file, std::uint64_t fileBytes, QWidget* parent = nullptr);
    SignalFile result() const;

private:
    void updateInfo();
    bool read(SignalFile& f) const;

    SignalFile m_file;
    std::uint64_t m_bytes;
    QComboBox* m_format = nullptr;
    QCheckBox* m_bigEndian = nullptr;
    QCheckBox* m_swap = nullptr;
    QLineEdit* m_rate = nullptr;
    QLineEdit* m_center = nullptr;
    QSpinBox* m_header = nullptr;
    QLabel* m_info = nullptr;
    QPushButton* m_ok = nullptr;
};

} // namespace sd
