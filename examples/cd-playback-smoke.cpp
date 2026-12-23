#include <lib360disc/cd_osd.h>
#include <lib360disc/cd_lookup.h>
#include <lib360disc/cd_extract.h>
#include <lib360disc/xam.h>
#include <d3dx9.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

// Shared diagnostic sink used by the CD lookup and extraction archives.
void SetCdDiagnosticSink(void (*sink)(const char*, HRESULT));
static FILE* diagnosticLog;

static void LogCdWorker(const char* message, HRESULT status)
{
    fprintf(diagnosticLog, "%s (0x%08X)\n", message, unsigned(status));
    fflush(diagnosticLog);
    OutputDebugStringA(message);
    OutputDebugStringA("\n");
}

static void LogEjectPatch(void* context, const char* message, int32_t status)
{
    if (context) fprintf(static_cast<FILE*>(context), "%s (0x%08X)\n", message, unsigned(status));
    OutputDebugStringA(message);
    OutputDebugStringA("\n");
}

static int32_t DriveOffset(FILE* log)
{
    disc360_drive* drive = NULL;
    disc360_drive_info info = {};
    HRESULT status = disc360_drive_open(&drive);
    if (status == S_OK) status = disc360_drive_get_info(drive, &info);
    disc360_drive_close(drive);
    if (status == S_OK)
    {
        int32_t offset;
        if (disc360_drive_cd_read_offset(&info, &offset) == S_OK)
        {
            if (log) fprintf(log, "Drive offset: %s / %s / %s = %+d\n",
                             info.vendor, info.product, info.revision, offset);
            return offset;
        }
        if (log) fprintf(log, "Drive offset: no entry for %s / %s / %s; using 0\n",
                         info.vendor, info.product, info.revision);
    }
    else if (log) fprintf(log, "Drive inquiry failed: 0x%08X; using offset 0\n", unsigned(status));
    return 0;
}

static uint32_t AdjacentTrack(const disc360_toc& toc, uint32_t current, bool forward)
{
    uint32_t target = current;
    for (unsigned i = 0; i < toc.count; ++i)
    {
        const auto& track = toc.tracks[i];
        if (track.is_data || track.start_lba >= track.end_lba) continue;
        if (forward && track.number > current) return track.number;
        if (!forward && track.number < current) target = track.number;
    }
    return target;
}

struct LookupDemo
{
    disc360_cd_lookup* job = NULL;
    disc360_cd_lookup_state previous = {};
    unsigned edition = 0;
    DWORD showUntil = 0;
    bool ripRequested = false;

    void Close(disc360_cd_osd* osd)
    {
        disc360_cd_lookup_close(job);
        job = NULL;
        previous = {};
        edition = 0;
        showUntil = 0;
        ripRequested = false;
        disc360_cd_osd_set_message(osd, NULL);
    }

