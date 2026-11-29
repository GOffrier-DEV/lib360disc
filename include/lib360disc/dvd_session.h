#ifndef DISC360_DVD_SESSION_H
#define DISC360_DVD_SESSION_H

#include <xtl.h>
#include <d3d9.h>
#include <lib360disc/dvd_nav.h>
#include <lib360disc/pcm_output.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct disc360_dvd_session disc360_dvd_session;

typedef enum disc360_dvd_display_mode {
    DISC360_DVD_FIT, DISC360_DVD_FIT_ALTERNATE, DISC360_DVD_FILL,
    DISC360_DVD_STRETCH, DISC360_DVD_NATIVE, DISC360_DVD_LETTERBOX_ZOOM,
    DISC360_DVD_DISPLAY_MODE_COUNT,
    DISC360_DVD_STOCK_ZOOM = DISC360_DVD_DISPLAY_MODE_COUNT
} disc360_dvd_display_mode;

typedef struct disc360_dvd_state {
    /* Latest navigation read position; read-ahead may put it ahead of video. */
    unsigned title, chapter;
    unsigned segment, still_seconds, menu_buttons, subtitle_tracks;
    RECT highlight; /* DVD picture coordinates. */
    double position_seconds, duration_seconds; /* Current playback segment. */
} disc360_dvd_state;

typedef struct disc360_dvd_bitmap {
    unsigned picture_width, picture_height;
    int x, y, width, height, stride;
    const uint8_t* indices;
    const uint8_t* palette; /* Native FFmpeg 32-bit ARGB entries. */
    int colors;
} disc360_dvd_bitmap;

typedef void (*disc360_dvd_bitmap_sink)(void* context, const disc360_dvd_bitmap* bitmap);

typedef struct disc360_dvd_video_frame {
    const uint8_t* planes[3]; /* 8-bit Y, U, V (4:2:0). */
    uint32_t strides[3], width, height;
    float display_aspect;
    double duration_seconds;
    int64_t pts_90khz; /* Authored timestamp, or -1 when unavailable. May reset at a boundary. */
    uint32_t segment, deinterlaced;
} disc360_dvd_video_frame;

/* Called on the open/update thread for presented pictures. Planes are borrowed
 * until return. Copy them to retain the last picture through a still. The
 * callback must not reenter the session. */
typedef void (*disc360_dvd_video_sink)(void* context, const disc360_dvd_video_frame* frame);

/* The DVD decoder opens at 48 kHz; up to 32 buffers may be outstanding. */
typedef disc360_pcm_output disc360_dvd_pcm_output;

/* No Direct3D or native audio output is created. Video is delivered during
 * open and update. Pass NULL audio for silent playback. Serialize host calls. */
disc360_result disc360_dvd_session_open_sinks(int32_t title, int32_t chapter,
    disc360_dvd_video_sink video, void* video_context, const disc360_dvd_pcm_output* audio,
    disc360_dvd_session** out);
/* Direct3D adapter with host audio or NULL for silence. */
disc360_result disc360_dvd_session_open_d3d(IDirect3DDevice9* device, int32_t title, int32_t chapter,
    const disc360_dvd_pcm_output* audio, disc360_dvd_session** out);

/* Use one session on the host's render thread. Do not run the legacy player
 * or other optical playback in parallel. Open blocks while priming decoders.
 * Title/chapter are one-based; pass both zero for authored First Play.
 * Device is retained until close. Audio uses the session's XAudio2 output. */
disc360_result disc360_dvd_session_open(IDirect3DDevice9* device, int32_t title, int32_t chapter,
                                       disc360_dvd_session** out);
void disc360_dvd_session_close(disc360_dvd_session* session);
disc360_result disc360_dvd_session_pause(disc360_dvd_session* session, int paused);
/* Queue a switch to the next decodable audio stream. S_FALSE means busy
 * or unavailable. After S_OK, poll on the render thread: E_PENDING while
 * switching, S_OK on success, S_FALSE if no alternate track could open. */
disc360_result disc360_dvd_session_next_audio(disc360_dvd_session* session);
disc360_result disc360_dvd_session_poll_audio(disc360_dvd_session* session);
/* Borrowed language label, or NULL when unavailable. Subtitle tracks are
 * one-based; audio uses the current track and ignores the track parameter. */
const char* disc360_dvd_session_track_language(disc360_dvd_session* session,
                                              int subtitle, unsigned track);

/* Advance before drawing. Supply wall-clock seconds since the previous update.
 * S_FALSE is terminal DVD navigation completion, failures are terminal errors.
 * The menu/still snapshot is optional and can be compared between updates.
 * Subtitle tracks are one-based decoder tracks; zero disables title subtitles.
 * Menu subpictures are still delivered. Bitmap pointers are valid only within
 * the callback, which must not reenter the session. A NULL sink discards output. */
disc360_result disc360_dvd_session_update(disc360_dvd_session* session, double elapsed,
                                         unsigned subtitle_track, disc360_dvd_bitmap_sink sink,
                                         void* context, disc360_dvd_state* state);
/* Snapshot matched to the current displayed picture. S_FALSE means no
 * matching title position. With chapter_count > 0, the final chapter end
 * is the title duration and all times use the same 90 kHz clock.
 * A zero chapter_count means authored boundaries could not be mapped to
 * this clock (for example, for a title spanning multiple PGCs).
 * Only chapter_count entries are written on success. */
disc360_result disc360_dvd_session_get_timeline(disc360_dvd_session* session, disc360_dvd_timeline* out);
/* Draws video inside the host's BeginScene/EndScene on its current target.
 * Host owns overlays, presentation and render-state restoration. */
disc360_result disc360_dvd_session_draw(disc360_dvd_session* session, unsigned width, unsigned height);
/* Applies to video, DVD subpictures and menu focus together. */
disc360_result disc360_dvd_session_set_display_mode(disc360_dvd_session* session,
                                                    disc360_dvd_display_mode mode);
/* Optional D3D9 overlay adapter. Call after drawing video, inside the same
 * scene. Draws the selected subtitle track, menu subpicture and button focus. */
disc360_result disc360_dvd_session_draw_overlays(disc360_dvd_session* session, unsigned width,
                                                unsigned height, unsigned subtitle_track);
/* Returns S_FALSE if the command could not be queued in the current state.
 * Angle changes require a multi-angle title. Repeat marks A, then B within
 * the same program chain, then clears the loop on the third press.
 * Repeat boundaries are approximate because DVD seeks are block-based. */
disc360_result disc360_dvd_session_command(disc360_dvd_session* session, disc360_dvd_command command);

#ifdef __cplusplus
}
#endif
#endif
