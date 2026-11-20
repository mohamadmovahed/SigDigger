// SPDX-License-Identifier: GPL-3.0-or-later
// Example SigDigger plugin: raises the signal to the power N. The spectrum of x^2 shows a line at twice the
// carrier of a BPSK signal, x^4 one at four times the carrier of QPSK, and so on.
#include "plugin_api/SigDiggerPlugin.h"

namespace {

class PowerTool : public sd::ITool {
public:
    sd::ToolInfo info() const override {
        return {"example.power", "Raise to Power N", "Examples",
                "Outputs x^N for every sample (normalized to unit power first). Look at the spectrum of the result: "
                "lines show the carrier of M-PSK signals at N times its frequency."};
    }
    std::vector<sd::ParamDef> params() const override {
        return {sd::ParamDef::integer("n", "Power N", 2, 1, 16)};
    }
    void run(const sd::ToolInput& in, const sd::ParamValues& v, sd::ToolOutput& out, sd::JobControl& control) const override {
        const int n = static_cast<int>(v.integer("n"));
        // Power estimate from the first block for the normalization.
        sd::BlockReader probe(in.source, in.begin, in.end);
        double p = 0.0;
        const auto& first = probe.next();
        for (sd::cf s : first) p += std::norm(s);
        const float g = first.empty() ? 1.0f : static_cast<float>(1.0 / std::sqrt(std::max(p / static_cast<double>(first.size()), 1e-30)));
        control.setTotal(in.length());
        sd::BlockReader reader(in.source, in.begin, in.end);
        while (!reader.atEnd() && !control.cancelled()) {
            std::vector<sd::cf> block = reader.next();
            for (sd::cf& s : block) {
                const sd::cf x = s * g;
                sd::cf y(1, 0);
                for (int k = 0; k < n; ++k) y *= x;
                s = y;
            }
            out.samples.write(block);
            control.advance(block.size());
        }
        out.info.centerFrequency *= n;
        out.outputName = "x^" + std::to_string(n);
    }
};

} // namespace

SD_PLUGIN_EXPORT int sigdigger_plugin_api_version() {
    return sd::kPluginApiVersion;
}

SD_PLUGIN_EXPORT void sigdigger_register_tools(sd::ToolSink& sink) {
    sink.add(std::make_unique<PowerTool>());
}