    bool Update(const disc360_toc& toc, WORD pressed, DWORD now, disc360_cd_osd* osd, FILE* log)
    {
        if (pressed & (XINPUT_GAMEPAD_BACK | XINPUT_GAMEPAD_Y))
        {
            const bool rip = (pressed & XINPUT_GAMEPAD_Y) != 0;
            if (job && (previous.accuraterip == DISC360_CD_LOOKUP_PENDING ||
                        previous.musicbrainz == DISC360_CD_LOOKUP_PENDING ||
                        previous.gnudb == DISC360_CD_LOOKUP_PENDING ||
                        previous.musicbrainz == DISC360_CD_LOOKUP_CHOOSE_EDITION))
                ripRequested |= rip;
            else if (rip && disc360_cd_lookup_get_metadata(job))
                ripRequested = true;
            else
            {
                Close(osd);
                ripRequested = rip;
                char email[128] = {};
                if (FILE* config = fopen("game:\\gnudb-email.txt", "r"))
                {
                    if (fgets(email, sizeof(email), config)) email[strcspn(email, "\r\n")] = '\0';
                    fclose(config);
                }
                const unsigned services = DISC360_LOOKUP_ACCURATERIP | DISC360_LOOKUP_MUSICBRAINZ |
                                          DISC360_LOOKUP_COVER_ART;
                HRESULT opened = disc360_cd_lookup_open_with_contact(&toc,
                    services | (*email ? unsigned(DISC360_LOOKUP_GNUDB) : 0u), email, &job);
                if (opened == E_INVALIDARG && *email)
                {
                    if (log) fputs("GnuDB contact or TOC rejected; retrying without GnuDB\n", log);
                    opened = disc360_cd_lookup_open(&toc, services, &job);
                }
                if (log)
                {
                    fprintf(log, "Online lookup: 0x%08X\n", unsigned(opened));
                    fflush(log);
                }
                disc360_cd_osd_set_message(osd, job ? "Looking up CD | B: Cancel" :
                                                    "Lookup requires a supported audio CD");
                if (!job) showUntil = now + 5000;
            }
        }
        if (showUntil && LONG(now - showUntil) >= 0)
        {
            showUntil = 0;
            disc360_cd_osd_set_message(osd, NULL);
        }
        if (!job) return false;

        disc360_cd_lookup_state state;
        disc360_cd_lookup_get_state(job, &state);
        if (log && state.accuraterip != previous.accuraterip)
        {
            const auto& id = state.accuraterip_id;
            fprintf(log, "AccurateRip %08x-%08x-%08x: %s\n", id.first, id.second, id.cddb,
                    *state.accuraterip_detail ? state.accuraterip_detail : "pending");
            fflush(log);
        }
        if (log && (state.musicbrainz != previous.musicbrainz || state.gnudb != previous.gnudb))
        {
            fprintf(log, "MusicBrainz status: %u, GnuDB status: %u\n",
                    unsigned(state.musicbrainz), unsigned(state.gnudb));
            for (unsigned i = 0; i < state.edition_count; ++i)
            {
                disc360_musicbrainz_edition choice;
                if (disc360_cd_lookup_get_edition(job, i, &choice) == S_OK)
                    fprintf(log, "Edition %u: %s [%s]\n", i + 1, choice.label, choice.release_id);
            }
            if (const auto* metadata = disc360_cd_lookup_get_metadata(job))
            {
                fprintf(log, "%s - %s (%s), disc %u [%s]\n", metadata->artist, metadata->album,
                        metadata->date, metadata->disc_number, metadata->release_id);
                for (unsigned i = 0; i < metadata->track_count; ++i)
                    fprintf(log, "%02u. %s - %s [%s]\n", i + 1, metadata->tracks[i].artist,
                            metadata->tracks[i].title, metadata->tracks[i].isrc);
            }
            fflush(log);
        }

        const bool choosing = state.musicbrainz == DISC360_CD_LOOKUP_CHOOSE_EDITION;
        const bool pending = state.accuraterip == DISC360_CD_LOOKUP_PENDING ||
                             state.musicbrainz == DISC360_CD_LOOKUP_PENDING ||
                             state.gnudb == DISC360_CD_LOOKUP_PENDING;
        if (choosing)
        {
            if (pressed & XINPUT_GAMEPAD_DPAD_LEFT)
                edition = (edition + state.edition_count - 1) % state.edition_count;
            if (pressed & XINPUT_GAMEPAD_DPAD_RIGHT)
                edition = (edition + 1) % state.edition_count;
            disc360_musicbrainz_edition entry;
            if (disc360_cd_lookup_get_edition(job, edition, &entry) == S_OK)
            {
                char label[180];
                sprintf_s(label, sizeof(label), "A: Select %u/%u | %s", edition + 1,
                          state.edition_count, entry.label);
                disc360_cd_osd_set_message(osd, label);
            }
            if (pressed & XINPUT_GAMEPAD_B) disc360_cd_lookup_choose_edition(job, -1);
            else if (pressed & XINPUT_GAMEPAD_A) disc360_cd_lookup_choose_edition(job, edition);
        }
        else if (pending)
        {
            disc360_cd_osd_set_message(osd, "Looking up CD | B: Cancel");
            if (pressed & XINPUT_GAMEPAD_B)
            {
                ripRequested = false;
                disc360_cd_lookup_cancel(job);
            }
        }
        else if (state.musicbrainz != previous.musicbrainz || state.accuraterip != previous.accuraterip ||
                 state.gnudb != previous.gnudb)
        {
            const auto* metadata = disc360_cd_lookup_get_metadata(job);
            disc360_cd_osd_set_message(osd, metadata ? metadata->album : state.accuraterip_detail);
            showUntil = now + 8000;
        }
        previous = state;
        return choosing;
    }
};

class CoverPreview
{
public:
    ~CoverPreview()
    {
        Reset();
        if (declaration) declaration->Release();
        if (vs) vs->Release();
        if (ps) ps->Release();
    }

    void Reset()
    {
        if (image) image->Release();
        image = NULL;
        edition = UINT32_MAX;
        pending = false;
    }

