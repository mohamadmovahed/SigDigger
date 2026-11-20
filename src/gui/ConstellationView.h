// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "gui/SignalModel.h"

#include <QPointer>
#include <QWidget>

class QSpinBox;
class QLabel;

namespace sd {

/// I/Q scatter plot: the points a tool produced (recovered symbols), or the samples of the selection (every
/// N-th from an offset, so an oversampled signal can be viewed at its symbol instants).
class ConstellationView : public QWidget {
    Q_OBJECT
public:
    explicit ConstellationView(QWidget* parent = nullptr);
    void setModel(SignalModel* model);
    std::size_t pointCount() const { return m_points.size(); }

protected:
    void paintEvent(QPaintEvent*) override;

private:
    void refresh();

    QPointer<SignalModel> m_model;
    std::vector<cf> m_points;
    bool m_fromTool = false;
    QSpinBox* m_step = nullptr;
    QSpinBox* m_offset = nullptr;
    QLabel* m_info = nullptr;
};

} // namespace sd
