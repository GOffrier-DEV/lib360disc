#include <lib360disc/dvd_session.h>
#include <lib360disc/dvd_osd.h>
#include <lib360disc/xam.h>
#include <stdio.h>

static void Log(FILE* file, const char* line)
{
    OutputDebugStringA(line);
    if (file)
    {
        fputs(line, file);
        fflush(file);
    }
}

static void CountBitmap(void* context, const disc360_dvd_bitmap*)
{
    ++*static_cast<unsigned*>(context);
}

static void LogEjectPatch(void* context, const char* message, int32_t status)
{
    if (context) fprintf(static_cast<FILE*>(context), "%s (0x%08X)\n", message, unsigned(status));
    OutputDebugStringA(message);
    OutputDebugStringA("\n");
}

int main()
{
    FILE* log = fopen("game:\\dvd-session-smoke.txt", "w");
    disc360_xam_install_eject_patch(LogEjectPatch, log);
    if (log) fflush(log);
    Log(log, "DVD session smoke test\n");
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

    disc360_dvd_session* session = NULL;
    XINPUT_STATE startupInput = {};
    XInputGetState(0, &startupInput);
    const bool directChapter = (startupInput.Gamepad.wButtons & XINPUT_GAMEPAD_LEFT_SHOULDER) != 0;
    HRESULT status = disc360_dvd_session_open(device, directChapter ? 1 : 0,
                                              directChapter ? 2 : 0, &session);
    char line[256];
    sprintf_s(line, "DVD session: open %s = 0x%08X\n",
              directChapter ? "title 1 chapter 2" : "authored First Play", unsigned(status));
    Log(log, line);
    disc360_dvd_osd* osd = NULL;
    if (status == S_OK)
    {
        const HRESULT opened = disc360_dvd_osd_open(device, &present, &osd);
        sprintf_s(line, "Stock 360DVD OSD: 0x%08X\n", unsigned(opened));
        Log(log, line);
    }
    WORD previous = startupInput.Gamepad.wButtons;
    DWORD last = GetTickCount();
    disc360_dvd_state old = {};
    bool hadBitmap = false;
    bool overlayFailed = false;
    bool paused = false;
    bool switchingAudio = false;
    const disc360_dvd_display_mode displayModes[] = {
        DISC360_DVD_FIT, DISC360_DVD_FILL, DISC360_DVD_STRETCH,
        DISC360_DVD_NATIVE, DISC360_DVD_LETTERBOX_ZOOM
    };
    unsigned displayMode = 0;
    bool zoomed = false;
    unsigned subtitle = 1;
    disc360_dvd_state state = {};
    for (;;)
    {
        const DWORD now = GetTickCount();
        const double elapsed = (now - last) / 1000.0;
        last = now;
        if (status == S_OK)
        {
            XINPUT_STATE input = {};
            XInputGetState(0, &input);
            const WORD pressed = input.Gamepad.wButtons & ~previous;
            previous = input.Gamepad.wButtons;
            const auto action = disc360_dvd_osd_update(osd, pressed, elapsed, paused, &state);
            const struct { disc360_dvd_osd_action action; disc360_dvd_command command; } osdCommands[] = {
                {DISC360_OSD_DISC_UP, DISC360_DVD_UP}, {DISC360_OSD_DISC_DOWN, DISC360_DVD_DOWN},
                {DISC360_OSD_DISC_LEFT, DISC360_DVD_LEFT}, {DISC360_OSD_DISC_RIGHT, DISC360_DVD_RIGHT},
                {DISC360_OSD_DISC_ACTIVATE, DISC360_DVD_ACTIVATE},
                {DISC360_OSD_CONTINUE, DISC360_DVD_CONTINUE},
                {DISC360_OSD_ROOT_MENU, DISC360_DVD_ROOT_MENU}, {DISC360_OSD_TITLE_MENU, DISC360_DVD_TITLE_MENU},
                {DISC360_OSD_PREVIOUS_CHAPTER, DISC360_DVD_PREVIOUS_CHAPTER},
                {DISC360_OSD_NEXT_CHAPTER, DISC360_DVD_NEXT_CHAPTER},
                {DISC360_OSD_SEEK_BACKWARD, DISC360_DVD_SEEK_BACKWARD},
                {DISC360_OSD_SEEK_FORWARD, DISC360_DVD_SEEK_FORWARD},
                {DISC360_OSD_NEXT_ANGLE, DISC360_DVD_NEXT_ANGLE},
                {DISC360_OSD_REPEAT_AB, DISC360_DVD_REPEAT_AB}
            };
            for (const auto& binding : osdCommands)
                if (action == binding.action)
                {
                    const HRESULT queued = disc360_dvd_session_command(session, binding.command);
                    sprintf_s(line, "DVD OSD command %u: 0x%08X\n", unsigned(binding.command), unsigned(queued));
                    Log(log, line);
                }
            if (action == DISC360_OSD_DISPLAY_MODE)
            {
                displayMode = (displayMode + 1) % ARRAYSIZE(displayModes);
                zoomed = false;
            }
            else if (action == DISC360_OSD_TOGGLE_ZOOM)
                zoomed = !zoomed;
            if (action == DISC360_OSD_DISPLAY_MODE || action == DISC360_OSD_TOGGLE_ZOOM)
                disc360_dvd_session_set_display_mode(session,
                    zoomed ? DISC360_DVD_STOCK_ZOOM : displayModes[displayMode]);
            if (action == DISC360_OSD_TOGGLE_PAUSE && disc360_dvd_session_pause(session, !paused) == S_OK)
                paused = !paused;
            if (action == DISC360_OSD_SUBTITLE_TRACK)
            {
                subtitle = (subtitle + 1) % (state.subtitle_tracks + 1);
                disc360_dvd_osd_show_track(osd, 1, subtitle,
                    disc360_dvd_session_track_language(session, 1, subtitle));
            }
            if (action == DISC360_OSD_NEXT_AUDIO)
            {
                const HRESULT requested = disc360_dvd_session_next_audio(session);
                if (requested == S_OK) switchingAudio = true;
                sprintf_s(line, "DVD audio switch request: 0x%08X\n", unsigned(requested));
                Log(log, line);
            }
            if (switchingAudio)
            {
                const HRESULT switched = disc360_dvd_session_poll_audio(session);
                if (switched != E_PENDING)
                {
                    switchingAudio = false;
                    const char* language = disc360_dvd_session_track_language(session, 0, 0);
                    if (switched == S_OK) disc360_dvd_osd_show_track(osd, 0, 0, language);
                    sprintf_s(line, "DVD audio switch result: 0x%08X (%s)\n",
                              unsigned(switched), language ? language : "unavailable");
                    Log(log, line);
                }
            }
            const struct { WORD button; disc360_dvd_command command; } bindings[] = {
                {XINPUT_GAMEPAD_DPAD_UP, DISC360_DVD_UP},
                {XINPUT_GAMEPAD_DPAD_DOWN, DISC360_DVD_DOWN},
                {XINPUT_GAMEPAD_DPAD_LEFT, DISC360_DVD_LEFT},
                {XINPUT_GAMEPAD_DPAD_RIGHT, DISC360_DVD_RIGHT},
                {XINPUT_GAMEPAD_A, DISC360_DVD_ACTIVATE},
                {XINPUT_GAMEPAD_B, DISC360_DVD_CONTINUE},
                {XINPUT_GAMEPAD_Y, DISC360_DVD_ROOT_MENU},
                {XINPUT_GAMEPAD_LEFT_SHOULDER, DISC360_DVD_PREVIOUS_CHAPTER},
                {XINPUT_GAMEPAD_RIGHT_SHOULDER, DISC360_DVD_NEXT_CHAPTER}
            };
            for (const auto& binding : bindings)
                if ((pressed & binding.button) &&
                    (!osd || binding.button == XINPUT_GAMEPAD_Y ||
                     binding.button == XINPUT_GAMEPAD_LEFT_SHOULDER ||
                     binding.button == XINPUT_GAMEPAD_RIGHT_SHOULDER))
                {
                    const HRESULT queued = disc360_dvd_session_command(session, binding.command);
                    sprintf_s(line, "DVD command %u: 0x%08X\n", unsigned(binding.command), unsigned(queued));
                    Log(log, line);
                }
            unsigned bitmaps = 0;
            status = action == DISC360_OSD_STOP ? S_FALSE :
                disc360_dvd_session_update(session, elapsed, subtitle, CountBitmap, &bitmaps, &state);
            if (status != S_OK)
            {
                sprintf_s(line, "DVD session: ended with 0x%08X\n", unsigned(status));
                Log(log, line);
                disc360_dvd_osd_close(osd);
                osd = NULL;
                disc360_dvd_session_close(session);
            }
            else if (state.title != old.title || state.chapter != old.chapter ||
                state.still_seconds != old.still_seconds || state.menu_buttons != old.menu_buttons ||
                state.segment != old.segment ||
                state.highlight.left != old.highlight.left || state.highlight.top != old.highlight.top ||
                state.highlight.right != old.highlight.right || state.highlight.bottom != old.highlight.bottom ||
                (bitmaps != 0) != hadBitmap)
            {
                sprintf_s(line, "DVD state: title=%u chapter=%u segment=%u still=%u menu=%u focus=[%ld,%ld,%ld,%ld] bitmaps=%u\n",
                          state.title, state.chapter, state.segment, state.still_seconds, state.menu_buttons,
                          state.highlight.left, state.highlight.top, state.highlight.right, state.highlight.bottom,
                          bitmaps);
                Log(log, line);
                old = state;
                hadBitmap = bitmaps != 0;
            }
        }
        device->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF101D2F, 1.f, 0);
        if (status == S_OK && SUCCEEDED(device->BeginScene()))
        {
            disc360_dvd_session_draw(session, 1280, 720);
            if (!overlayFailed)
            {
                const HRESULT overlay = disc360_dvd_session_draw_overlays(session, 1280, 720, subtitle);
                if (FAILED(overlay))
                {
                    sprintf_s(line, "DVD overlay failed: 0x%08X\n", unsigned(overlay));
                    Log(log, line);
                    overlayFailed = true;
                }
            }
            device->EndScene();
        }
        if (osd)
            disc360_dvd_osd_draw(osd, paused, elapsed, state.position_seconds, state.duration_seconds,
                                 disc360_dvd_session_track_language(session, 0, 0),
                                 disc360_dvd_session_track_language(session, 1, subtitle), subtitle);
        device->Present(NULL, NULL, NULL, NULL);
    }
}
