#ifndef DISC360_CDDA_H
#define DISC360_CDDA_H

#include <lib360disc/drive.h>
#include <lib360disc/pcm_output.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DISC360_CDDA_SECTORS_PER_SECOND 75u

typedef struct disc360_cdda disc360_cdda;

typedef struct disc360_cdda_state {
    uint32_t track; /* Physical TOC track number; data tracks are skipped. */
    uint32_t position_sectors, duration_sectors;
    uint32_t paused, ended;
} disc360_cdda_state;

/* XAudio2 playback on a worker thread. Open reads the TOC synchronously.
 * first_track = 0 selects the first audio track. S_FALSE means no audio
 * tracks in a readable TOC. Serialize host calls and optical playback. */
disc360_result disc360_cdda_open(uint32_t first_track, disc360_cdda** out);
/* Re-read and compare the full physical TOC on the playback handle before
 * starting its worker. A mismatch returns HRESULT_FROM_WIN32(ERROR_MEDIA_CHANGED). */
disc360_result disc360_cdda_open_checked(uint32_t first_track, const disc360_toc* expected,
                                        disc360_cdda** out);
/* Host mixer; 44.1 kHz, at most four outstanding PCM buffers. */
disc360_result disc360_cdda_open_with_output(uint32_t first_track, const disc360_pcm_output* output,
                                              disc360_cdda** out);
void disc360_cdda_close(disc360_cdda* player);
disc360_result disc360_cdda_get_toc(disc360_cdda* player, disc360_toc* toc);
/* Returns the worker's HRESULT on failure. At disc end, ended is set;
 * selecting or seeking to a track restarts playback unless paused. */
disc360_result disc360_cdda_get_state(disc360_cdda* player, disc360_cdda_state* state);
disc360_result disc360_cdda_pause(disc360_cdda* player, int paused);
/* Queues a track-relative seek. track and sector must identify audio
 * inside the TOC range. A later seek supersedes an unprocessed request. */
disc360_result disc360_cdda_seek(disc360_cdda* player, uint32_t track, uint32_t sector);

/* Linear gain, 0 to 1 (the default), applied to PCM as it is queued, so it
 * is heard after the queued buffers (under a second). */
disc360_result disc360_cdda_set_volume(disc360_cdda* player, float volume);
/* Copies the stereo PCM, as read from the disc (before gain), that has been
 * heard since *cursor, and moves *cursor past it; returns the frames copied.
 * Only the newest max_frames are given. Start with *cursor = 0, per handle.
 * For meters and visualizers. */
uint32_t disc360_cdda_read_played(disc360_cdda* player, uint64_t* cursor, int16_t* stereo,
                                  uint32_t max_frames);
/* What follows a track that plays out. With repeat the disc never ends. With
 * shuffle every audio track plays once, in random order, before any repeats.
 * Both are off by default. */
disc360_result disc360_cdda_set_mode(disc360_cdda* player, int shuffle, int repeat);

#ifdef __cplusplus
}
#endif
#endif
