// SPDX-License-Identifier: GPL-3.0-or-later
#include "dsp/Spectrum.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace sd {

SpectrumFrame::SpectrumFrame(std::size_t fftSize, WindowType window)
    : m_fft(fftSize), m_window(makeWindow(window, fftSize, true)), m_buf(fftSize) {
    double sum = 0.0;
    for (float w : m_window) sum += w;
    m_norm = static_cast<float>(1.0 / std::max(sum * sum, 1e-30));
}

void SpectrumFrame::powerDb(const cf* in, std::size_t available, float* out) {
    const std::size_t n = m_fft.size();
    const std::size_t m = std::min(available, n);
    for (std::size_t i = 0; i < m; ++i) m_buf[i] = in[i] * m_window[i];
    std::fill(m_buf.begin() + static_cast<std::ptrdiff_t>(m), m_buf.end(), cf(0, 0));
    m_fft.forward(m_buf.data(), m_buf.data());
    const std::size_t h = n / 2;
    for (std::size_t i = 0; i < n; ++i) {
        const cf v = m_buf[(i + n - h) % n];
        out[i] = toDb((v.real() * v.real() + v.imag() * v.imag()) * m_norm);
    }
}

void SpectrumFrame::accumulatePower(const cf* in, std::size_t available, float* acc) {
    const std::size_t n = m_fft.size();
    const std::size_t m = std::min(available, n);
    for (std::size_t i = 0; i < m; ++i) m_buf[i] = in[i] * m_window[i];
    std::fill(m_buf.begin() + static_cast<std::ptrdiff_t>(m), m_buf.end(), cf(0, 0));
    m_fft.forward(m_buf.data(), m_buf.data());
    const std::size_t h = n / 2;
    for (std::size_t i = 0; i < n; ++i) {
        const cf v = m_buf[(i + n - h) % n];
        acc[i] += (v.real() * v.real() + v.imag() * v.imag()) * m_norm;
    }
}

namespace {

template <typename Reader>
Psd welch(std::uint64_t length, const PsdOptions& o, Reader read, JobControl* control) {
    Psd psd;
    const std::size_t n = std::max<std::size_t>(o.fftSize, 2);
    SpectrumFrame frame(n, o.window);
    psd.enbwBins = windowEnbw(makeWindow(o.window, n, true));
    std::vector<double> sum(n, 0.0);
    std::vector<float> mx(n, -std::numeric_limits<float>::infinity());
    std::vector<float> mn(n, std::numeric_limits<float>::infinity());
    std::vector<float> one(n);
    std::vector<cf> buf(n);

    const double hop = std::max(1.0, static_cast<double>(n) * (1.0 - std::clamp(o.overlap, 0.0, 0.95)));
    std::uint64_t frames = length <= n ? 1 : static_cast<std::uint64_t>((static_cast<double>(length - n)) / hop) + 1;
    double step = hop;
    if (frames > o.maxAverages) {
        frames = o.maxAverages;
        step = length > n ? static_cast<double>(length - n) / static_cast<double>(std::max<std::uint64_t>(frames - 1, 1)) : 0;
    }
    if (control) control->setTotal(frames);
    for (std::uint64_t f = 0; f < frames; ++f) {
        if (control && control->cancelled()) break;
        const auto pos = static_cast<std::uint64_t>(std::llround(static_cast<double>(f) * step));
        const std::size_t got = read(pos, buf.data(), n);
        std::fill(one.begin(), one.end(), 0.0f);
        frame.accumulatePower(buf.data(), got, one.data());
        for (std::size_t i = 0; i < n; ++i) {
            sum[i] += one[i];
            mx[i] = std::max(mx[i], one[i]);
            mn[i] = std::min(mn[i], one[i]);
        }
        ++psd.averages;
        if (control) control->advance(1);
    }
    psd.averageDb.resize(n);
    psd.maxDb.resize(n);
    psd.minDb.resize(n);
    const double k = psd.averages ? 1.0 / static_cast<double>(psd.averages) : 1.0;
    for (std::size_t i = 0; i < n; ++i) {
        psd.averageDb[i] = toDb(static_cast<float>(sum[i] * k));
        psd.maxDb[i] = toDb(psd.averages ? mx[i] : 0.0f);
        psd.minDb[i] = toDb(psd.averages ? mn[i] : 0.0f);
    }
    return psd;
}

} // namespace

Psd computePsd(const SignalSource& src, SamplePos begin, SamplePos end, const PsdOptions& o, JobControl* control) {
    end = std::min<SamplePos>(end, src.sampleCount());
    const std::uint64_t len = end > begin ? end - begin : 0;
    return welch(len, o, [&](std::uint64_t pos, cf* dst, std::size_t n) {
        const std::size_t want = static_cast<std::size_t>(std::min<std::uint64_t>(n, len > pos ? len - pos : 0));
        return src.read(begin + pos, dst, want);
    }, control);
}

Psd computePsd(const std::vector<cf>& x, const PsdOptions& o) {
    return welch(x.size(), o, [&](std::uint64_t pos, cf* dst, std::size_t n) {
        const std::size_t m = pos < x.size() ? std::min<std::size_t>(n, x.size() - static_cast<std::size_t>(pos)) : 0;
        std::copy(x.begin() + static_cast<std::ptrdiff_t>(pos), x.begin() + static_cast<std::ptrdiff_t>(pos + m), dst);
        return m;
    }, nullptr);
}

} // namespace sd
