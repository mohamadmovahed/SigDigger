// SPDX-License-Identifier: GPL-3.0-or-later
#include "sdr/SdrBackends.h"

namespace sd {

std::vector<std::unique_ptr<SdrBackend>> makeSdrBackends() {
    std::vector<std::unique_ptr<SdrBackend>> out;
#ifdef SIGDIGGER_HAVE_SOAPY
    out.push_back(makeSoapyBackend());
#endif
#ifdef SIGDIGGER_HAVE_IIO
    out.push_back(makeIioBackend());
#endif
    out.push_back(makeSimulatedBackend());
    return out;
}

} // namespace sd
