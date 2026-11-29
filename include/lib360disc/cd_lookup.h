#ifndef DISC360_CD_LOOKUP_H
#define DISC360_CD_LOOKUP_H

#include <lib360disc/drive.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct disc360_cd_lookup disc360_cd_lookup;

typedef enum disc360_cd_lookup_status {
    DISC360_CD_LOOKUP_DISABLED, DISC360_CD_LOOKUP_PENDING, DISC360_CD_LOOKUP_CHOOSE_EDITION,
    DISC360_CD_LOOKUP_FOUND, DISC360_CD_LOOKUP_NOT_FOUND, DISC360_CD_LOOKUP_UNAVAILABLE,
    DISC360_CD_LOOKUP_CANCELLED
} disc360_cd_lookup_status;

enum {
    DISC360_LOOKUP_ACCURATERIP = 1,
    DISC360_LOOKUP_MUSICBRAINZ = 2,
    DISC360_LOOKUP_COVER_ART = 4,
    DISC360_LOOKUP_GNUDB = 8, /* Fallback after MusicBrainz is unavailable or has no match. */
    DISC360_CD_MAX_EDITIONS = 32
};

typedef struct disc360_accuraterip_id {
    uint32_t first, second, cddb;
} disc360_accuraterip_id;

typedef struct disc360_accuraterip_crc {
    uint32_t v1, v2;
} disc360_accuraterip_crc;

typedef struct disc360_musicbrainz_edition {
    char release_id[37], label[128];
} disc360_musicbrainz_edition;

typedef struct disc360_musicbrainz_track {
    char title[256], artist[256], isrc[13];
    char track_id[37], recording_id[37];
    char artist_ids[256], artists[256], artist_sort[256], isrcs[256];
    char composers[256], lyricists[256], producers[256], performers[256], writers[256];
} disc360_musicbrainz_track;

typedef struct disc360_musicbrainz_metadata {
    char release_id[37];
    char album[256], artist[256], date[16], label[128], catalog[64];
    char barcode[32], country[16], status[32], media[64], release_group_id[37];
    char packaging[64], language[16], script[16], disambiguation[256];
    char genre[128], metadata_source[16], cddb_id[9];
    char album_artist_ids[256], album_artist_sort[256], album_sort[256];
    char original_date[16], release_type[128], disc_subtitle[256];
    char labels[256], catalogs[256];
    uint32_t disc_total;
    uint32_t disc_number, track_count;
    disc360_musicbrainz_track tracks[DISC360_MAX_TRACKS]; /* In TOC order. */
    const uint8_t* cover;
    uint32_t cover_bytes, cover_is_png;
} disc360_musicbrainz_metadata;

typedef struct disc360_cd_lookup_state {
    disc360_cd_lookup_status accuraterip, musicbrainz, gnudb;
    disc360_accuraterip_id accuraterip_id;
    uint32_t edition_count;
    char accuraterip_detail[72];
} disc360_cd_lookup_state;

typedef struct disc360_cd_lookup_evidence {
    char mcn[14]; /* Optional NUL-terminated UPC/EAN (leading zeros are ignored). */
    uint32_t isrc_track; /* Physical track number; zero if unavailable. */
    char isrc[13];
} disc360_cd_lookup_evidence;

/* Starts one asynchronous lookup from a copied, audio-only TOC. No drive
 * access. Serialize host calls; only one lookup may be open at a time.
 * Do not use concurrently with the legacy player's online lookup. */
disc360_result disc360_cd_lookup_open(const disc360_toc* toc, uint32_t services,
                                      disc360_cd_lookup** out);
/* GnuDB requires a real contact email, sent in the CDDB hello. */
disc360_result disc360_cd_lookup_open_with_contact(const disc360_toc* toc, uint32_t services,
                                                    const char* gnudb_email, disc360_cd_lookup** out);
/* Exact MusicBrainz lookup without an edition picker. Copies the evidence.
 * Conflicting identifiers reject a candidate; a candidate with missing
 * identifiers is not ruled out. If multiple editions otherwise match, the
 * sole remaining candidate must also match at least one identifier.
 * Optional GnuDB only reports agreement with an accepted result. */
disc360_result disc360_cd_lookup_open_identified(const disc360_toc* toc, uint32_t services,
    const disc360_cd_lookup_evidence* evidence, const char* gnudb_email, disc360_cd_lookup** out);
void disc360_cd_lookup_cancel(disc360_cd_lookup* lookup);
void disc360_cd_lookup_close(disc360_cd_lookup* lookup); /* Cancels and joins the worker. */
disc360_result disc360_cd_lookup_get_state(disc360_cd_lookup* lookup, disc360_cd_lookup_state* state);
disc360_result disc360_cd_lookup_get_edition(disc360_cd_lookup* lookup, uint32_t index,
                                             disc360_musicbrainz_edition* edition);
/* Cover-art lookup must be enabled. Queues the highlighted edition's front
 * thumbnail. Poll copy_cover: E_PENDING while loading, S_FALSE if missing
 * or no longer selected. Pass NULL with capacity zero to query byte size. */
disc360_result disc360_cd_lookup_request_cover(disc360_cd_lookup* lookup, uint32_t index);
disc360_result disc360_cd_lookup_copy_cover(disc360_cd_lookup* lookup, uint32_t index,
                                            void* data, uint32_t capacity, uint32_t* bytes);
/* Select a zero-based edition, or -1 to skip metadata. */
disc360_result disc360_cd_lookup_choose_edition(disc360_cd_lookup* lookup, int32_t index);
/* Borrowed result and cover bytes remain valid until close. NULL until found. */
const disc360_musicbrainz_metadata* disc360_cd_lookup_get_metadata(disc360_cd_lookup* lookup);
/* Compares host-supplied checksums in TOC order. S_FALSE means no database
 * record available. On S_OK, zero confidence means a track did not match. */
disc360_result disc360_cd_lookup_verify(disc360_cd_lookup* lookup, const disc360_accuraterip_crc* crc,
                                        uint32_t track_count, uint32_t* confidence);

/* Accumulate a chunk of offset-corrected 44.1 kHz, 16-bit stereo PCM
 * in little-endian order. Zero crc before the first chunk. Offsets and
 * lengths are in stereo frames relative to the full track. */
disc360_result disc360_accuraterip_add_pcm(disc360_accuraterip_crc* crc, const void* pcm,
                                           uint32_t frame_offset, uint32_t frames,
                                           uint32_t track_frames, int first_track, int last_track);

#ifdef __cplusplus
}
#endif
#endif
