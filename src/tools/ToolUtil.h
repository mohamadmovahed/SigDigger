// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/Units.h"
#include "plugin_api/SigDiggerPlugin.h"

#include <functional>
#include <string>
#include <vector>

namespace sd {

/// Reads the input range into memory, at most `maxSamples` (the first ones). Sets `truncated` when shortened.
std::vector<cf> readInput(const ToolInput& in, std::size_t maxSamples, bool* truncated = nullptr);

/// Streams the input range block by block, with progress and cancellation. Returns false when cancelled.
bool forEachBlock(const ToolInput& in, JobControl& control, const std::function<void(std::vector<cf>&)>& work,
                  std::size_t blockSize = 1 << 16);

/// Text helpers for reports.
std::string fmtNum(const char* format, double v);
std::string hzText(double hz);
std::string rateText(double sps);
std::string baudText(double bd);

/// Default maximum number of samples analysis tools load (2^24 = 16.7 M samples, 128 MB).
inline constexpr std::size_t kAnalysisMaxSamples = std::size_t{1} << 24;

void registerEditTools(ToolSink& sink);
void registerAnalysisTools(ToolSink& sink);
void registerDemodTools(ToolSink& sink);

} // namespace sd

namespace sd {

/// A tool made of lambdas, so built-in tools need no class each.
class LambdaTool final : public ITool {
public:
    using RunFn = std::function<void(const ToolInput&, const ParamValues&, ToolOutput&, JobControl&)>;
    using ValidateFn = std::function<std::string(const ParamValues&, const ToolInput&)>;

    LambdaTool(ToolInfo info, std::vector<ParamDef> params, RunFn run, ValidateFn validate = {})
        : m_info(std::move(info)), m_params(std::move(params)), m_run(std::move(run)), m_validate(std::move(validate)) {}

    ToolInfo info() const override { return m_info; }
    std::vector<ParamDef> params() const override { return m_params; }
    std::string validate(const ParamValues& v, const ToolInput& in) const override {
        return m_validate ? m_validate(v, in) : std::string();
    }
    void run(const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& c) const override { m_run(in, v, out, c); }

private:
    ToolInfo m_info;
    std::vector<ParamDef> m_params;
    RunFn m_run;
    ValidateFn m_validate;
};

inline void addTool(ToolSink& sink, ToolInfo info, std::vector<ParamDef> params, LambdaTool::RunFn run,
                    LambdaTool::ValidateFn validate = {}) {
    sink.add(std::make_unique<LambdaTool>(std::move(info), std::move(params), std::move(run), std::move(validate)));
}

} // namespace sd
