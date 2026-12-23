#include "CdRip.h"
#include <lib360disc/cd_extract.h>
#include <stdlib.h>
#include <string.h>

struct disc360_cd_lookup
{
    XboxOpticalDrive::CdAudioProbe probe;
    uint32_t services;
    char gnudbEmail[128];
    bool identified;
    disc360_cd_lookup_evidence evidence;
    HANDLE stop, thread, accurateripReady;
    AccurateRipLookup accuraterip;
    CdEditionPicker picker;
    CdCoverPreview preview;
    char editionIds[DISC360_CD_MAX_EDITIONS][37];
    disc360_musicbrainz_edition_details details[DISC360_CD_MAX_EDITIONS];
    bool editionChosen;
    disc360_accuraterip_id id;
    disc360_cd_lookup_status accurateripStatus, musicbrainzStatus, gnudbStatus;
    CdMetadata source;
    disc360_musicbrainz_metadata metadata;
};

namespace
{
    volatile LONG activeLookup;

    bool ValidToc(const disc360_toc& toc)
    {
        if (!toc.count || toc.count > DISC360_MAX_TRACKS) return false;
        for (unsigned i = 0; i < toc.count; ++i)
        {
            const auto& track = toc.tracks[i];
            if (track.number != i + 1 || track.is_data || track.start_lba >= track.end_lba ||
                track.end_lba > UINT32_MAX - 150 ||
                (i && track.start_lba != toc.tracks[i - 1].end_lba)) return false;
        }
        return true;
    }

    bool Signaled(HANDLE handle)
    {
        return handle && WaitForSingleObject(handle, 0) == WAIT_OBJECT_0;
    }

#ifndef DISC360_NO_LEGACY_LOOKUP
    disc360_cd_lookup_status CorroborateGnudb(disc360_cd_lookup& job)
    {
        auto* tags = static_cast<CdMetadata*>(calloc(1, sizeof(CdMetadata)));
        if (!tags) return DISC360_CD_LOOKUP_UNAVAILABLE;
        auto status = LookupGnudb(job.probe, job.stop, job.gnudbEmail, *tags, true);
        if (status == DISC360_CD_LOOKUP_FOUND)
        {
            if (!*tags->artist || _stricmp(tags->artist, job.source.artist) ||
                _stricmp(tags->album, job.source.album)) status = DISC360_CD_LOOKUP_NOT_FOUND;
            for (unsigned i = 0; status == DISC360_CD_LOOKUP_FOUND && i < job.probe.audioTracks; ++i)
                if (!*tags->tracks[i].title || _stricmp(tags->tracks[i].title, job.source.tracks[i].title))
                    status = DISC360_CD_LOOKUP_NOT_FOUND;
        }
        free(tags);
        return status;
    }
#endif

