#pragma once

#include <xtl.h>

struct disc360_dvd_nav;
struct disc360_dvd_timeline;

enum DvdMenuCommand { DvdMenuNone, DvdMenuUp, DvdMenuDown, DvdMenuLeft, DvdMenuRight,
                      DvdMenuActivate, DvdMenuRoot, DvdMenuTitle, DvdMenuContinue,
                      DvdMenuPreviousChapter, DvdMenuNextChapter,
                      DvdMenuSeekBackward, DvdMenuSeekForward, DvdMenuNextAngle, DvdMenuRepeatAB };
struct DvdMenuState
{
    unsigned stillSeconds;
    bool buttons;
    RECT highlight;
    unsigned subpictureId;
};

struct FfmpegReadStats
{
    unsigned calls, bytes;
    LONGLONG ticks, worstTicks;
};

enum { DvdNavEnd = -1, DvdNavIoError = -2, DvdNavChunkSize = 128 * 1024 };
disc360_dvd_nav* CreateDvdNavInput(FfmpegReadStats* stats, HRESULT& status, int32_t title, int32_t chapter);
int ReadDvdNavInput(disc360_dvd_nav* input, uint8_t* buffer, int size);
void DestroyDvdNavInput(disc360_dvd_nav* input);
bool QueueDvdNavMenu(disc360_dvd_nav* input, DvdMenuCommand command, int64_t videoPts);
DvdMenuState ReadDvdNavMenu(disc360_dvd_nav* input, int64_t videoPts);
void ReadDvdNavLocation(disc360_dvd_nav* input, unsigned& title, unsigned& chapter);
bool ReadDvdNavTimeline(disc360_dvd_nav* input, int64_t videoPts, disc360_dvd_timeline& out);
void LogDvdNavStartup(const char* message, bool reset = false);
bool ResumeDvdNavWait(disc360_dvd_nav* input, bool acknowledge);
bool DvdNavBoundaryPending(disc360_dvd_nav* input);
bool DvdNavUserJumpPending(disc360_dvd_nav* input);
double ReadDvdNavDuration(disc360_dvd_nav* input);
unsigned ReadDvdNavLanguage(disc360_dvd_nav* input, bool subtitle, unsigned physical);
int ReadDvdNavAudioStream(disc360_dvd_nav* input);
bool ReadDvdNavSubtitlePalette(disc360_dvd_nav* input, uint32_t (&palette)[16]);
