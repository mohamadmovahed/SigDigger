// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "plugin_api/SigDiggerPlugin.h"

namespace sd {

/// Adds every tool built into SigDigger (edit, filter, resample, analysis, demodulation).
void registerBuiltinTools(ToolSink& sink);

} // namespace sd
