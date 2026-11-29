#ifndef DISC360_DVD_OSD_H
#define DISC360_DVD_OSD_H

#include <lib360disc/dvd_session.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct disc360_playback_osd disc360_dvd_osd;

typedef enum disc360_dvd_osd_action {
    DISC360_OSD_NONE, DISC360_OSD_TOGGLE_PAUSE, DISC360_OSD_DISPLAY_MODE,
    DISC360_OSD_SUBTITLE_TRACK, DISC360_OSD_TOGGLE_ZOOM, DISC360_OSD_NEXT_AUDIO,
    DISC360_OSD_STOP, DISC360_OSD_PREVIOUS_CHAPTER, DISC360_OSD_NEXT_CHAPTER,
    DISC360_OSD_SEEK_BACKWARD, DISC360_OSD_SEEK_FORWARD,
    DISC360_OSD_DISC_UP, DISC360_OSD_DISC_DOWN, DISC360_OSD_DISC_LEFT, DISC360_OSD_DISC_RIGHT,
    DISC360_OSD_DISC_ACTIVATE, DISC360_OSD_ROOT_MENU, DISC360_OSD_TITLE_MENU, DISC360_OSD_CONTINUE,
    DISC360_OSD_NEXT_ANGLE, DISC360_OSD_REPEAT_AB
} disc360_dvd_osd_action;

/* The stock 360DVD Playback and Display panels. On the render thread, open
 * with the host's device and presentation parameters. The OSD retains the
 * device and owns XUI until closed; do not open alongside another XUI user.
 * The stock 720x480 layout scales to the device's back buffer. Close before
 * resetting the device. No controller polling or Present calls. */
disc360_result disc360_dvd_osd_open(IDirect3DDevice9* device, const D3DPRESENT_PARAMETERS* present,
                                   disc360_dvd_osd** out);
void disc360_dvd_osd_close(disc360_dvd_osd* osd);

/* Pass newly pressed XInput button bits. The host applies the returned action. */
disc360_dvd_osd_action disc360_dvd_osd_update(disc360_dvd_osd* osd, uint32_t pressed,
                                             double elapsed, int paused, const disc360_dvd_state* state);
/* Draw after EndScene and before Present. Times are in seconds. Languages
 * may be NULL; subtitle is a one-based track or zero for off. */
void disc360_dvd_osd_draw(disc360_dvd_osd* osd, int paused, double elapsed, double position,
                          double duration, const char* audio_language, const char* subtitle_language,
                          unsigned subtitle);
void disc360_dvd_osd_show_track(disc360_dvd_osd* osd, int subtitle, unsigned track,
                                const char* language);

#ifdef __cplusplus
}
#endif
#endif
