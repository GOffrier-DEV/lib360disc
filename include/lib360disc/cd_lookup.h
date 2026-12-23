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
    DISC360_LOOKUP_KEEP = 16, /* Keep the databases' answers: the same disc isn't asked for again. */
    DISC360_LOOKUP_CTDB = 32, /* With MUSICBRAINZ: CUETools' database lists MusicBrainz' releases first and
                               * stands in when MusicBrainz is busy. The list may grow at its end while the
                               * host shows it, and entries may get more details. Of a disc that neither knows it offers similar
                               * ones ("similar disc" in disambiguation): CHOOSE_EDITION even for a single one. */
    DISC360_LOOKUP_NO_PEOPLE = 64, /* With MUSICBRAINZ: leaves out the second request, for composers, performers and
                                    * so on, and sets incomplete. With KEEP a later lookup asks for these only. */
    DISC360_LOOKUP_SIMILAR = 128, /* With CTDB: lists the similar discs also when MusicBrainz knows this one. For a lookup that is to
                                   * choose one of them again: MusicBrainz may have been busy when they were offered. */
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

/* What tells editions of one disc apart. Empty where MusicBrainz has nothing. */
typedef struct disc360_musicbrainz_edition_details {
    char release_id[37], title[256], artist[256], date[16], country[16];
    char label[128], catalog[64], barcode[32], media[64], disambiguation[256];
} disc360_musicbrainz_edition_details;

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
    uint32_t incomplete; /* MusicBrainz was too busy for all of it: another lookup may have more. */
} disc360_musicbrainz_metadata;

typedef struct disc360_cd_lookup_state {
    disc360_cd_lookup_status accuraterip, musicbrainz, gnudb;
    disc360_accuraterip_id accuraterip_id;
    uint32_t edition_count;
    char accuraterip_detail[72];
    uint32_t clock_wrong; /* The last server's certificate is not valid at the console's date: with UNAVAILABLE most
                           * likely the clock is wrong, not the network. */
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
/* From the first CHOOSE_EDITION until close, also after the choice. */
disc360_result disc360_cd_lookup_get_edition_details(disc360_cd_lookup* lookup, uint32_t index,
                                                     disc360_musicbrainz_edition_details* details);
/* Cover-art lookup must be enabled. Queues the highlighted edition's front
 * thumbnail. Poll copy_cover: E_PENDING while loading, S_FALSE if missing
 * or no longer selected. Pass NULL with capacity zero to query byte size. */
disc360_result disc360_cd_lookup_request_cover(disc360_cd_lookup* lookup, uint32_t index);
disc360_result disc360_cd_lookup_copy_cover(disc360_cd_lookup* lookup, uint32_t index,
                                            void* data, uint32_t capacity, uint32_t* bytes);
/* Blocking, for a thread of the host: the front cover of a release, 250, 500 or 1200 pixels wide at most, zero
 * for the original. Independent of an open lookup. S_FALSE without a cover, E_ABORT when the event
 * was set, E_FAIL when the server could not be asked: another try may work. Free the data with disc360_cd_free_cover(). */
disc360_result disc360_cd_fetch_cover(const char* release_id, uint32_t pixels, void* cancel_event,
                                      uint8_t** data, uint32_t* bytes);
void disc360_cd_free_cover(uint8_t* data);
/* Frees what DISC360_LOOKUP_KEEP has kept. ERROR_BUSY while a lookup is open. */
disc360_result disc360_cd_lookup_forget(void);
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
