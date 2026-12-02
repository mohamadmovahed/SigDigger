// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/SignalModel.h"

#include <algorithm>
#include <cmath>

namespace sd {

SignalModel::SignalModel(std::shared_ptr<const SignalSource> source, SignalInfo info, QObject* parent)
    : QObject(parent), m_source(std::move(source)), m_info(info) {
    fitTime();
    fitFreq();
}

void SignalModel::setInfo(const SignalInfo& info) {
    if (info == m_info) return;
    const double ratio = info.sampleRate / m_info.sampleRate;
    m_info = info;
    m_bandLow *= ratio;
    m_bandHigh *= ratio;
    fitFreq();
    emit infoChanged();
    emit selectionChanged();
}

void SignalModel::setView(double start, double length) {
    const double count = static_cast<double>(std::max<std::uint64_t>(sampleCount(), 1));
    length = std::clamp(length, std::min(8.0, count), count);
    start = std::clamp(start, 0.0, std::max(0.0, count - length));
    if (start == m_viewStart && length == m_viewLength) return;
    m_viewStart = start;
    m_viewLength = length;
    emit viewChanged();
}

void SignalModel::zoomTime(double factor, double anchor) {
    const double len = m_viewLength * factor;
    const double rel = m_viewLength > 0 ? (anchor - m_viewStart) / m_viewLength : 0.5;
    setView(anchor - rel * len, len);
}

void SignalModel::panTime(double samples) {
    setView(m_viewStart + samples, m_viewLength);
}

void SignalModel::fitTime() {
    m_viewStart = 0;
    m_viewLength = static_cast<double>(std::max<std::uint64_t>(sampleCount(), 1));
    emit viewChanged();
}

void SignalModel::setFreqView(double lo, double hi) {
    const double nl = nyquistLow(), nh = nyquistHigh();
    const double minSpan = m_info.sampleRate / 1e6;
    double span = std::clamp(hi - lo, minSpan, nh - nl);
    lo = std::clamp(lo, nl, nh - span);
    hi = lo + span;
    if (lo == m_freqLow && hi == m_freqHigh) return;
    m_freqLow = lo;
    m_freqHigh = hi;
    emit freqViewChanged();
}

void SignalModel::zoomFreq(double factor, double anchor) {
    const double span = (m_freqHigh - m_freqLow) * factor;
    const double rel = (anchor - m_freqLow) / std::max(m_freqHigh - m_freqLow, 1e-30);
    setFreqView(anchor - rel * span, anchor - rel * span + span);
}

void SignalModel::fitFreq() {
    m_freqLow = nyquistLow();
    m_freqHigh = nyquistHigh();
    emit freqViewChanged();
}

void SignalModel::setSelection(SamplePos start, SamplePos end) {
    if (end < start) std::swap(start, end);
    end = std::min<SamplePos>(end, sampleCount());
    start = std::min(start, end);
    if (start == m_selStart && end == m_selEnd) return;
    m_selStart = start;
    m_selEnd = end;
    emit selectionChanged();
}

void SignalModel::clearSelection() {
    if (!hasSelection()) return;
    m_selStart = m_selEnd = 0;
    emit selectionChanged();
}

void SignalModel::setBand(double lo, double hi) {
    if (hi < lo) std::swap(lo, hi);
    lo = std::max(lo, nyquistLow());
    hi = std::min(hi, nyquistHigh());
    if (lo == m_bandLow && hi == m_bandHigh) return;
    m_bandLow = lo;
    m_bandHigh = hi;
    emit selectionChanged();
}

void SignalModel::clearBand() {
    if (!hasBand()) return;
    m_bandLow = m_bandHigh = 0.0;
    emit selectionChanged();
}

void SignalModel::setPeriods(int n) {
    n = std::max(0, n);
    if (n == m_periods) return;
    m_periods = n;
    emit selectionChanged();
}

double SignalModel::cursorRate() const {
    if (m_periods <= 0 || !hasSelection()) return 0.0;
    return static_cast<double>(m_periods) / seconds(static_cast<double>(m_selEnd - m_selStart));
}

void SignalModel::setCursor(double sample, double freq, bool hasFreq) {
    m_hasCursor = true;
    m_cursorSample = sample;
    m_cursorFreq = freq;
    m_cursorHasFreq = hasFreq;
    emit cursorChanged();
}

void SignalModel::clearCursor() {
    if (!m_hasCursor) return;
    m_hasCursor = false;
    emit cursorChanged();
}

void SignalModel::setFftSize(std::size_t n) {
    n = std::clamp<std::size_t>(n, 16, 1 << 18);
    if (n == m_fftSize) return;
    m_fftSize = n;
    emit displayChanged();
}

void SignalModel::setWindow(WindowType w) {
    if (w == m_window) return;
    m_window = w;
    emit displayChanged();
}

void SignalModel::setLevels(float lo, float hi) {
    if (hi <= lo) hi = lo + 1.0f;
    if (lo == m_dbMin && hi == m_dbMax) return;
    m_dbMin = lo;
    m_dbMax = hi;
    emit displayChanged();
}

void SignalModel::setAutoLevels(bool on) {
    if (on == m_autoLevels) return;
    m_autoLevels = on;
    emit displayChanged();
}

void SignalModel::suggestLevels(float lo, float hi) {
    if (!m_autoLevels) return;
    // Ignore tiny changes so the picture does not flicker while scrolling.
    if (std::abs(lo - m_dbMin) < 2.0f && std::abs(hi - m_dbMax) < 2.0f) return;
    setLevels(lo, hi);
}

void SignalModel::setColorMap(ColorMapType t) {
    if (t == m_colorMap.type()) return;
    m_colorMap = ColorMap(t);
    emit displayChanged();
}

void SignalModel::setTimeMode(TimeMode m) {
    if (m == m_timeMode) return;
    m_timeMode = m;
    emit displayChanged();
}

void SignalModel::setAnnotations(std::vector<Annotation> a) {
    m_annotations = std::move(a);
    m_highlight = -1;
    emit annotationsChanged();
}

void SignalModel::addAnnotations(const std::vector<Annotation>& a) {
    if (a.empty()) return;
    m_annotations.insert(m_annotations.end(), a.begin(), a.end());
    std::stable_sort(m_annotations.begin(), m_annotations.end(),
                     [](const Annotation& x, const Annotation& y) { return x.start < y.start; });
    emit annotationsChanged();
}

void SignalModel::removeAnnotation(std::size_t index) {
    if (index >= m_annotations.size()) return;
    m_annotations.erase(m_annotations.begin() + static_cast<std::ptrdiff_t>(index));
    m_highlight = -1;
    emit annotationsChanged();
}

void SignalModel::updateAnnotation(std::size_t index, const Annotation& a) {
    if (index >= m_annotations.size()) return;
    m_annotations[index] = a;
    emit annotationsChanged();
}

void SignalModel::setHighlightedAnnotation(int index) {
    if (index == m_highlight) return;
    m_highlight = index;
    emit annotationsChanged();
}

void SignalModel::setConstellation(std::vector<cf> points) {
    m_constellation = std::move(points);
    emit constellationChanged();
}

void SignalModel::setHandTool(bool on) {
    if (on == m_handTool) return;
    m_handTool = on;
    emit handToolChanged(on);
}

} // namespace sd