    DWORD WINAPI RunLookup(void* context)
    {
        DISC360_THREAD("lookup");
        auto& job = *static_cast<disc360_cd_lookup*>(context);
        if (job.services & DISC360_LOOKUP_ACCURATERIP)
        {
            job.accurateripStatus = LookupAccurateRipResult(job.probe, job.stop, job.accuraterip);
            SetEvent(job.accurateripReady);
        }
        if (job.services & (DISC360_LOOKUP_MUSICBRAINZ | DISC360_LOOKUP_GNUDB))
        {
            auto& result = job.metadata;
            const auto& source = job.source;
            if (job.services & DISC360_LOOKUP_MUSICBRAINZ)
                job.musicbrainzStatus = LookupMusicBrainz(job.probe, job.stop, job.source, job.picker,
                    false, job.services, result.release_id, job.editionIds,
                    job.preview.request ? &job.preview : NULL, job.identified ? &job.evidence : NULL);
#ifndef DISC360_NO_LEGACY_LOOKUP
            if (job.services & DISC360_LOOKUP_GNUDB)
            {
                if (job.identified && job.musicbrainzStatus == DISC360_CD_LOOKUP_FOUND)
                    job.gnudbStatus = CorroborateGnudb(job);
                else if (!job.identified && job.musicbrainzStatus != DISC360_CD_LOOKUP_FOUND &&
                         job.musicbrainzStatus != DISC360_CD_LOOKUP_CANCELLED)
                    job.gnudbStatus = LookupGnudb(job.probe, job.stop, job.gnudbEmail, job.source);
            }
#endif
            if (job.musicbrainzStatus == DISC360_CD_LOOKUP_FOUND ||
                (!job.identified && job.gnudbStatus == DISC360_CD_LOOKUP_FOUND))
            {
                memcpy(result.album, source.album, sizeof(result.album));
                memcpy(result.artist, source.artist, sizeof(result.artist));
                memcpy(result.date, source.date, sizeof(result.date));
                memcpy(result.label, source.label, sizeof(result.label));
                memcpy(result.catalog, source.catalog, sizeof(result.catalog));
                memcpy(result.barcode, source.barcode, sizeof(result.barcode));
                memcpy(result.country, source.country, sizeof(result.country));
                memcpy(result.status, source.status, sizeof(result.status));
                memcpy(result.media, source.media, sizeof(result.media));
                memcpy(result.release_group_id, source.releaseGroupId, sizeof(result.release_group_id));
                memcpy(result.packaging, source.packaging, sizeof(result.packaging));
                memcpy(result.language, source.language, sizeof(result.language));
                memcpy(result.script, source.script, sizeof(result.script));
                memcpy(result.disambiguation, source.disambiguation, sizeof(result.disambiguation));
                memcpy(result.genre, source.genre, sizeof(result.genre));
                memcpy(result.metadata_source, source.metadataSource, sizeof(result.metadata_source));
                memcpy(result.cddb_id, source.cddbId, sizeof(result.cddb_id));
                result.incomplete = source.incomplete;
                memcpy(result.album_artist_ids, source.album_artist_ids, sizeof(result.album_artist_ids));
                memcpy(result.album_artist_sort, source.album_artist_sort, sizeof(result.album_artist_sort));
                memcpy(result.album_sort, source.album_sort, sizeof(result.album_sort));
                memcpy(result.original_date, source.original_date, sizeof(result.original_date));
                memcpy(result.release_type, source.release_type, sizeof(result.release_type));
                memcpy(result.disc_subtitle, source.disc_subtitle, sizeof(result.disc_subtitle));
                memcpy(result.labels, source.labels, sizeof(result.labels));
                memcpy(result.catalogs, source.catalogs, sizeof(result.catalogs));
                result.disc_total = source.disc_total;
                memcpy(result.tracks, source.tracks, sizeof(result.tracks));
                result.disc_number = source.discNumber;
                result.track_count = job.probe.audioTracks;
                result.cover = source.cover;
                result.cover_bytes = source.coverSize;
                result.cover_is_png = source.coverPng;
            }
        }
        return 0;
    }

    bool Choosing(const disc360_cd_lookup& job)
    {
        return !job.editionChosen && !Signaled(job.stop) && !Signaled(job.thread) &&
               Signaled(job.picker.ready);
    }
}

disc360_result disc360_cd_lookup_open(const disc360_toc* toc, uint32_t services,
                                      disc360_cd_lookup** out)
{
    return disc360_cd_lookup_open_with_contact(toc, services, NULL, out);
}

