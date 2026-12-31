#pragma once
// Put in front of every C++ source by build.rs. glibc 2.43 gave these functions new symbol versions (they no
// longer set errno); a library built there would not load on an older system. Ask for the original versions.
#if defined(__linux__) && defined(__x86_64__) && defined(__GNUC__)
__asm__(".symver remainderf,remainderf@GLIBC_2.2.5");
__asm__(".symver atan2f,atan2f@GLIBC_2.2.5");
__asm__(".symver asinf,asinf@GLIBC_2.2.5");
__asm__(".symver acosf,acosf@GLIBC_2.2.5");
#endif
