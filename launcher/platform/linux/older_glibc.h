#pragma once

// Included first in every C++ file of the Linux launcher (launcher/CMakeLists.txt). The AppImage is built on a recent
// system, where these two functions got new versions (glibc 2.43) that Ubuntu 24.04, Debian 13 and SteamOS don't have.
// The first versions are in every glibc and give the same results. tools/build_appimage.py checks what is left.
#if defined(__GLIBC__) || defined(__linux__)
#if defined(__x86_64__)
__asm__(".symver atan2f, atan2f@GLIBC_2.2.5");
__asm__(".symver sqrtf, sqrtf@GLIBC_2.2.5");
#endif
#endif
