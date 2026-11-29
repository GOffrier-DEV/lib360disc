#ifndef DISC360_CD_OSD_H
#define DISC360_CD_OSD_H

#include <xtl.h>
#include <d3d9.h>
#include <lib360disc/cdda.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct disc360_playback_osd disc360_cd_osd;

typedef enum disc360_cd_osd_action {
    DISC360_CD_OSD_NONE, DISC360_CD_OSD_TOGGLE_PAUSE,
    DISC360_CD_OSD_PREVIOUS, DISC360_CD_OSD_NEXT
} disc360_cd_osd_action;

/* Optional stock CD transport. Owns XUI while open; don't open alongside
 * another XUI user. Retains the device and scales to its back buffer. */
disc360_result disc360_cd_osd_open(IDirect3DDevice9* device, const D3DPRESENT_PARAMETERS* present,
                                  disc360_cd_osd** out);
void disc360_cd_osd_close(disc360_cd_osd* osd);
/* The host supplies newly pressed XInput button bits and applies actions. */
disc360_cd_osd_action disc360_cd_osd_update(disc360_cd_osd* osd, uint32_t pressed);
/* Draw after EndScene and before Present. Elapsed time is in seconds. */
void disc360_cd_osd_draw(disc360_cd_osd* osd, double elapsed, const disc360_cdda_state* state);
/* Optional UTF-8 status text, copied on call. NULL restores the track clock. */
void disc360_cd_osd_set_message(disc360_cd_osd* osd, const char* text);

#ifdef __cplusplus
}
#endif
#endif
