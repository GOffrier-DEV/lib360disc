#include <xtl.h>
#include <stdio.h>
#include <lib360disc/cd_lookup.h>

int main()
{
    disc360_toc toc = {};
    disc360_drive* drive = NULL;
    auto result = disc360_drive_open(&drive);
    if (result == S_OK) result = disc360_drive_read_toc(drive, &toc);
    disc360_drive_close(drive);
    disc360_cd_lookup* lookup = NULL;
    if (result == S_OK)
        result = disc360_cd_lookup_open(&toc, DISC360_LOOKUP_ACCURATERIP | DISC360_LOOKUP_MUSICBRAINZ, &lookup);
    if (result == S_OK)
    {
        disc360_cd_lookup_state state = {};
        const DWORD start = GetTickCount();
        while (GetTickCount() - start < 60000)
        {
            result = disc360_cd_lookup_get_state(lookup, &state);
            if (result != S_OK) break;
            if (state.musicbrainz == DISC360_CD_LOOKUP_CHOOSE_EDITION)
                disc360_cd_lookup_choose_edition(lookup, 0);
            else if (state.musicbrainz != DISC360_CD_LOOKUP_PENDING && state.accuraterip != DISC360_CD_LOOKUP_PENDING)
                break;
            Sleep(20);
        }
        char message[128];
        sprintf_s(message, sizeof(message), "CD lookup: MusicBrainz=%u AccurateRip=%u (%s)\n",
                  unsigned(state.musicbrainz), unsigned(state.accuraterip), state.accuraterip_detail);
        OutputDebugStringA(message);
    }
    disc360_cd_lookup_close(lookup);
    return result;
}
