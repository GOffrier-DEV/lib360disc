#include <xtl.h>
#include <stdio.h>
#include <lib360disc/cd_extract.h>
#include <lib360disc/xam.h>

static void LogEjectPatch(void*, const char* message, int32_t)
{
    OutputDebugStringA(message);
    OutputDebugStringA("\n");
}

int main()
{
    disc360_xam_install_eject_patch(LogEjectPatch, NULL);
    disc360_drive* drive = NULL;
    HRESULT result = disc360_drive_open(&drive);
    disc360_toc toc = {};
    int32_t offset = 0;
    if (result == S_OK)
    {
        disc360_drive_info info = {};
        if (disc360_drive_get_info(drive, &info) == S_OK)
            disc360_drive_cd_read_offset(&info, &offset);
        result = disc360_drive_read_toc(drive, &toc);
        disc360_drive_close(drive);
    }

    disc360_cd_extract* job = NULL;
    XINPUT_STATE input = {};
    XInputGetState(0, &input);
    const bool wave = (input.Gamepad.wButtons & XINPUT_GAMEPAD_X) != 0;
    disc360_cd_extract_track track = {0, "sample.wav"};
    if (wave && result == S_OK)
        for (unsigned i = 0; i < toc.count; ++i)
            if (!toc.tracks[i].is_data)
            {
                track.number = toc.tracks[i].number;
                break;
            }
    const disc360_cd_extract_plan plan = {
        {wave ? "game:\\wav" : "game:\\flac", offset, NULL},
        wave ? DISC360_EXTRACT_WAV : DISC360_EXTRACT_FLAC, wave ? &track : NULL, wave ? 1u : 0u
    };
    if (result == S_OK) result = disc360_cd_extract_open_plan(&toc, &plan, &job);
    if (result == S_OK)
    {
        disc360_cd_extract_state state = {};
        do
        {
            Sleep(100);
            result = disc360_cd_extract_get_state(job, &state);
        } while (result == S_OK && !state.finished);
        if (result == S_OK) result = state.result;
        disc360_cd_extract_close(job);
    }

    char message[80];
    sprintf_s(message, sizeof(message), "CD extraction result: 0x%08X\n", unsigned(result));
    OutputDebugStringA(message);
    return result;
}