    void Update(IDirect3DDevice9* device, disc360_cd_lookup* job, unsigned selected)
    {
        if (selected != edition)
        {
            Reset();
            edition = selected;
            pending = disc360_cd_lookup_request_cover(job, selected) == S_OK;
        }
        if (!pending) return;
        uint32_t bytes = 0;
        const HRESULT result = disc360_cd_lookup_copy_cover(job, selected, NULL, 0, &bytes);
        if (result == E_PENDING) return;
        pending = false;
        if (result != S_OK || !bytes) return;
        void* data = malloc(bytes);
        if (!data) return;
        uint32_t copied = 0;
        if (disc360_cd_lookup_copy_cover(job, selected, data, bytes, &copied) == S_OK)
            D3DXCreateTextureFromFileInMemory(device, data, copied, &image);
        free(data);
    }

    void Draw(IDirect3DDevice9* device, unsigned width, unsigned height)
    {
        if (!image) return;
        if (!attempted)
        {
            attempted = true;
            ready = SUCCEEDED(Open(device));
        }
        if (!ready || FAILED(device->BeginScene())) return;
        D3DSURFACE_DESC size;
        if (SUCCEEDED(image->GetLevelDesc(0, &size)) && size.Width && size.Height)
        {
            const float aspect = float(size.Width) / size.Height;
            const float box = height * 0.59f;
            const float x = box * (aspect < 1.f ? aspect : 1.f) / width;
            const float y = box * (aspect > 1.f ? 1.f / aspect : 1.f) / height;
            const float center = 0.19f;
            const float quad[][6] = {
                {-x, center + y, 0, 1, 0, 0}, {x, center + y, 0, 1, 1, 0},
                {-x, center - y, 0, 1, 0, 1}, {x, center - y, 0, 1, 1, 1}
            };
            device->SetRenderState(D3DRS_ZENABLE, FALSE);
            device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
            device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
            device->SetVertexDeclaration(declaration);
            device->SetVertexShader(vs);
            device->SetPixelShader(ps);
            device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
            device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
            device->SetTexture(0, image);
            device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(quad[0]));
            device->SetTexture(0, NULL);
        }
        device->EndScene();
    }

private:
    HRESULT Open(IDirect3DDevice9* device)
    {
        const char vertex[] =
            "void main(float4 pos:POSITION0,float2 uv:TEXCOORD0,"
            "out float4 p:POSITION0,out float2 t:TEXCOORD0){p=pos;t=uv;}";
        const char pixel[] =
            "sampler2D art:register(s0);float4 main(float2 uv:TEXCOORD0):COLOR0{return tex2D(art,uv);}";
        ID3DXBuffer* code = NULL;
        HRESULT result = D3DXCompileShader(vertex, sizeof(vertex) - 1, NULL, NULL,
                                           "main", "vs_3_0", 0, &code, NULL, NULL);
        if (FAILED(result)) return result;
        result = device->CreateVertexShader(static_cast<const DWORD*>(code->GetBufferPointer()), &vs);
        code->Release();
        if (FAILED(result)) return result;
        result = D3DXCompileShader(pixel, sizeof(pixel) - 1, NULL, NULL,
                                   "main", "ps_3_0", 0, &code, NULL, NULL);
        if (FAILED(result)) return result;
        result = device->CreatePixelShader(static_cast<const DWORD*>(code->GetBufferPointer()), &ps);
        code->Release();
        if (FAILED(result)) return result;
        const D3DVERTEXELEMENT9 elements[] = {
            {0, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0},
            {0, 16, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0},
            D3DDECL_END()
        };
        return device->CreateVertexDeclaration(elements, &declaration);
    }

    IDirect3DTexture9* image = NULL;
    IDirect3DVertexDeclaration9* declaration = NULL;
    IDirect3DVertexShader9* vs = NULL;
    IDirect3DPixelShader9* ps = NULL;
    unsigned edition = UINT32_MAX;
    bool pending = false, attempted = false, ready = false;
};

