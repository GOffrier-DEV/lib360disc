#ifndef DISC360_DRIVE_H
#define DISC360_DRIVE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DISC360_DRIVE_ABI_VERSION 1
#define DISC360_COOKED_SECTOR_BYTES 2048u
#define DISC360_CDDA_SECTOR_BYTES 2352u
#define DISC360_CDDA_MAX_SECTORS 55u
#define DISC360_MAX_TRACKS 99u

typedef struct disc360_drive disc360_drive;
typedef int32_t disc360_result; /* Xbox HRESULT: zero on success, negative on failure. */

typedef struct disc360_drive_info {
    char vendor[9];
    char product[17];
    char revision[5];
} disc360_drive_info;

typedef struct disc360_track {
    uint32_t number;
    uint32_t start_lba;
    uint32_t end_lba; /* Exclusive. */
    uint32_t is_data; /* 0 for audio, 1 for data. */
} disc360_track;

typedef struct disc360_toc {
    uint32_t count;
    disc360_track tracks[DISC360_MAX_TRACKS];
} disc360_toc;

/* Exclusive end of an audio track's sound. The TOC counts the gap between two
 * sessions (11400 sectors) to the last audio track of an enhanced CD; it can't
 * be read, and disc identifiers leave it out. */
static __inline uint32_t disc360_toc_audio_end(const disc360_toc* toc, uint32_t index)
{
    const disc360_track* track = &toc->tracks[index];
    return !track->is_data && index + 2 == toc->count && track[1].is_data &&
           track->end_lba - track->start_lba > 11400 ? track->end_lba - 11400 : track->end_lba;
}

/* Xbox 360 only, default C calling convention. Calls perform synchronous I/O.
 * Serialize operations on a handle, including close. Caller owns all buffers;
 * the library owns the returned handle until close. No background workers. */
disc360_result disc360_drive_open(disc360_drive** out);
void disc360_drive_close(disc360_drive* drive); /* NULL is allowed. */
/* A result of these calls as an error of Win32: ERROR_MEDIA_CHANGED when the disc has gone, ERROR_CRC when it can't
 * be read; anything else is returned as it is. */
disc360_result disc360_drive_error(disc360_result status);

/* Independent of any open handle; distinguishes absent media from I/O errors.
 * On success, *present is 0 or 1. This does not identify the disc format. */
disc360_result disc360_drive_media_present(uint32_t* present);

typedef struct disc360_media_watch disc360_media_watch;
typedef enum disc360_tray_state {
    DISC360_TRAY_UNKNOWN, DISC360_TRAY_OPEN, DISC360_TRAY_OPENING,
    DISC360_TRAY_CLOSING, DISC360_TRAY_CLOSED, DISC360_TRAY_SPINNING_UP
} disc360_tray_state;

/* Reads the physical tray state from the SMC. S_FALSE means unknown. */
disc360_result disc360_drive_get_tray_state(disc360_tray_state* out);

typedef struct disc360_media_state {
    uint32_t generation; /* Changes on a tray/media event or a presence transition. */
    uint32_t present; /* Valid when presence_result is S_OK. */
    disc360_result presence_result;
    uint32_t notification_count, last_notification; /* Raw Xbox content notification value. */
    uint32_t notifications_available;
    disc360_tray_state tray;
} disc360_media_state;

/* Poll regularly and reopen media when the generation changes. Notifications
 * are supplemented by periodic presence checks. A missed tray event with
 * no observed presence transition cannot be detected by presence alone. */
disc360_result disc360_media_watch_open(disc360_media_watch** out);
disc360_result disc360_media_watch_poll(disc360_media_watch* watch, disc360_media_state* out);
void disc360_media_watch_close(disc360_media_watch* watch);
disc360_result disc360_drive_get_info(disc360_drive* drive, disc360_drive_info* out);
/* Compiled drive/firmware table. S_FALSE means unknown and returns zero.
 * Offsets are in stereo PCM frames, positive for later source reads. */
disc360_result disc360_drive_cd_read_offset(const disc360_drive_info* info, int32_t* sample_offset);
/* Reads the MMC current profile. A profile of zero means none is reported. */
disc360_result disc360_drive_get_profile(disc360_drive* drive, uint32_t* profile);
/* Reads the drive's MSF TOC and converts track boundaries to logical blocks.
 * Some non-CD media do not provide a readable TOC. */
disc360_result disc360_drive_read_toc(disc360_drive* drive, disc360_toc* out);

/* Lead-in CD-TEXT, block zero, single-byte Latin-1/ASCII. Entry zero is the
 * album; the other entries are indexed by physical track. Empty fields
 * mean unavailable. Unsupported drives/discs may return S_FALSE. */
typedef struct disc360_cd_text {
    char titles[DISC360_MAX_TRACKS + 1][128];
    char performers[DISC360_MAX_TRACKS + 1][128];
} disc360_cd_text;
disc360_result disc360_drive_read_cd_text(disc360_drive* drive, disc360_cd_text* out);
/* Subchannel identifiers (NUL-terminated); absence is S_FALSE. */
disc360_result disc360_drive_read_cd_mcn(disc360_drive* drive, char out[14]);
disc360_result disc360_drive_read_cd_isrc(disc360_drive* drive, uint32_t track, char out[13]);

/* LBA is in drive logical sectors from the beginning of the disc. Capacity
 * is in bytes. On a short read a failure is returned with the valid byte
 * count in *bytes_read. Cooked reads accept any destination alignment. */
disc360_result disc360_drive_read_sectors(disc360_drive* drive, uint64_t lba,
    uint32_t sectors, void* data, uint32_t capacity, uint32_t* bytes_read);
/* Raw CDDA bytes are in disc byte order, not converted to host PCM. The
 * destination must be 16-byte aligned. */
disc360_result disc360_drive_read_cdda(disc360_drive* drive, uint32_t lba,
    uint32_t sectors, void* data, uint32_t capacity, uint32_t* bytes_read);

#ifdef __cplusplus
}
#endif
#endif
