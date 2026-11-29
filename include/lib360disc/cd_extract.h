#ifndef DISC360_CD_EXTRACT_H
#define DISC360_CD_EXTRACT_H

#include <lib360disc/cd_lookup.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct disc360_cd_extract disc360_cd_extract;

typedef struct disc360_cd_extract_options {
    const char* directory; /* Created if missing. Parent must exist. */
    int32_t sample_offset; /* Stereo frames; positive reads later, range -5880..5880. */
    const disc360_musicbrainz_metadata* metadata; /* Optional tags; copied during open. */
} disc360_cd_extract_options;

typedef enum disc360_cd_extract_format {
    DISC360_EXTRACT_FLAC = 0,
    DISC360_EXTRACT_WAV = 1
} disc360_cd_extract_format;

typedef struct disc360_cd_extract_track {
    uint32_t number; /* Physical audio track number. */
    const char* filename; /* Optional basename, including extension. */
} disc360_cd_extract_track;

typedef struct disc360_cd_extract_plan {
    disc360_cd_extract_options options;
    disc360_cd_extract_format format;
    const disc360_cd_extract_track* tracks; /* NULL with count zero selects all audio. */
    uint32_t track_count;
} disc360_cd_extract_plan;

typedef struct disc360_cd_extract_track_report {
    uint32_t track_number, audio_index;
    int32_t sample_offset;
    disc360_accuraterip_crc crc;
    uint32_t accuraterip_eligible; /* Audio-only TOC with an AccurateRip disc ID. */
    disc360_accuraterip_id accuraterip_id;
} disc360_cd_extract_track_report;

typedef struct disc360_cd_extract_verification {
    disc360_cd_lookup_status database;
    uint32_t confidence_v1, confidence_v2;
} disc360_cd_extract_verification;

typedef struct disc360_cd_extract_state {
    uint32_t track, track_percent, disc_percent;
    uint32_t completed_tracks, total_tracks, finished;
    disc360_result result; /* On finish: S_OK, S_FALSE (cancelled), or failure. */
} disc360_cd_extract_state;

/* Extract audio tracks from the inserted disc to trackNN.flac. The worker
 * checks the current TOC against the supplied snapshot before reading.
 * Close optical playback first. Serialize host calls. Existing output
 * files are preserved; cancel and failure keep completed tracks. */
disc360_result disc360_cd_extract_open(const disc360_toc* toc,
                                       const disc360_cd_extract_options* options,
                                       disc360_cd_extract** out);
disc360_result disc360_cd_extract_get_state(disc360_cd_extract* job, disc360_cd_extract_state* state);
/* Explicit selections are processed in caller order. The plan is copied. */
disc360_result disc360_cd_extract_open_plan(const disc360_toc* toc,
                                            const disc360_cd_extract_plan* plan,
                                            disc360_cd_extract** out);
/* Completed checksums in extraction order. S_FALSE if the index is pending. */
disc360_result disc360_cd_extract_get_crc(disc360_cd_extract* job, uint32_t index,
                                           disc360_accuraterip_crc* crc);
disc360_result disc360_cd_extract_get_track_report(disc360_cd_extract* job, uint32_t index,
                                                    disc360_cd_extract_track_report* report);
/* Optional online lookup archive. Compare a completed report with a lookup
 * for the same disc. The database field distinguishes unavailable records
 * from a fetched record with zero matching confidence. */
disc360_result disc360_cd_extract_verify_track(const disc360_cd_extract_track_report* report,
    disc360_cd_lookup* lookup, disc360_cd_extract_verification* verification);
void disc360_cd_extract_cancel(disc360_cd_extract* job);
void disc360_cd_extract_close(disc360_cd_extract* job); /* Cancels and joins. */

#ifdef __cplusplus
}
#endif
#endif
