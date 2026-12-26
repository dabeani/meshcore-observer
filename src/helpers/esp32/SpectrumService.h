#pragma once

// Firmware side of the Spectrum view (LOCAL ADDITION, not in upstream); see
// src/helpers/Spectrum.h. Costs nothing until a browser asks for /api/spectrum, and
// stops a few seconds after the last request.

#ifdef WITH_STATISTICS

#include <helpers/radiolib/RadioLibWrappers.h>

namespace SpectrumService {

void loop(RadioLibWrapper& radio);   // main loop: measures the next few frequencies

}  // namespace SpectrumService

#endif
