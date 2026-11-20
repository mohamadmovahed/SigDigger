// SPDX-License-Identifier: GPL-3.0-or-later
#include "tools/ToolUtil.h"

#include <cstdio>

namespace sd {

std::vector<cf> readInput(const ToolInput& in, std::size_t maxSamples, bool* truncated) {
    const std::uint64_t len = in.length();
    const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(len, maxSamples));
    if (truncated) *truncated = n < len;
    return in.source.readVector(in.begin, n);
}

bool forEachBlock(const ToolInput& in, JobControl& control, const std::function<void(std::vector<cf>&)>& work,
                  std::size_t blockSize) {
    control.setTotal(in.length());
    BlockReader reader(in.source, in.begin, in.end, blockSize);
    std::vector<cf> block;
    while (!reader.atEnd()) {
        if (control.cancelled()) return false;
        block = reader.next();
        if (block.empty()) break;
        const std::size_t n = block.size();
        work(block);
        control.advance(n);
    }
    return !control.cancelled();
}

std::string fmtNum(const char* format, double v) {
    char buf[128];
    std::snprintf(buf, sizeof buf, format, v);
    return buf;
}

std::string hzText(double hz) {
    return formatFrequency(hz, 6);
}

std::string rateText(double sps) {
    return formatRate(sps);
}

std::string baudText(double bd) {
    return formatSI(bd, 6) + "Bd";
}

} // namespace sd
