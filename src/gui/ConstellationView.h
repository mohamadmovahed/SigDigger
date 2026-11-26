// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "gui/SignalModel.h"

#include <QPointer>
#include <QWidget>

class QSpinBox;
class QLabel;
class QTimer;

namespace sd {

/// I/Q scatter plot: the points a tool produced (recovered symbols), or the samples of the selection or, without
/// one, of the newest part of the visible window (every N-th from an offset, so an oversampled signal can be
/// viewed at its symbol instants). Follows the window while it moves (playback, live).
class ConstellationView : public QWidget {
    Q_OBJECT
public:
    explicit ConstellationView(QWidget* parent = nullptr);
    void setModel(SignalModel* model);
    std::size_t pointCount() const { return m_points.size(); }
    const std::vector<cf>& points() const { return m_points; }

protected:
    void paintEvent(QPaintEvent*) override;
    void showEvent(QShowEvent*) override;

private:
    void refresh();
    /// Refreshes at most every 50 ms while the visible window moves (playback), and not at all while hidden.
    void scheduleRefresh();

    QPointer<SignalModel> m_model;
    std::vector<cf> m_points;
    bool m_fromTool = false;
    QSpinBox* m_step = nullptr;
    QSpinBox* m_offset = nullptr;
    QLabel* m_info = nullptr;
    QTimer* m_viewTimer = nullptr;
    bool m_dirty = false;
};

} // namespace sd
