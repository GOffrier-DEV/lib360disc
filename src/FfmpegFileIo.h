#pragma once

#include "DvdNavInput.h"

struct AVIOContext;
bool QueueFfmpegDiscMenu(AVIOContext* io, DvdMenuCommand command, int64_t videoPts = -1);
DvdMenuState FfmpegDiscMenuState(AVIOContext* io, int64_t videoPts = -1);

AVIOContext* CreateFfmpegDiscIo(FfmpegReadStats* stats, HRESULT& status,
                               int32_t title, int32_t chapter);
void FfmpegDiscLocation(AVIOContext* io, unsigned& title, unsigned& chapter);
bool FfmpegDiscTimeline(AVIOContext* io, int64_t videoPts, disc360_dvd_timeline& out);
bool ResumeFfmpegDiscWait(AVIOContext* io, bool acknowledge);
bool FfmpegDiscBoundaryPending(AVIOContext* io);
bool FfmpegDiscUserJumpPending(AVIOContext* io);
double FfmpegDiscDuration(AVIOContext* io);
unsigned FfmpegDiscLanguage(AVIOContext* io, bool subtitle, unsigned physical);
int FfmpegDiscAudioStream(AVIOContext* io);
bool FfmpegDiscSubtitlePalette(AVIOContext* io, uint32_t (&palette)[16]);
void DestroyFfmpegFileIo(AVIOContext** io);
