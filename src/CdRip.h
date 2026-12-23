#pragma once

#include "XboxOpticalDrive.h"
#include <lib360disc/cd_extract.h>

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
    bool incomplete;                        // MusicBrainz was asked for more and had no time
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

// Names the program to the online databases.
#ifndef DISC360_USER_AGENT
#define DISC360_USER_AGENT "360DVD/1.6.1 (https://github.com/GOffrier-DEV/360DVD)"
#endif

struct CdEditionPicker
{
    HANDLE ready, decided;
    unsigned count;
    int selected;
    char labels[32][128];
    disc360_musicbrainz_edition_details* details; // As many as labels, or NULL
    CRITICAL_SECTION* lock; // Around the list when a host reads it while it grows, or NULL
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
                                           bool useSavedEdition, unsigned services, char* releaseId,
                                           char (*editionIds)[37], CdCoverPreview* preview = NULL,
                                           const disc360_cd_lookup_evidence* evidence = NULL);
void ForgetMusicBrainz();
int CdClockIsWrong();
HRESULT FetchCdCover(const char* releaseId, unsigned pixels, HANDLE cancel, BYTE*& data, unsigned& size);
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
#ifdef DISC360_NO_CD_LOG
#define LogCdDiagnostic(...) ((void)0)
#else
void LogCdDiagnostic(const char* message, HRESULT status = S_OK);
#endif
void SetCdDiagnosticSink(void (*sink)(const char*, HRESULT));
struct CdRipOptions
{
    disc360_cd_extract_format format;
    unsigned opusBitrate;                   // Zero: 192 kbit/s
    unsigned encodeProcessor;               // Hardware thread, zero: the system's choice
    unsigned opusProcessors;                // Bit n: an Opus encoder on hardware thread n. Zero: one on encodeProcessor
    const char* partial;                    // Name while it is written, NULL: path.part. With a finisher also this and a 2
};

// The first thing in every thread here. For a host that names or measures its threads: DISC360_THREAD(name) can declare an object.
#ifndef DISC360_THREAD
#define DISC360_THREAD(name) ((void)0)
#endif

// Processor zero leaves the choice to the system. All of the stack is memory from the start: the deepest ways are 20 KB (FLAC)
// and, with the system's network under them, 40 KB (TLS).
HANDLE StartCdThread(DWORD (WINAPI* function)(void*), void* context, unsigned processor = 0, unsigned stack = 64 * 1024);

// Finishes a track that has been read (encoding, tags, the name of the file) while the drive reads the next one.
class CdTrackFinisher
{
public:
    explicit CdTrackFinisher(volatile LONG& completed) : m_completed(completed), m_next(NULL), m_done(NULL), m_thread(NULL), m_work(NULL), m_status(S_OK), m_second(false) {}
    ~CdTrackFinisher() { Wait(); }
    void Next(volatile LONG* status) { m_next = status; }       // Of the track taken next: 2 when it is complete
    HRESULT Take(void* track, unsigned processor);      // Waits for the one before; its error, if it had one
    HRESULT Wait();
    bool Failed() const { return m_status != S_OK; }
    bool Second() const { return m_second; }            // The next track takes the second temporary name

private:
    static DWORD WINAPI Run(void* context);
    volatile LONG& m_completed;
    volatile LONG* m_next;
    volatile LONG* m_done;
    HANDLE m_thread;
    void* m_work;
    volatile HRESULT m_status;
    bool m_second;
};

// Asked between two requests, and after an error of the drive with failed: S_OK while the disc that is being ripped is
// still there, S_FALSE when cancelled meanwhile.
struct CdDiscWatch
{
    HRESULT (*check)(void* context, bool failed);
    void* context;
};

HRESULT RipCdTrack(XboxOpticalDrive& drive, const XboxOpticalDrive::CdAudioProbe& disc,
                   unsigned track, int offset, HANDLE stop, HANDLE cancel,
                   const char* path, disc360_accuraterip_crc& crc, unsigned framesCompleted,
                   unsigned discFrames, volatile LONG& progress, const CdMetadata& metadata,
                   const CdRipOptions& options = CdRipOptions{DISC360_EXTRACT_WAV, 0, 0, 0, NULL},
                   const CdDiscWatch* watch = NULL,
                   CdTrackFinisher* finisher = NULL, bool* unreadable = NULL);      // unreadable: only this track's failure

HRESULT RipAudioCd(XboxOpticalDrive& stream, const XboxOpticalDrive::CdAudioProbe& disc,
                   HANDLE stop, HANDLE cancel, HANDLE lookupDone, const AccurateRipLookup& lookup,
                   const CdDriveInfo& driveInfo, HANDLE metadataDone, const CdMetadata& metadata,
                   volatile LONG& progress, char (&summary)[96]);
