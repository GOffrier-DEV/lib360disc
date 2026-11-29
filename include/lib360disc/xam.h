#ifndef DISC360_XAM_H
#define DISC360_XAM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*disc360_xam_log)(void* context, const char* message, int32_t status);

/* Call once at app startup before monitoring eject. Returns 1 if installed
 * or already present, 0 otherwise. Only recognized XAM instruction sequences
 * are patched. The patch affects the loaded XAM image and is not reverted
 * by the library. The optional callback runs synchronously. */
int disc360_xam_install_eject_patch(disc360_xam_log log, void* context);

#ifdef __cplusplus
}
#endif
#endif
