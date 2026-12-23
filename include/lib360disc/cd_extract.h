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
    DISC360_EXTRACT_WAV = 1,
    DISC360_EXTRACT_OPUS = 2 /* Ogg Opus, resampled to 48 kHz. E_NOTIMPL unless built with
                               * DISC360_LIBOPUS and linked with libopus. */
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
    /* Zero in the following fields keeps the defaults. */
    uint32_t opus_bitrate; /* Bits per second (VBR), 192000. */
    uint32_t read_processor, encode_processor; /* Hardware threads 1..5, the system's choice. */
    uint32_t opus_processors; /* Bit n: an Opus encoder on hardware thread n, below normal priority. One on encode_processor.
                               * Each needs 3 MB while a track is written. */
    const char* partial_path; /* The file being written, on the volume of the directory.
                               * Filename.part. An existing one is overwritten. The next track is
                               * read while one is finished: every other has a 2 behind this. */
    uint32_t skip_unreadable; /* A track the drive can't read has failed and the next one is read, as long as
                               * the same disc is in the drive. Zero: it ends the job. */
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
 * files are preserved (ERROR_ALREADY_EXISTS); cancel and failure keep
 * completed tracks. Encoding runs on a second thread. */
disc360_result disc360_cd_extract_open(const disc360_toc* toc,
                                       const disc360_cd_extract_options* options,
                                       disc360_cd_extract** out);
disc360_result disc360_cd_extract_get_state(disc360_cd_extract* job, disc360_cd_extract_state* state);
/* Explicit selections are processed in caller order. The plan is copied. */
disc360_result disc360_cd_extract_open_plan(const disc360_toc* toc,
                                            const disc360_cd_extract_plan* plan,
                                            disc360_cd_extract** out);
typedef enum disc360_cd_extract_track_status {
    DISC360_EXTRACT_WAITING = 0,
    DISC360_EXTRACT_WORKING = 1, /* Read or, after that, finished while the next one is read. */
    DISC360_EXTRACT_COMPLETED = 2,
    DISC360_EXTRACT_UNREADABLE = 3 /* Only with skip_unreadable. */
} disc360_cd_extract_track_status;
/* In extraction order, as the next two. A track that ended the job stays WORKING. */
disc360_result disc360_cd_extract_get_track_status(disc360_cd_extract* job, uint32_t index, uint32_t* status);
/* Checksums of completed tracks. S_FALSE if the index is pending or unreadable. */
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
