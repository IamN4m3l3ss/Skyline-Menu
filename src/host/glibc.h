// Put in front of every file: these got new versions in glibc 2.43, which would be needed to load us otherwise.
// build.sh fails the release if any symbol needs a glibc newer than 2.39.
#ifdef __x86_64__
__asm__(".symver acosf,acosf@GLIBC_2.2.5");
__asm__(".symver atan2f,atan2f@GLIBC_2.2.5");
__asm__(".symver log10f,log10f@GLIBC_2.2.5");
__asm__(".symver remainderf,remainderf@GLIBC_2.2.5");
__asm__(".symver sqrtf,sqrtf@GLIBC_2.2.5");
#endif
