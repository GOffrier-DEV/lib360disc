#pragma once

#include "XboxOpticalDrive.h"
#include <lib360disc/cd_lookup.h>

enum { CdRipPreparing = -1, CdRipVerifying = -2, CdRipCalibrating = -3 };

struct CdDriveInfo
{
    char vendor[9], model[17], revision[5];
};

void InstallCdOffsetTable();
void ProbeCdDrive(XboxOpticalDrive& stream, const XboxOpticalDrive::CdAudioProbe& disc, CdDriveInfo& drive);

struct AccurateRipLookup
{
    char* response;
    int size;
    char status[72];
};

using CdTrackMetadata = disc360_musicbrainz_track;

struct CdMetadata
{
    char album[256], artist[256], date[16], label[128], catalog[64];
    char releaseId[37], barcode[32], country[16], status[32], media[64], releaseGroupId[37];
    char packaging[64], language[16], script[16], disambiguation[256];
    char genre[128], metadataSource[16], cddbId[9];
    char album_artist_ids[256], album_artist_sort[256], album_sort[256];
    char original_date[16], release_type[128], disc_subtitle[256];
    char labels[256], catalogs[256];
    uint32_t disc_total;
    unsigned discNumber;
    BYTE* cover;
    unsigned coverSize;
    bool coverPng;
    CdTrackMetadata tracks[99];
};

struct CdEditionPicker
{
    HANDLE ready, decided;
    unsigned count;
    int selected;
    char labels[32][128];
};

struct CdCoverPreview
{
    CRITICAL_SECTION lock;
    HANDLE request, cancel;
    unsigned index;
    BYTE* data;
    unsigned size;
    bool pending;
};

disc360_cd_lookup_status LookupMusicBrainz(const XboxOpticalDrive::CdAudioProbe& disc, HANDLE stop,
                                           CdMetadata& metadata, CdEditionPicker& picker,
                                           bool useSavedEdition, bool fetchCover, char* releaseId,
                                           char (*editionIds)[37], CdCoverPreview* preview = NULL,
                                           const disc360_cd_lookup_evidence* evidence = NULL);
disc360_accuraterip_id IdentifyAccurateRip(const XboxOpticalDrive::CdAudioProbe& disc);
disc360_cd_lookup_status LookupGnudb(const XboxOpticalDrive::CdAudioProbe& disc, HANDLE stop,
                                      const char* email, CdMetadata& metadata, bool exactOnly = false);
void VerifyAccurateRip(const disc360_accuraterip_id& id, unsigned tracks,
                       const disc360_accuraterip_crc* crc, uint32_t* confidence,
                       const AccurateRipLookup& lookup);
void VerifyAccurateRipTrack(const disc360_accuraterip_id& id, unsigned tracks, unsigned index,
                            const disc360_accuraterip_crc& crc, uint32_t& v1, uint32_t& v2,
                            const AccurateRipLookup& lookup);
void LookupCdMetadata(const XboxOpticalDrive::CdAudioProbe& disc, HANDLE stop, CdMetadata& metadata,
                      CdEditionPicker& picker);
void LookupAccurateRip(const XboxOpticalDrive::CdAudioProbe& disc, HANDLE stop, AccurateRipLookup& lookup);
disc360_cd_lookup_status LookupAccurateRipResult(const XboxOpticalDrive::CdAudioProbe& disc,
                                                 HANDLE stop, AccurateRipLookup& lookup);
void LogCdDiagnostic(const char* message, HRESULT status = S_OK);
void SetCdDiagnosticSink(void (*sink)(const char*, HRESULT));
HRESULT RipCdTrack(XboxOpticalDrive& drive, const XboxOpticalDrive::CdAudioProbe& disc,
                   unsigned track, int offset, HANDLE stop, HANDLE cancel,
                   const char* path, disc360_accuraterip_crc& crc, unsigned framesCompleted,
                   unsigned discFrames, volatile LONG& progress, const CdMetadata& metadata,
                   bool flac = false, disc360_media_watch* watch = NULL, uint32_t generation = 0);
HRESULT RipFlacTrack(XboxOpticalDrive& drive, const XboxOpticalDrive::CdAudioProbe& disc,
                     unsigned track, int offset, HANDLE cancel, const char* path,
                     disc360_accuraterip_crc& crc, unsigned framesCompleted,
                     unsigned discFrames, volatile LONG& progress, const CdMetadata& metadata,
                     bool flac = true, disc360_media_watch* watch = NULL, uint32_t generation = 0);

HRESULT RipAudioCd(XboxOpticalDrive& stream, const XboxOpticalDrive::CdAudioProbe& disc,
                   HANDLE stop, HANDLE cancel, HANDLE lookupDone, const AccurateRipLookup& lookup,
                   const CdDriveInfo& driveInfo, HANDLE metadataDone, const CdMetadata& metadata,
                   volatile LONG& progress, char (&summary)[96]);
