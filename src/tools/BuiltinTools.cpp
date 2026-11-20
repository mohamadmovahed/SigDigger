// SPDX-License-Identifier: GPL-3.0-or-later
#include "tools/BuiltinTools.h"

#include "tools/ToolUtil.h"

namespace sd {

void registerBuiltinTools(ToolSink& sink) {
    registerEditTools(sink);
    registerAnalysisTools(sink);
    registerDemodTools(sink);
}

} // namespace sd