static disc360_result OpenLookup(const disc360_toc* toc, uint32_t services, const char* gnudb_email,
    const disc360_cd_lookup_evidence* evidence, disc360_cd_lookup** out)
{
    if (!out) return E_INVALIDARG;
    *out = NULL;
#ifdef DISC360_NO_LEGACY_LOOKUP
    const unsigned supported = DISC360_LOOKUP_ACCURATERIP | DISC360_LOOKUP_MUSICBRAINZ;
#else
    const unsigned supported = DISC360_LOOKUP_ACCURATERIP | DISC360_LOOKUP_MUSICBRAINZ | DISC360_LOOKUP_GNUDB;
#endif
    if (!toc || !ValidToc(*toc) || !(services & supported) ||
        (services & ~(supported | DISC360_LOOKUP_COVER_ART | DISC360_LOOKUP_KEEP | DISC360_LOOKUP_CTDB | DISC360_LOOKUP_NO_PEOPLE | DISC360_LOOKUP_SIMILAR)) ||
        ((services & (DISC360_LOOKUP_COVER_ART | DISC360_LOOKUP_CTDB)) && !(services & DISC360_LOOKUP_MUSICBRAINZ)) ||
        ((services & DISC360_LOOKUP_SIMILAR) && !(services & DISC360_LOOKUP_CTDB)))
        return E_INVALIDARG;
    if (evidence && (!(services & DISC360_LOOKUP_MUSICBRAINZ) || evidence->isrc_track > toc->count ||
        !memchr(evidence->mcn, '\0', sizeof(evidence->mcn)) ||
        !memchr(evidence->isrc, '\0', sizeof(evidence->isrc)))) return E_INVALIDARG;
    if (services & DISC360_LOOKUP_GNUDB)
    {
        const char allowed[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-";
        if (!gnudb_email || strlen(gnudb_email) >= 128) return E_INVALIDARG;
        const size_t local = strspn(gnudb_email, allowed);
        if (!local || gnudb_email[local] != '@') return E_INVALIDARG;
        const char* domain = gnudb_email + local + 1;
        if (!*domain || domain[strspn(domain, allowed)] || !strchr(domain, '.')) return E_INVALIDARG;
    }
    if (InterlockedCompareExchange(&activeLookup, 1, 0)) return HRESULT_FROM_WIN32(ERROR_BUSY);

    auto* job = static_cast<disc360_cd_lookup*>(calloc(1, sizeof(disc360_cd_lookup)));
    if (!job)
    {
        InterlockedExchange(&activeLookup, 0);
        return E_OUTOFMEMORY;
    }
    job->services = services;
    job->identified = evidence != NULL;
    if (evidence) job->evidence = *evidence;
    InitializeCriticalSection(&job->preview.lock);
    job->preview.index = UINT32_MAX;
    if (services & DISC360_LOOKUP_COVER_ART)
    {
        job->preview.request = CreateEvent(NULL, FALSE, FALSE, NULL);
        job->preview.cancel = CreateEvent(NULL, TRUE, FALSE, NULL);
        if (!job->preview.request || !job->preview.cancel)
        {
            disc360_cd_lookup_close(job);
            return E_FAIL;
        }
    }
    if (services & DISC360_LOOKUP_GNUDB)
        strcpy_s(job->gnudbEmail, sizeof(job->gnudbEmail), gnudb_email);
    job->probe.tocFirst = 1;
    job->probe.tocLast = job->probe.audioTracks = toc->count;
    for (unsigned i = 0; i < toc->count; ++i)
        job->probe.tracks[i] = {toc->tracks[i].start_lba, toc->tracks[i].end_lba, toc->tracks[i].number};
    job->id = IdentifyAccurateRip(job->probe);
    job->picker.details = job->details;
    job->picker.lock = &job->preview.lock;
    job->stop = CreateEvent(NULL, TRUE, FALSE, NULL);
    job->accurateripReady = CreateEvent(NULL, TRUE, FALSE, NULL);
    job->picker.ready = CreateEvent(NULL, TRUE, FALSE, NULL);
    job->picker.decided = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (job->stop && job->accurateripReady && job->picker.ready && job->picker.decided)
        job->thread = StartCdThread(RunLookup, job);
    if (!job->thread)
    {
        disc360_cd_lookup_close(job);
        return E_FAIL;
    }
    *out = job;
    return S_OK;
}

disc360_result disc360_cd_lookup_open_with_contact(const disc360_toc* toc, uint32_t services,
                                                    const char* gnudb_email, disc360_cd_lookup** out)
{
    return OpenLookup(toc, services, gnudb_email, NULL, out);
}

disc360_result disc360_cd_lookup_open_identified(const disc360_toc* toc, uint32_t services,
    const disc360_cd_lookup_evidence* evidence, const char* gnudb_email, disc360_cd_lookup** out)
{
    if (!evidence)
    {
        if (out) *out = NULL;
        return E_INVALIDARG;
    }
    return OpenLookup(toc, services, gnudb_email, evidence, out);
}

void disc360_cd_lookup_cancel(disc360_cd_lookup* job)
{
    if (!job) return;
    if (job->stop) SetEvent(job->stop);
    EnterCriticalSection(&job->preview.lock);
    if (job->preview.cancel) SetEvent(job->preview.cancel);
    LeaveCriticalSection(&job->preview.lock);
}

void disc360_cd_lookup_close(disc360_cd_lookup* job)
{
    if (!job) return;
    disc360_cd_lookup_cancel(job);
    if (job->thread)
    {
        WaitForSingleObject(job->thread, INFINITE);
        CloseHandle(job->thread);
    }
    if (job->stop) CloseHandle(job->stop);
    if (job->accurateripReady) CloseHandle(job->accurateripReady);
    if (job->picker.ready) CloseHandle(job->picker.ready);
    if (job->picker.decided) CloseHandle(job->picker.decided);
    if (job->preview.request) CloseHandle(job->preview.request);
    if (job->preview.cancel) CloseHandle(job->preview.cancel);
    free(job->preview.data);
    DeleteCriticalSection(&job->preview.lock);
    free(job->accuraterip.response);
    free(job->source.cover);
    free(job);
    InterlockedExchange(&activeLookup, 0);
}

disc360_result disc360_cd_fetch_cover(const char* release_id, uint32_t pixels, void* cancel_event,
                                      uint8_t** data, uint32_t* bytes)
{
    if (!release_id || !cancel_event || !data || !bytes) return E_INVALIDARG;
    unsigned size = 0;
    const HRESULT result = FetchCdCover(release_id, pixels, cancel_event, *data, size);
    *bytes = size;
    return result;
}

void disc360_cd_free_cover(uint8_t* data)
{
    free(data);
}

disc360_result disc360_cd_lookup_forget(void)
{
    if (InterlockedCompareExchange(&activeLookup, 1, 0)) return HRESULT_FROM_WIN32(ERROR_BUSY);
    ForgetMusicBrainz();
    InterlockedExchange(&activeLookup, 0);
    return S_OK;
}

disc360_result disc360_cd_lookup_get_state(disc360_cd_lookup* job, disc360_cd_lookup_state* state)
{
    if (!job || !state) return E_INVALIDARG;
    *state = {};
    state->accuraterip_id = job->id;
    state->clock_wrong = CdClockIsWrong();
    if (job->services & DISC360_LOOKUP_ACCURATERIP)
    {
        state->accuraterip = DISC360_CD_LOOKUP_PENDING;
        if (Signaled(job->accurateripReady))
        {
            state->accuraterip = job->accurateripStatus;
            strcpy_s(state->accuraterip_detail, sizeof(state->accuraterip_detail), job->accuraterip.status);
        }
    }
    if (job->services & DISC360_LOOKUP_MUSICBRAINZ)
    {
        if (Signaled(job->thread)) state->musicbrainz = job->musicbrainzStatus;
        else state->musicbrainz = Choosing(*job) ? DISC360_CD_LOOKUP_CHOOSE_EDITION : DISC360_CD_LOOKUP_PENDING;
        if (Signaled(job->picker.ready))
        {
            EnterCriticalSection(&job->preview.lock);
            state->edition_count = job->picker.count;
            LeaveCriticalSection(&job->preview.lock);
        }
    }
    if (job->services & DISC360_LOOKUP_GNUDB)
        state->gnudb = Signaled(job->thread) ? job->gnudbStatus : DISC360_CD_LOOKUP_PENDING;
    return S_OK;
}

disc360_result disc360_cd_lookup_get_edition(disc360_cd_lookup* job, uint32_t index,
                                             disc360_musicbrainz_edition* edition)
{
    if (!job || !edition) return E_INVALIDARG;
    if (!Choosing(*job)) return S_FALSE;
    EnterCriticalSection(&job->preview.lock);
    const bool valid = index < job->picker.count;
    if (valid)
    {
        strcpy_s(edition->release_id, sizeof(edition->release_id), job->editionIds[index]);
        strcpy_s(edition->label, sizeof(edition->label), job->picker.labels[index]);
    }
    LeaveCriticalSection(&job->preview.lock);
    return valid ? S_OK : E_INVALIDARG;
}

disc360_result disc360_cd_lookup_get_edition_details(disc360_cd_lookup* job, uint32_t index,
                                                     disc360_musicbrainz_edition_details* details)
{
    if (!job || !details) return E_INVALIDARG;
    if (!Signaled(job->picker.ready)) return S_FALSE;
    EnterCriticalSection(&job->preview.lock);
    const bool valid = index < job->picker.count;
    if (valid) *details = job->details[index];
    LeaveCriticalSection(&job->preview.lock);
    return valid ? S_OK : E_INVALIDARG;
}

disc360_result disc360_cd_lookup_request_cover(disc360_cd_lookup* job, uint32_t index)
{
    if (!job) return E_INVALIDARG;
    if (!Choosing(*job) || !job->preview.request) return S_FALSE;
    if (index >= job->picker.count) return E_INVALIDARG;
    auto& preview = job->preview;
    EnterCriticalSection(&preview.lock);
    if (preview.index != index)
    {
        SetEvent(preview.cancel);
        free(preview.data);
        preview.data = NULL;
        preview.size = 0;
        preview.index = index;
        preview.pending = true;
        SetEvent(preview.request);
    }
    LeaveCriticalSection(&preview.lock);
    return S_OK;
}

disc360_result disc360_cd_lookup_copy_cover(disc360_cd_lookup* job, uint32_t index,
                                            void* data, uint32_t capacity, uint32_t* bytes)
{
    if (!job || !bytes || (!data && capacity)) return E_INVALIDARG;
    *bytes = 0;
    if (!Choosing(*job)) return S_FALSE;
    auto& preview = job->preview;
    EnterCriticalSection(&preview.lock);
    HRESULT result = S_FALSE;
    if (preview.index == index)
    {
        if (preview.pending) result = E_PENDING;
        else if (preview.size)
        {
            *bytes = preview.size;
            result = S_OK;
            if (data && capacity >= preview.size) memcpy(data, preview.data, preview.size);
            else if (data) result = HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
        }
    }
    LeaveCriticalSection(&preview.lock);
    return result;
}

disc360_result disc360_cd_lookup_choose_edition(disc360_cd_lookup* job, int32_t index)
{
    if (!job || index < -1) return E_INVALIDARG;
    if (!Choosing(*job)) return S_FALSE;
    if (index >= 0 && unsigned(index) >= job->picker.count) return E_INVALIDARG;
    job->picker.selected = index;
    if (!SetEvent(job->picker.decided)) return E_FAIL;
    EnterCriticalSection(&job->preview.lock);
    if (job->preview.cancel) SetEvent(job->preview.cancel);
    job->preview.pending = false;
    LeaveCriticalSection(&job->preview.lock);
    job->editionChosen = true;
    return S_OK;
}

const disc360_musicbrainz_metadata* disc360_cd_lookup_get_metadata(disc360_cd_lookup* job)
{
    return job && Signaled(job->thread) && (job->musicbrainzStatus == DISC360_CD_LOOKUP_FOUND ||
                                          job->gnudbStatus == DISC360_CD_LOOKUP_FOUND)
        ? &job->metadata : NULL;
}

disc360_result disc360_cd_lookup_verify(disc360_cd_lookup* job, const disc360_accuraterip_crc* crc,
                                        uint32_t track_count, uint32_t* confidence)
{
    if (!job || !crc || !confidence || track_count != job->probe.audioTracks) return E_INVALIDARG;
    for (unsigned i = 0; i < track_count; ++i) confidence[i] = 0;
    if (!Signaled(job->accurateripReady) || job->accurateripStatus != DISC360_CD_LOOKUP_FOUND)
        return S_FALSE;
    VerifyAccurateRip(job->id, track_count, crc, confidence, job->accuraterip);
    return S_OK;
}

disc360_result disc360_cd_extract_verify_track(const disc360_cd_extract_track_report* report,
    disc360_cd_lookup* lookup, disc360_cd_extract_verification* verification)
{
    if (!report || !verification) return E_INVALIDARG;
    *verification = {DISC360_CD_LOOKUP_DISABLED, 0, 0};
    if (!lookup) return S_OK;
    if (!report->accuraterip_eligible)
    {
        verification->database = DISC360_CD_LOOKUP_UNAVAILABLE;
        return S_OK;
    }
    const auto& id = report->accuraterip_id;
    if (id.first != lookup->id.first || id.second != lookup->id.second || id.cddb != lookup->id.cddb ||
        report->audio_index >= lookup->probe.audioTracks)
        return E_INVALIDARG;
    disc360_cd_lookup_state state;
    const auto result = disc360_cd_lookup_get_state(lookup, &state);
    if (result != S_OK) return result;
    verification->database = state.accuraterip;
    if (state.accuraterip == DISC360_CD_LOOKUP_FOUND)
        VerifyAccurateRipTrack(id, lookup->probe.audioTracks, report->audio_index, report->crc,
                              verification->confidence_v1, verification->confidence_v2, lookup->accuraterip);
    return S_OK;
}
