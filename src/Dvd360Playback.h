#pragma once

#include <xtl.h>

// Called on the playback thread between frames. Return FALSE to end the session.
typedef BOOL (WINAPI *Dvd360ContinuePlayback)(void* context);

// Plays the current optical DVD or audio CD with its playback OSD.
// Owns the D3D device and XUI runtime until it returns. Release the host's
// device and runtime first. Only one session may run at a time.
// Returns S_OK on DVD completion or stop, S_FALSE if no playable disc is
// found, or a failure HRESULT. Pass NULL for keepPlaying to omit the callback.
extern "C" HRESULT Dvd360PlayDisc(Dvd360ContinuePlayback keepPlaying, void* context);
