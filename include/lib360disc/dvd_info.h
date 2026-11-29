#ifndef DISC360_DVD_INFO_H
#define DISC360_DVD_INFO_H

#include <lib360disc/drive.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DISC360_DVD_MAX_AUDIO 8
#define DISC360_DVD_MAX_SUBTITLES 32

typedef struct disc360_dvd_stream_info {
    uint32_t slot; /* One-based authored stream slot. */
    uint32_t codec; /* DVD audio_format for audio; zero for DVD subpicture. */
    uint32_t channels;
    char language[3]; /* Two-letter code or empty if unspecified. */
} disc360_dvd_stream_info;

typedef struct disc360_dvd_info {
    uint32_t titles, main_title, chapters, angles;
    uint32_t duration_seconds; /* Estimated from the title's authored program chains. */
    uint32_t width, height, pal, widescreen, mpeg_version;
    uint32_t audio_count, subtitle_count;
    disc360_dvd_stream_info audio[DISC360_DVD_MAX_AUDIO];
    disc360_dvd_stream_info subtitles[DISC360_DVD_MAX_SUBTITLES];
} disc360_dvd_info;

/* Synchronous DVD-Video detection. Reads the video manager IFO (or backup)
 * without walking title sets or opening playback. S_OK means recognized;
 * S_FALSE means no readable DVD-Video manager, and failures indicate that the
 * disc could not be opened. Does not retain the drive. */
disc360_result disc360_dvd_probe(void);

/* Synchronous DVD-Video IFO inspection. Longest estimated title wins.
 * An S_OK result with main_title == 0 means DVD-Video was recognized
 * but no title could be inspected. Does not start playback or decode VOBs. */
disc360_result disc360_dvd_read_info(disc360_dvd_info* info);

/* Read the main estimate and a range of title snapshots in one IFO pass.
 * first_title is one-based. Pass count = 0 and entries = NULL for only the
 * main estimate. Each entry's main_title is its inspected title number;
 * zero marks unavailable metadata or a slot beyond info->titles.
 * Use first_title = the desired number and count = 1 to inspect one title.
 * info and entries must not overlap. Caller owns both output buffers. */
disc360_result disc360_dvd_read_titles(disc360_dvd_info* info, uint32_t first_title,
                                     uint32_t count, disc360_dvd_info* entries);

#ifdef __cplusplus
}
#endif
#endif
