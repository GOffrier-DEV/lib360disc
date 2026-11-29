#include "DvdFrameProbe.h"

HRESULT DvdFrameProbe::DecodeMpeg2(IDirect3DDevice9* device, int32_t title, int32_t chapter)
{
    ConfigureD3dOutput();
    return Open(title, chapter, NULL, NULL, disc360_xaudio2_output(), device);
}

disc360_result disc360_dvd_session_open(IDirect3DDevice9* device, int32_t title, int32_t chapter,
                                        disc360_dvd_session** out)
{
    return disc360_dvd_session_open_d3d(device, title, chapter, disc360_xaudio2_output(), out);
}
