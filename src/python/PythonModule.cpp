// SPDX-License-Identifier: GPL-3.0-or-later
// Entry point of the Python module loaded by PythonEngine::instance().
#include "python/PythonEngine.h"

SD_PLUGIN_EXPORT sd::PythonEngine* sigdigger_create_python_engine(int version) {
    return version == sd::PythonEngine::kModuleVersion ? &sd::pythonEngineImpl() : nullptr;
}
