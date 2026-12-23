#pragma once

namespace lcs {

// Writes logs/lcs_crash_<date>.txt (and .dmp on Windows) when the process is about to die: fatal faults,
// abort() and uncaught C++ exceptions. The guest registers of the faulting thread are included, since
// most faults start with a bad guest pointer.
void install_crash_handler();

// An error box for the player; only stderr in automated runs (hidden window) and on Linux.
void show_fatal_message(const char* text);

#if defined(LCS_PLATFORM_WINDOWS)
// The filter of the __try around the native code the game calls (CoreCallbacks::CallSVC). Reports the
// faults nobody below handled, those of the graphics driver and system DLLs included.
long report_unhandled_native_fault(void* exception_pointers);
#endif

} // namespace lcs
