// SPDX-License-Identifier: GPL-3.0-or-later
// Backend factories (internal to the sdr library).
#pragma once

#include "sdr/SdrDevice.h"

namespace sd {

#ifdef SIGDIGGER_HAVE_SOAPY
std::unique_ptr<SdrBackend> makeSoapyBackend();
#endif
#ifdef SIGDIGGER_HAVE_IIO
std::unique_ptr<SdrBackend> makeIioBackend();
#endif

} // namespace sd
