#ifndef DVD360_XBOX_DVD_STREAM_H
#define DVD360_XBOX_DVD_STREAM_H

#include "XboxOpticalDrive.h"
typedef int64_t off64_t; // Matches the RXDK C library build configuration.
#include <dvdread/dvd_reader.h>
#include <dvdcss/dvdcss.h>

class XboxDvdStream : public XboxOpticalDrive
{
public:
    XboxDvdStream();
    // The stream must outlive the reader returned by DVDOpenStream.
    static dvd_reader_stream_cb* ReaderCallbacks();
    static dvd_reader_stream_cb* ReaderAuthCallbacks();
    static dvdcss_stream_cb* CssCallbacks();
    static dvdcss_stream_cb* CssAuthCallbacks();
    int CssDeviceFd() const;

};

#endif
