#pragma once

namespace lcs {

// Writes logs/crash_<date>.txt (and .dmp on Windows) when the process is about to die: fatal faults in
// our own code or in the C runtime called from it, abort() and uncaught C++ exceptions. The guest
// registers of the faulting thread are included, since most faults start with a bad guest pointer.
void install_crash_handler();

} // namespace lcs