int main()
{
    D3DPRESENT_PARAMETERS present = {};
    present.BackBufferWidth = 1280;
    present.BackBufferHeight = 720;
    present.BackBufferFormat = D3DFMT_A8R8G8B8;
    present.BackBufferCount = 1;
    present.SwapEffect = D3DSWAPEFFECT_DISCARD;
    present.PresentationInterval = D3DPRESENT_INTERVAL_ONE;
    auto* d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (!d3d) return 1;
    IDirect3DDevice9* device = NULL;
    const HRESULT created = d3d->CreateDevice(0, D3DDEVTYPE_HAL, NULL, 0, &present, &device);
    d3d->Release();
    if (FAILED(created)) return 1;

    FILE* log = fopen("game:\\cd-playback-smoke.txt", "w");
    if (log)
    {
        diagnosticLog = log;
        SetCdDiagnosticSink(LogCdWorker);
    }
    disc360_xam_install_eject_patch(LogEjectPatch, log);
    if (log) fflush(log);
    disc360_cd_osd* osd = NULL;
    const HRESULT osdStatus = disc360_cd_osd_open(device, &present, &osd);
    if (log) fprintf(log, "Stock CD panel: 0x%08X\n", unsigned(osdStatus));
    disc360_cdda* player = NULL;
    disc360_toc toc = {};
    disc360_cdda_state state = {}, previous = {};
    WORD buttons = 0;
    DWORD last = GetTickCount();
    bool reopen = true;
    DWORD reopenAfter = 0;
    disc360_media_watch* watch = NULL;
    disc360_media_state media = {};
    disc360_media_watch_open(&watch);
    disc360_media_watch_poll(watch, &media);
    LookupDemo lookup;
    CoverPreview cover;
    disc360_cd_extract* extraction = NULL;
    bool showExtraction = false;
    LONG lastExtractionProgress = -1;
    for (;;)
    {
        XINPUT_STATE input = {};
        XInputGetState(0, &input);
        const WORD pressed = input.Gamepad.wButtons & ~buttons;
        buttons = input.Gamepad.wButtons;
        const DWORD now = GetTickCount();
        disc360_media_state nextMedia;
        // The CD worker checks the physical tray while streaming. Don't
        // reopen the optical device or restart playback on XAM notices.
        if (!player && !extraction && disc360_media_watch_poll(watch, &nextMedia) == S_OK)
        {
            if (nextMedia.generation != media.generation)
            {
                reopenAfter = now + 500;
            }
            else if (!player && !extraction && media.tray == DISC360_TRAY_SPINNING_UP &&
                     nextMedia.tray == DISC360_TRAY_CLOSED)
                reopenAfter = now + 500;
            media = nextMedia;
        }
        if (reopenAfter && LONG(now - reopenAfter) >= 0)
        {
            reopen = true;
            reopenAfter = 0;
        }
        if (!extraction && (reopen || (pressed & XINPUT_GAMEPAD_RIGHT_THUMB)))
        {
            reopen = false;
            showExtraction = false;
            lookup.Close(osd);
            disc360_cdda_close(player);
            const HRESULT opened = disc360_cdda_open(0, &player);
            if (player) disc360_cdda_get_toc(player, &toc);
            state = previous = {};
            if (log)
            {
                fprintf(log, "CD open: 0x%08X\n", unsigned(opened));
                fflush(log);
            }
        }

        const double elapsed = (now - last) / 1000.0;
        last = now;
        const bool choosing = player && lookup.Update(toc, pressed, now, osd, log);
        const auto action = choosing ? DISC360_CD_OSD_NONE : disc360_cd_osd_update(osd, pressed);
        if (player && lookup.ripRequested && !choosing &&
            lookup.previous.musicbrainz != DISC360_CD_LOOKUP_PENDING &&
            lookup.previous.gnudb != DISC360_CD_LOOKUP_PENDING)
        {
            lookup.ripRequested = false;
            disc360_cdda_close(player);
            player = NULL;
            const disc360_cd_extract_options options = {
                "game:\\flac", DriveOffset(log), disc360_cd_lookup_get_metadata(lookup.job)
            };
            const HRESULT started = disc360_cd_extract_open(&toc, &options, &extraction);
            showExtraction = true;
            lastExtractionProgress = -1;
            disc360_cd_osd_set_message(osd, extraction ? "Starting FLAC extraction..." :
                                                         "FLAC start failed | RS: Reopen");
            if (log)
            {
                fprintf(log, "FLAC extract to %s, offset %+d: 0x%08X\n",
                        options.directory, options.sample_offset, unsigned(started));
                fflush(log);
            }
        }
        if (extraction)
        {
            if (pressed & XINPUT_GAMEPAD_B) disc360_cd_extract_cancel(extraction);
            disc360_cd_extract_state progress;
            disc360_cd_extract_get_state(extraction, &progress);
            if (progress.finished)
            {
                const char* message = progress.result == S_OK ? "FLAC saved to game:\\flac | RS: Reopen" :
                    progress.result == S_FALSE ? "FLAC cancelled | RS: Reopen" :
                                                 "FLAC failed | RS: Reopen";
                disc360_cd_osd_set_message(osd, message);
                if (log)
                {
                    fprintf(log, "FLAC result: 0x%08X, %u/%u complete\n", unsigned(progress.result),
                            progress.completed_tracks, progress.total_tracks);
                     for (unsigned i = 0; i < progress.completed_tracks; ++i)
                     {
                        disc360_cd_extract_track_report report;
                        if (disc360_cd_extract_get_track_report(extraction, i, &report) != S_OK) continue;
                        fprintf(log, "Audio track %u, offset %+d: CRC %08x / %08x",
                                report.track_number, report.sample_offset, report.crc.v1, report.crc.v2);
                        disc360_cd_extract_verification verification;
                        if (disc360_cd_extract_verify_track(&report, lookup.job, &verification) == S_OK)
                        {
                            fprintf(log, ", AccurateRip status %u", unsigned(verification.database));
                            if (verification.database == DISC360_CD_LOOKUP_FOUND)
                                fprintf(log, ", confidence v1=%u v2=%u", verification.confidence_v1,
                                        verification.confidence_v2);
                        }
                        fputc('\n', log);
                    }
                    fflush(log);
                }
                disc360_cd_extract_close(extraction);
                extraction = NULL;
            }
            else
            {
                const LONG packed = (progress.track << 16) | (progress.track_percent << 8) | progress.disc_percent;
                if (packed != lastExtractionProgress && progress.track)
                {
                    char label[96];
                    sprintf_s(label, sizeof(label), "FLAC track %02u: %u%%  Disc: %u%% | B: Cancel",
                              progress.track, progress.track_percent, progress.disc_percent);
                    disc360_cd_osd_set_message(osd, label);
                    lastExtractionProgress = packed;
                }
            }
        }
        if (player)
        {
            const HRESULT status = disc360_cdda_get_state(player, &state);
            if (FAILED(status))
            {
                if (log)
                {
                    fprintf(log, "CD worker: 0x%08X\n", unsigned(status));
                    fflush(log);
                }
                disc360_cdda_close(player);
                player = NULL;
                disc360_cd_lookup_cancel(lookup.job);
                if (status == HRESULT_FROM_WIN32(ERROR_MEDIA_CHANGED))
                    reopenAfter = now + 500;
                else
                {
                    char message[80];
                    sprintf_s(message, sizeof(message), "CD playback failed: %08X | RS: Retry", unsigned(status));
                    disc360_cd_osd_set_message(osd, message);
                }
            }
            else
            {
                if (log && (state.track != previous.track || state.paused != previous.paused ||
                            state.ended != previous.ended))
                {
                    fprintf(log, "Track=%u paused=%u ended=%u\n", state.track, state.paused, state.ended);
                    fflush(log);
                }
                previous = state;
                if (action == DISC360_CD_OSD_TOGGLE_PAUSE || (!osd && (pressed & XINPUT_GAMEPAD_START)))
                {
                    if (state.ended) disc360_cdda_seek(player, AdjacentTrack(toc, 0, true), 0);
                    else disc360_cdda_pause(player, !state.paused);
                }
                if (action == DISC360_CD_OSD_PREVIOUS || (pressed & XINPUT_GAMEPAD_LEFT_SHOULDER))
                    disc360_cdda_seek(player, AdjacentTrack(toc, state.track, false), 0);
                if (action == DISC360_CD_OSD_NEXT || (pressed & XINPUT_GAMEPAD_RIGHT_SHOULDER))
                    disc360_cdda_seek(player, AdjacentTrack(toc, state.track, true), 0);
                if (pressed & XINPUT_GAMEPAD_X)
                {
                    const unsigned target = state.position_sectors + 10 * DISC360_CDDA_SECTORS_PER_SECOND;
                    if (target < state.duration_sectors) disc360_cdda_seek(player, state.track, target);
                }
            }
        }
        device->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF101D2F, 1.0f, 0);
        if (player && choosing)
        {
            cover.Update(device, lookup.job, lookup.edition);
            cover.Draw(device, present.BackBufferWidth, present.BackBufferHeight);
        }
        else cover.Reset();
        if (showExtraction) state.paused = 1;
        if (player || showExtraction) disc360_cd_osd_draw(osd, elapsed, &state);
        device->Present(NULL, NULL, NULL, NULL);
    }
}
