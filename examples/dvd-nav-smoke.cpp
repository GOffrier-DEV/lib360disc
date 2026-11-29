#include <xtl.h>
#include <stdio.h>
#include <lib360disc/dvd_nav.h>

int main()
{
    disc360_dvd_nav* nav = NULL;
    auto result = disc360_dvd_nav_open(0, 0, &nav);
    uint32_t total = 0;
    static uint8_t buffer[32 * 1024];
    while (result == S_OK && total < 1024 * 1024)
    {
        uint32_t bytes = 0;
        result = disc360_dvd_nav_read(nav, buffer, sizeof(buffer), &bytes);
        total += bytes;
    }
    disc360_dvd_nav_state state = {};
    if (nav) disc360_dvd_nav_get_state(nav, &state);
    disc360_dvd_nav_close(nav);
    char message[128];
    sprintf_s(message, sizeof(message), "DVD VM: %u bytes, title %u chapter %u, WAIT=%u STILL=%u (0x%08X)\n",
              total, state.title, state.chapter, state.waiting, state.still_seconds, unsigned(result));
    OutputDebugStringA(message);
    return result;
}
