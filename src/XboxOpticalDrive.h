#pragma once

#include <windows.h>
#include "../include/lib360disc/drive.h"

class XboxOpticalDrive
{
public:
    XboxOpticalDrive();
    ~XboxOpticalDrive();
    bool Open();
    void Close();
    bool IsOpen() const;
    bool Seek(unsigned long long byteOffset);
    int Read(void* buffer, int byteCount);
    LONG LastStatus() const { return m_status; }
    static bool DriveReportsNoMedia();
    static HRESULT MediaPresent(uint32_t& present);

    struct CdAudioProbe
    {
        const char* stage;
        unsigned tocBytes, tocLength, tocFirst, tocLast;
        unsigned firstTrack, startLba, endLba, audioTracks, dataTracks;
        unsigned bytesRead;
        struct Track { unsigned start, end, number; } tracks[99];
    };
    HRESULT ProbeCdAudio(CdAudioProbe& probe);
    HRESULT ReadToc(disc360_toc& toc);
    HRESULT ReadCdAudio(unsigned lba, unsigned sectors, void* pcm, unsigned& bytesRead);
    HRESULT ReadOpticalInfo(const BYTE* cdb, unsigned cdbSize, BYTE* data, unsigned capacity,
                            unsigned& bytesRead, BYTE (&sense)[18]);

protected:
    HANDLE NativeHandle() const { return m_device; }
#ifdef DVD360_LOGGING
    void (*m_log)(const char*, bool) = NULL;
#endif

private:
    HRESULT ParseToc(CdAudioProbe& probe, disc360_toc* tracks);
    XboxOpticalDrive(const XboxOpticalDrive&) = delete;
    XboxOpticalDrive& operator=(const XboxOpticalDrive&) = delete;
    HANDLE m_device;
    unsigned char* m_readStorage;
    DWORD m_readLimit;
    unsigned long long m_position;
    LONG m_status;
#ifdef DVD360_LOGGING
    bool m_firstOpticalRead = true;
    unsigned m_opticalReadCalls = 0;
    unsigned long long m_opticalReadBytes = 0;
    unsigned long long m_opticalReadTotalMs = 0;
    DWORD m_opticalReadWorstMs = 0;
#endif
};
