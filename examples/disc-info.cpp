#include <xtl.h>
#include <d3d9.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <lib360disc/drive.h>
#include <lib360disc/dvd_info.h>
#include <lib360disc/xam.h>

namespace
{
    const unsigned TrackRows = 12;
    const unsigned DvdTitleSlots = 99;
    const char GlyphNames[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ:-./[]?()";
    const BYTE Glyphs[][5] = {
        {62,81,73,69,62},{0,66,127,64,0},{66,97,81,73,70},{33,65,69,75,49},
        {24,20,18,127,16},{39,69,69,69,57},{60,74,73,73,48},{1,113,9,5,3},
        {54,73,73,73,54},{6,73,73,41,30},
        {126,17,17,17,126},{127,73,73,73,54},{62,65,65,65,34},{127,65,65,34,28},
        {127,73,73,73,65},{127,9,9,9,1},{62,65,73,73,122},{127,8,8,8,127},
        {0,65,127,65,0},{32,64,65,63,1},{127,8,20,34,65},{127,64,64,64,64},
        {127,2,12,2,127},{127,4,8,16,127},{62,65,65,65,62},{127,9,9,9,6},
        {62,65,81,33,94},{127,9,25,41,70},{70,73,73,73,49},{1,1,127,1,1},
        {63,64,64,64,63},{31,32,64,32,31},{63,64,56,64,63},{99,20,8,20,99},
        {7,8,112,8,7},{97,81,73,69,67},
        {0,54,54,0,0},{8,8,8,8,8},{0,96,96,0,0},{32,16,8,4,2},
        {0,127,65,65,0},{0,65,65,127,0},{2,1,81,9,6},{0,28,34,65,0},{0,65,34,28,0}
    };
    static_assert(sizeof(GlyphNames) - 1 == ARRAYSIZE(Glyphs), "Glyph table");

    void Log(FILE* file, const char* format, ...)
    {
        char text[256];
        va_list args;
        va_start(args, format);
        vsprintf_s(text, sizeof(text), format, args);
        va_end(args);
        OutputDebugStringA(text);
        if (file)
        {
            fputs(text, file);
            fflush(file);
        }
    }

    void PatchLog(void* context, const char* text, int32_t status)
    {
        Log(static_cast<FILE*>(context), "%s (0x%08X)\n", text, unsigned(status));
    }

    void DrawText(IDirect3DDevice9* device, LONG x, LONG y, LONG scale, DWORD color, const char* text)
    {
        D3DRECT dots[256];
        DWORD count = 0;
        for (; *text && x + 5 * scale <= 1206; ++text, x += 6 * scale)
        {
            char letter = *text;
            if (letter >= 'a' && letter <= 'z') letter -= 'a' - 'A';
            if (letter == ' ') continue;
            const char* found = strchr(GlyphNames, letter);
            const BYTE* glyph = Glyphs[(found ? found : strchr(GlyphNames, '?')) - GlyphNames];
            for (LONG col = 0; col < 5; ++col)
                for (LONG row = 0; row < 7; ++row)
                    if (glyph[col] & (1 << row))
                    {
                        const LONG left = x + col * scale, top = y + row * scale;
                        dots[count++] = { left, top, left + scale, top + scale };
                        if (count == ARRAYSIZE(dots))
                        {
                            device->Clear(count, dots, D3DCLEAR_TARGET, color, 1.f, 0);
                            count = 0;
                        }
                    }
        }
        if (count) device->Clear(count, dots, D3DCLEAR_TARGET, color, 1.f, 0);
    }

    struct Scan
    {
        char media[80], drive[80], details[80];
        disc360_toc toc;
        disc360_dvd_info dvd;
        disc360_dvd_info titles[DvdTitleSlots];
        disc360_result presenceStatus;
        uint32_t present;
        bool identified;
    };

    void FormatTrack(char (&text)[80], const disc360_track& track)
    {
        sprintf_s(text, sizeof(text), "Track %02u  %s  LBA [%u %u)",
                  unsigned(track.number), track.is_data ? "data " : "audio",
                  unsigned(track.start_lba), unsigned(track.end_lba));
    }

    const disc360_dvd_info& SelectedTitle(const Scan& scan, unsigned title)
    {
        return title ? scan.titles[title - 1] : scan.dvd;
    }

    unsigned DetailRows(const Scan& scan, unsigned title)
    {
        const auto& dvd = SelectedTitle(scan, title);
        return dvd.main_title ? 1 + dvd.audio_count + dvd.subtitle_count : scan.toc.count;
    }

    void FormatSummary(char (&text)[80], const Scan& scan, unsigned title)
    {
        const auto& dvd = SelectedTitle(scan, title);
        if (dvd.main_title)
            sprintf_s(text, sizeof(text), "%sTitle %u/%u / %02u:%02u:%02u / %u chapters / %u angles",
                      dvd.main_title == scan.dvd.main_title ? "Main est: " : "",
                      dvd.main_title, dvd.titles, dvd.duration_seconds / 3600,
                      dvd.duration_seconds / 60 % 60, dvd.duration_seconds % 60, dvd.chapters, dvd.angles);
        else if (title)
            sprintf_s(text, sizeof(text), "Title %u/%u / metadata unavailable", title, scan.dvd.titles);
        else
            strcpy_s(text, sizeof(text), scan.details);
    }

    void FormatDetail(char (&text)[80], const Scan& scan, unsigned title, unsigned row)
    {
        const auto& dvd = SelectedTitle(scan, title);
        if (!dvd.main_title)
            FormatTrack(text, scan.toc.tracks[row]);
        else if (row == 0)
            sprintf_s(text, sizeof(text), "Video: MPEG-%u %ux%u %s %s  /  %u audio / %u subtitles",
                      dvd.mpeg_version, dvd.width, dvd.height, dvd.pal ? "PAL" : "NTSC",
                      dvd.widescreen ? "16:9" : "4:3", dvd.audio_count, dvd.subtitle_count);
        else if (row <= dvd.audio_count)
        {
            const char* codecs[] = {"AC-3", "Unknown", "MPEG-1", "MPEG-2", "LPCM", "Unknown", "DTS", "SDDS"};
            const auto& stream = dvd.audio[row - 1];
            sprintf_s(text, sizeof(text), "Audio %02u: %s / %s / %u channels", stream.slot,
                      *stream.language ? stream.language : "und", codecs[stream.codec & 7], stream.channels);
        }
        else
        {
            const auto& stream = dvd.subtitles[row - dvd.audio_count - 1];
            sprintf_s(text, sizeof(text), "Subtitle %02u: %s / DVD subpicture", stream.slot,
                      *stream.language ? stream.language : "und");
        }
    }

    void ReadDisc(Scan& scan)
    {
        memset(&scan, 0, sizeof(scan));
        uint32_t present = 0;
        const disc360_result media = disc360_drive_media_present(&present);
        scan.presenceStatus = media;
        scan.present = present;
        if (media != 0)
            sprintf_s(scan.media, sizeof(scan.media), "Media check failed: %08X", unsigned(media));
        else
            strcpy_s(scan.media, sizeof(scan.media), present ? "Media present: type unknown" : "No optical media");

        disc360_drive* drive = NULL;
        const disc360_result opened = disc360_drive_open(&drive);
        if (opened == 0)
        {
            disc360_drive_info info;
            const disc360_result identified = disc360_drive_get_info(drive, &info);
            if (identified == 0)
                sprintf_s(scan.drive, sizeof(scan.drive), "Drive: %s %s (%s)", info.vendor, info.product, info.revision);
            else
                sprintf_s(scan.drive, sizeof(scan.drive), "Drive inquiry failed: %08X", unsigned(identified));

            if (present || media != 0)
            {
                uint32_t profile = 0;
                disc360_drive_get_profile(drive, &profile);
                const bool dvd = (profile >= 0x10 && profile <= 0x17) ||
                                 profile == 0x1A || profile == 0x1B ||
                                 profile == 0x2A || profile == 0x2B;
                const disc360_result tocStatus = dvd ? -1 : disc360_drive_read_toc(drive, &scan.toc);
                if (tocStatus == 0)
                {
                    scan.identified = true;
                    unsigned audio = 0;
                    for (uint32_t i = 0; i < scan.toc.count; ++i)
                        if (!scan.toc.tracks[i].is_data) ++audio;
                    sprintf_s(scan.media, sizeof(scan.media), "Media: %s",
                        !audio ? "Data CD" : audio == scan.toc.count ? "Audio CD" : "Mixed-mode CD");
                    sprintf_s(scan.details, sizeof(scan.details), "%u audio / %u data tracks",
                              audio, unsigned(scan.toc.count) - audio);
                }
                else if (disc360_dvd_read_titles(&scan.dvd, 1, DvdTitleSlots, scan.titles) == 0)
                {
                    scan.identified = true;
                    strcpy_s(scan.media, sizeof(scan.media), "Media: DVD-Video");
                    if (!scan.dvd.main_title)
                        sprintf_s(scan.details, sizeof(scan.details), "%u titles / title metadata unavailable", scan.dvd.titles);
                }
                else if (dvd)
                {
                    scan.identified = true;
                    strcpy_s(scan.media, sizeof(scan.media), "Media: DVD format");
                    sprintf_s(scan.details, sizeof(scan.details), "MMC profile: %04X / no readable DVD-Video IFO", unsigned(profile));
                }
                else
                    sprintf_s(scan.details, sizeof(scan.details), "CD TOC: %08X / no readable DVD-Video IFO", unsigned(tocStatus));
            }
            disc360_drive_close(drive);
        }
        else
            sprintf_s(scan.drive, sizeof(scan.drive), "Drive open failed: %08X", unsigned(opened));
    }

    void LogScan(FILE* log, const Scan& scan, unsigned title)
    {
        Log(log, "%s\n%s\n", scan.media, scan.drive);
        char text[80];
        FormatSummary(text, scan, title);
        if (*text) Log(log, "%s\n", text);
        for (unsigned i = 0; i < DetailRows(scan, title); ++i)
        {
            FormatDetail(text, scan, title, i);
            Log(log, "%s\n", text);
        }
    }
}

int main()
{
    FILE* log = fopen("game:\\disc-info.txt", "w");
    const bool patched = disc360_xam_install_eject_patch(PatchLog, log) != 0;
    if (!patched) Log(log, "XAM eject patch unavailable; continuing with disc inspection\n");
    disc360_media_watch* watch = NULL;
    disc360_media_state mediaState = {};
    disc360_media_watch_open(&watch);
    disc360_media_watch_poll(watch, &mediaState);

    D3DPRESENT_PARAMETERS present = {};
    present.BackBufferWidth = 1280;
    present.BackBufferHeight = 720;
    present.BackBufferFormat = D3DFMT_A8R8G8B8;
    present.BackBufferCount = 1;
    present.SwapEffect = D3DSWAPEFFECT_DISCARD;
    present.PresentationInterval = D3DPRESENT_INTERVAL_ONE;
    IDirect3D9* d3d = Direct3DCreate9(D3D_SDK_VERSION);
    IDirect3DDevice9* device = NULL;
    if (d3d)
    {
        const HRESULT result = d3d->CreateDevice(0, D3DDEVTYPE_HAL, NULL, 0, &present, &device);
        d3d->Release();
        if (FAILED(result)) Log(log, "D3D device failed: %08X\n", unsigned(result));
    }
    else
        Log(log, "Direct3DCreate9 failed\n");

    static Scan scan, updated;
    ReadDisc(scan);
    unsigned title = 0; // Zero follows the estimated main title.
    LogScan(log, scan, title);
    DWORD nextScan = 0;
    DWORD nextPoll = GetTickCount() + 1000;
    unsigned page = 0;
    WORD previous = 0;
    for (;;)
    {
        XINPUT_STATE input = {};
        XInputGetState(0, &input);
        const WORD pressed = input.Gamepad.wButtons & ~previous;
        previous = input.Gamepad.wButtons;
        bool refresh = (pressed & XINPUT_GAMEPAD_A) != 0;
        disc360_media_state media;
        if (disc360_media_watch_poll(watch, &media) == S_OK)
        {
            if (media.generation != mediaState.generation)
            {
                if (media.notification_count != mediaState.notification_count)
                    Log(log, "Disc change notification: %08X\n", unsigned(media.last_notification));
                nextScan = GetTickCount() + 500;
            }
            mediaState = media;
        }
        const DWORD now = GetTickCount();
        if (nextScan && LONG(now - nextScan) >= 0)
        {
            refresh = true;
            nextScan = 0;
        }
        if (!refresh && !nextScan && LONG(now - nextPoll) >= 0)
        {
            uint32_t present = 0;
            const disc360_result status = disc360_drive_media_present(&present);
            refresh = status != scan.presenceStatus || present != scan.present ||
                      status != 0 || (present && !scan.identified);
            nextPoll = GetTickCount() + 1000;
        }
        if (refresh)
        {
            ReadDisc(updated);
            nextPoll = GetTickCount() + 1000;
            if (strcmp(scan.media, updated.media) || strcmp(scan.drive, updated.drive) ||
                strcmp(scan.details, updated.details) || memcmp(&scan.toc, &updated.toc, sizeof(scan.toc)) ||
                memcmp(&scan.dvd, &updated.dvd, sizeof(scan.dvd)) ||
                memcmp(scan.titles, updated.titles, sizeof(scan.titles)))
            {
                title = 0;
                LogScan(log, updated, title);
                page = 0;
            }
            scan = updated;
        }
        const unsigned titleCount = scan.dvd.titles < DvdTitleSlots ? scan.dvd.titles : DvdTitleSlots;
        const WORD titleButtons = pressed & (XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_RIGHT);
        if (titleCount > 1 &&
            (titleButtons == XINPUT_GAMEPAD_DPAD_LEFT || titleButtons == XINPUT_GAMEPAD_DPAD_RIGHT))
        {
            const unsigned current = title ? title : scan.dvd.main_title;
            if (titleButtons == XINPUT_GAMEPAD_DPAD_LEFT)
                title = current > 1 && current <= titleCount ? current - 1 : titleCount;
            else
                title = current < titleCount ? current + 1 : 1;
            page = 0;
            LogScan(log, scan, title);
        }
        if ((pressed & XINPUT_GAMEPAD_DPAD_UP) && page) --page;
        if ((pressed & XINPUT_GAMEPAD_DPAD_DOWN) && (page + 1) * TrackRows < DetailRows(scan, title)) ++page;

        if (device)
        {
            device->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF101D2F, 1.f, 0);
            DrawText(device, 74, 68, 4, 0xFFFFFFFF, "DISC-INFO / OPTICAL DIAGNOSTICS");
            DrawText(device, 74, 124, 3, patched ? 0xFF78E6AA : 0xFFFFB080,
                     patched ? "XAM EJECT PATCH: ACTIVE" : "XAM EJECT PATCH: UNAVAILABLE");
            const char* trayStates[] = {"UNKNOWN", "OPEN", "OPENING", "CLOSING", "CLOSED", "SPINNING UP"};
            char tray[96];
            sprintf_s(tray, sizeof(tray), "TRAY: %s / %s", trayStates[mediaState.tray],
                      mediaState.notifications_available ? "EVENTS + POLLING" : "POLLING");
            DrawText(device, 74, 158, 3, 0xFFB6D2F0, tray);
            DrawText(device, 74, 212, 3, 0xFFFFFFFF, scan.media);
            DrawText(device, 74, 246, 3, 0xFFFFFFFF, scan.drive);
            char text[80];
            FormatSummary(text, scan, title);
            DrawText(device, 74, 280, 2, 0xFFB6D2F0, text);
            for (unsigned row = 0; row < TrackRows && page * TrackRows + row < DetailRows(scan, title); ++row)
            {
                FormatDetail(text, scan, title, page * TrackRows + row);
                DrawText(device, 74, 324 + LONG(row) * 22, 2, 0xFFFFFFFF, text);
            }
            DrawText(device, 74, 632, 2, 0xFFB6D2F0, titleCount > 1
                ? "A: RESCAN   DPAD LEFT/RIGHT: TITLES   UP/DOWN: DETAIL PAGES"
                : "A: RESCAN   DPAD UP/DOWN: DETAIL PAGES");
            device->Present(NULL, NULL, NULL, NULL);
        }
        else
            Sleep(16);
    }
}
