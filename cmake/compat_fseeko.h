// Compatibility shim for Android API < 24 (Android 5.1 / Phicomm R1).
// bionic < 24 does not export fseeko/ftello in the global namespace, but the
// NDK libc++ <fstream> implementation calls them. Provide inline wrappers.
// Only relevant for C/C++ translation units; skip assembly preprocessing.
#ifndef XZ_COMPAT_FSEEKO_H
#define XZ_COMPAT_FSEEKO_H

#ifndef __ASSEMBLER__

#include <stdio.h>

#ifdef __ANDROID__
#if __ANDROID_API__ < 24

static inline int fseeko(FILE* fp, off_t off, int whence) {
    return fseek(fp, (long)off, whence);
}
static inline off_t ftello(FILE* fp) {
    return (off_t)ftell(fp);
}

#endif
#endif

#endif  // !__ASSEMBLER__

#endif  // XZ_COMPAT_FSEEKO_H
