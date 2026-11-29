#include "XboxDvdStream.h"
#ifdef DVD360_LOGGING
#include <stdio.h>

namespace
{
    void TraceOptical(const char* message, bool)
    {
        OutputDebugStringA(message);
        OutputDebugStringA("\n");
    }
}

extern "C" void dvd360_log_css_timing(uint32_t code, uint32_t format, uint32_t ms, int32_t status)
{
    const char* stage = code == 0x335004 && format == 4 ? "title key" : "drive control";
    char message[144];
    sprintf_s(message, sizeof(message), "CSS %s: code=0x%08X format=0x%X %u ms status=0x%08X",
              stage, static_cast<unsigned>(code), static_cast<unsigned>(format),
              static_cast<unsigned>(ms), static_cast<unsigned>(status));
    TraceOptical(message, false);
}
#endif

#include <limits.h>
#include <sys/uio.h>

XboxDvdStream::XboxDvdStream()
{
#ifdef DVD360_LOGGING
    m_log = TraceOptical;
#endif
}

namespace
{
    int StreamSeek(void* stream, uint64_t offset)
    {
        return static_cast<XboxDvdStream*>(stream)->Seek(offset) ? 0 : -1;
    }

    int StreamRead(void* stream, void* buffer, int bytes)
    {
        return static_cast<XboxDvdStream*>(stream)->Read(buffer, bytes);
    }

    int StreamReadVectors(void* stream, const void* vectors, int count)
    {
        if (count < 0 || (count && !vectors))
            return -1;
        const iovec* entries = static_cast<const iovec*>(vectors);
        int total = 0;
        for (int i = 0; i < count; ++i)
        {
            const size_t length = entries[i].iov_len;
            if (!length)
                continue;
            if (length > (size_t)(INT_MAX - total))
                return total ? total : -1;
            const int bytes = StreamRead(stream, entries[i].iov_base, (int)length);
            if (bytes < 0)
                return total ? total : -1;
            total += bytes;
            if (bytes != (int)length)
                break;
        }
        return total;
    }

    int ReaderReadVectors(void* stream, void* vectors, int count)
    {
        return StreamReadVectors(stream, vectors, count);
    }
}

dvd_reader_stream_cb* XboxDvdStream::ReaderCallbacks()
{
    static dvd_reader_stream_cb callbacks = {
        StreamSeek, StreamRead, ReaderReadVectors
    };
    return &callbacks;
}

dvdcss_stream_cb* XboxDvdStream::CssCallbacks()
{
    static dvdcss_stream_cb callbacks = {
        StreamSeek, StreamRead, StreamReadVectors
    };
    return &callbacks;
}

dvd_reader_stream_cb* XboxDvdStream::ReaderAuthCallbacks()
{
    static dvd_reader_stream_cb callbacks = {
        StreamSeek, StreamRead, ReaderReadVectors
    };
    return &callbacks;
}

dvdcss_stream_cb* XboxDvdStream::CssAuthCallbacks()
{
    static dvdcss_stream_cb callbacks = {
        StreamSeek, StreamRead, StreamReadVectors
    };
    return &callbacks;
}

int XboxDvdStream::CssDeviceFd() const
{
    return IsOpen() ? (int)(ULONG_PTR)NativeHandle() : -1;
}

extern "C" int dvd360_css_stream_fd(void* stream, const dvdcss_stream_cb* callbacks)
{
    if (callbacks != XboxDvdStream::CssAuthCallbacks() &&
        static_cast<const void*>(callbacks) != XboxDvdStream::ReaderAuthCallbacks())
        return -1;
    return static_cast<XboxDvdStream*>(stream)->CssDeviceFd();
}
