#ifndef DISC360_DVD_NAV_H
#define DISC360_DVD_NAV_H

#include <lib360disc/drive.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct disc360_dvd_nav disc360_dvd_nav;

typedef enum disc360_dvd_command {
    DISC360_DVD_UP, DISC360_DVD_DOWN, DISC360_DVD_LEFT, DISC360_DVD_RIGHT,
    DISC360_DVD_ACTIVATE, DISC360_DVD_ROOT_MENU, DISC360_DVD_TITLE_MENU,
    DISC360_DVD_CONTINUE, DISC360_DVD_PREVIOUS_CHAPTER, DISC360_DVD_NEXT_CHAPTER,
    DISC360_DVD_SEEK_BACKWARD, DISC360_DVD_SEEK_FORWARD,
    DISC360_DVD_NEXT_ANGLE, DISC360_DVD_REPEAT_AB
} disc360_dvd_command;

typedef struct disc360_dvd_nav_state {
    uint32_t title, chapter;
    uint32_t waiting, still_seconds, has_menu_buttons;
    int32_t highlight_left, highlight_top, highlight_right, highlight_bottom;
} disc360_dvd_nav_state;

enum { DISC360_DVD_TIMELINE_MAX_CHAPTERS = 255 };
typedef struct disc360_dvd_timeline {
    unsigned title, chapter, angle, angles, chapter_count;
    uint64_t position_90khz;
    uint64_t chapter_end_90khz[DISC360_DVD_TIMELINE_MAX_CHAPTERS];
} disc360_dvd_timeline;

/* Open the DVD VM and prefetch program stream bytes. Use one consumer thread.
 * Title/chapter zero starts authored First Play. */
disc360_result disc360_dvd_nav_open(int32_t title, int32_t chapter, disc360_dvd_nav** out);
void disc360_dvd_nav_close(disc360_dvd_nav* nav);
/* S_OK supplies bytes; S_FALSE indicates a boundary or end. Inspect state.
 * Reads block until data or a boundary is available. */
disc360_result disc360_dvd_nav_read(disc360_dvd_nav* nav, void* data, uint32_t capacity,
                                   uint32_t* bytes_read);
disc360_result disc360_dvd_nav_get_state(disc360_dvd_nav* nav, disc360_dvd_nav_state* out);
/* Acknowledge a WAIT after draining the preceding decode/output queues. */
disc360_result disc360_dvd_nav_resume_wait(disc360_dvd_nav* nav);
disc360_result disc360_dvd_nav_command(disc360_dvd_nav* nav, disc360_dvd_command command);

#ifdef __cplusplus
}
#endif
#endif
