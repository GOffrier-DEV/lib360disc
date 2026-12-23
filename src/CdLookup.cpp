#include <xtl.h>
#include <winsockx.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <bearssl.h>
#include <string>
#include <vector>
#include "CdRip.h"

extern "C" {
#include <libavutil/intreadwrite.h>
#include <libavutil/mem.h>
#include <libavutil/base64.h>
#include <libavutil/sha.h>
}

namespace
{
    bool Cancelled(HANDLE stop, HANDLE cancel)
    {
        return WaitForSingleObject(stop, 0) == WAIT_OBJECT_0 ||
               WaitForSingleObject(cancel, 0) == WAIT_OBJECT_0;
    }
    using DiscId = disc360_accuraterip_id;
    bool MatchingAccurateRipRecord(const BYTE* record, unsigned tracks, const DiscId& id)
    {
        return record[0] == tracks && AV_RL32(record + 1) == id.first &&
               AV_RL32(record + 5) == id.second && AV_RL32(record + 9) == id.cddb;
    }
    int ConnectDatabase(SOCKET socketFd, const sockaddr_in& address, HANDLE stop,
                        const char*& failure, int& plainTcpError)
    {
        // XexUtils uses this Xbox-specific option for ordinary Internet TCP.
        const int xboxPlainTcp = 0x5801;
        const BOOL enabled = TRUE;
        plainTcpError = 0;
        if (setsockopt(socketFd, SOL_SOCKET, xboxPlainTcp,
                       reinterpret_cast<const char*>(&enabled), sizeof(enabled)) == SOCKET_ERROR)
        {
            const int error = WSAGetLastError();
            plainTcpError = error;
            failure = error == WSAEACCES ? "console denied Internet socket" : "plain TCP option failed";
            return error;
        }

        u_long nonblocking = 1;
        failure = "nonblocking setup failed";
        if (ioctlsocket(socketFd, FIONBIO, &nonblocking)) return WSAGetLastError();
        failure = "TCP connect failed";
        if (!connect(socketFd, reinterpret_cast<const sockaddr*>(&address), sizeof(address))) return 0;
        int error = WSAGetLastError();
        if (error != WSAEWOULDBLOCK && error != WSAEINPROGRESS) return error;

        // A writable Xbox socket can still be unconnected. Confirm the peer
        // before handing the socket to BearSSL.
        const DWORD start = GetTickCount();
        while (GetTickCount() - start < 8000 && WaitForSingleObject(stop, 50) == WAIT_TIMEOUT)
        {
            sockaddr_in peer = {};
            int length = sizeof(peer);
            if (!getpeername(socketFd, reinterpret_cast<sockaddr*>(&peer), &length)) return 0;
            error = WSAGetLastError();
            if (error != WSAENOTCONN && error != WSAEWOULDBLOCK && error != WSAEINPROGRESS)
                return error;
        }
        return WSAETIMEDOUT;
    }

    const char accurateRipHost[] = "www.accuraterip.com";
    const char tooLarge[] = "invalid HTTPS content length";
    const char musicBrainzHost[] = "musicbrainz.org";
    const char gnudbHost[] = "gnudb.gnudb.org";
    const char coverArtHost[] = "coverartarchive.org";
    const char cueToolsHost[] = "db.cue.tools"; // db.cuetools.net under the name its certificate has

    volatile LONG wrongClock; // The last server's certificate wasn't valid at the console's time.

    struct TlsSocket
    {
        SOCKET socket;
        HANDLE stop, cancel;
        DWORD start, opened;
        int& error;
        unsigned sent, received;
    };

    int TransferTls(TlsSocket& io, void* buffer, size_t length, bool writing)
    {
        while (!Cancelled(io.stop, io.cancel) && GetTickCount() - io.start < 15000 &&
               GetTickCount() - io.opened < 60000) // .. and a minute for all of it is too long as well.
        {
            char* bytes = static_cast<char*>(buffer);
            const int count = writing ? send(io.socket, bytes, int(length), 0)
                                      : recv(io.socket, bytes, int(length), 0);
            if (count > 0)
            {
                (writing ? io.sent : io.received) += count;
                io.start = GetTickCount();              // 15 seconds without anything are too long, not a slow server.
                return count;
            }
            if (count == 0)
            {
                io.error = WSAECONNRESET;
                return -1;
            }
            const int error = WSAGetLastError();
            if (error == WSAEWOULDBLOCK)
            {
                Sleep(10);
                continue;
            }
            io.error = error;
            return -1;
        }
        if (!Cancelled(io.stop, io.cancel)) io.error = WSAETIMEDOUT;
        return -1;
    }

    int ReadTls(void* context, unsigned char* buffer, size_t length)
    {
        return TransferTls(*static_cast<TlsSocket*>(context), buffer, length, false);
    }

    int WriteTls(void* context, const unsigned char* buffer, size_t length)
    {
        return TransferTls(*static_cast<TlsSocket*>(context), const_cast<unsigned char*>(buffer), length, true);
    }

    struct DatabaseTls
    {
        br_ssl_client_context client;
        br_x509_minimal_context validator;
        unsigned char buffer[BR_SSL_BUFSIZE_BIDI];
    };

    int ReadDatabaseHttps(TlsSocket& socket, const char* host, const char* request, char* response, int capacity,
                          const char*& failure)
    {
        // ISRG Root YR, the CA above Let's Encrypt YR1 in AccurateRip's chain.
        static unsigned char dn[] =
            "\x30\x2e\x31\x0b\x30\x09\x06\x03\x55\x04\x06\x13\x02" "US"
            "\x31\x0d\x30\x0b\x06\x03\x55\x04\x0a\x13\x04" "ISRG"
            "\x31\x10\x30\x0e\x06\x03\x55\x04\x03\x13\x07" "Root YR";
        static unsigned char exponent[] = {1, 0, 1};
        static const char modulusHex[] =
            "dbc626737bf024c97562f7f9e19fb0b3794eb34126cf951fd8515ea45bc31bbd"
            "b06362074043d5f70ec5b494402248335c44d770dbfb90b0d70d2cd04058b2fb"
            "883ffea3a05d30f1cb8899b811d4e1a061b490e0ea7323e0c6f121ae4e5704"
            "f3bdce092fa4877b2b968eaf978dcce4e260e007a8d6c7c7a7a913243a088850"
            "4d24063e38a7d7fc552f60aba18d3fa7a38f659aa9aea52048e4f901422aab10"
            "6b56539bb153f7105871aef234a3141ce766abdb34f2cc5cc2c5c426f75937eb"
            "2415d78eabd61bebf86e3cf18e3780b4e954eea6ab443bcd3b202e4182e59fdd"
            "3833e7da2b1f219cb0a9275e59a9a12070d958fbd30c59c0b9caf2f60368f7"
            "97dfb66ee820657f9d384f75cd898875ac13bd266e56f95b46b0252f1201ea9c"
            "0c0639de5c28d843cfb70420a3b2c6d2369654de14dc0437617c09440e562bea"
            "911ab6731d9834f906a9ca0bdd9b7741213357db2c78a82dc70b0ae89ebd3f19"
            "90f859aeaecc8a2ee035701c504011f3e97361a97ef734e0ec2e4300bc9539e1"
            "bf0aa7d100c9f52921c247435203a3fcb67fe619196709cb79aed5422e757249"
            "5a54e87d6a1a0dc38133aeb247fc79a85332261b2397b33c998ee5eaed6a5b"
            "24435bada7be3e783cbdd8f2387ed1ca4dbabd216847e1864a8775a724422dfa"
            "842f95865b63cb6912ba0aac507a3c51b3ac9203472b6ce07aafb87e764458f6ceffc1";
        unsigned char modulus[(sizeof(modulusHex) - 1) / 2];
        for (size_t i = 0; i < sizeof(modulus); ++i)
        {
            unsigned value = 0;
            for (unsigned j = 0; j < 2; ++j)
            {
                const char digit = modulusHex[2 * i + j];
                value = value * 16 + digit - (digit >= 'a' ? 'a' - 10 : '0');
            }
            modulus[i] = static_cast<unsigned char>(value);
        }
        br_x509_trust_anchor anchors[2] = {};
        br_x509_trust_anchor& anchor = anchors[0];
        unsigned anchorCount = 1;
        anchor.dn.data = dn;
        anchor.dn.len = sizeof(dn) - 1;
        anchor.flags = BR_X509_TA_CA;
        anchor.pkey.key_type = BR_KEYTYPE_RSA;
        anchor.pkey.key.rsa.n = modulus;
        anchor.pkey.key.rsa.nlen = sizeof(modulus);
        anchor.pkey.key.rsa.e = exponent;
        anchor.pkey.key.rsa.elen = sizeof(exponent);
        unsigned char serviceDn[140], serviceKey[526];
        const char* encodedDn = NULL;
        const char* encodedKey = NULL;
        if (!strcmp(host, musicBrainzHost))
        {
            // DigiCert Global Root G2, the trust anchor for MusicBrainz.
            encodedDn = "MGExCzAJBgNVBAYTAlVTMRUwEwYDVQQKEwxEaWdpQ2VydCBJbmMxGTAXBgNVBAsTEHd3dy5kaWdpY2VydC5jb20xIDAeBgNVBAMTF0RpZ2lDZXJ0IEdsb2JhbCBSb290IEcy";
            encodedKey = "MIIBCgKCAQEAuzfNNNx7a8myaJCtSnX/RrohCgiN9RlUyfuI2/Ou8jqJkTx65qsGGmvPrC3oXgkkRLpimn7Wo6h+4FR1IAWsULecYxpsMNzaHxmx1x7e/dfgy5SDN67sH0NO3Xss0r0upS/kqbitOtSZpLYl6ZtrAGCSYP9PIUkY92eQq2EGnI/yuum06ZIya7XzV+hdG82MHauVBJVJ8zUtluNJbd134/tJS7SsVQepj5WztCO7TG1F8PapspUwtP1MVYwnSlcUfIKdzXOS0xZKBgyMUNGPHgm+F6HmIcr9g+UQvIOlCsRnKPZzFBQ9RnbDhxSJITRNrw9FDKZJobq7nMWxM4MphQIDAQAB";
        }
        else if (!strcmp(host, coverArtHost) || !strcmp(host, gnudbHost) || !strcmp(host, cueToolsHost))
        {
            // ISRG Root X1, above the cross-signed X2 in the Cover Art Archive chain.
            encodedDn = "ME8xCzAJBgNVBAYTAlVTMSkwJwYDVQQKEyBJbnRlcm5ldCBTZWN1cml0eSBSZXNlYXJjaCBHcm91cDEVMBMGA1UEAxMMSVNSRyBSb290IFgx";
            encodedKey = "MIICCgKCAgEAregkc/QUN/ObnitXKByHvty33ziQjG485legePd1wqL+9Wpu9gBPKNveaIZsRJO2sWP9FBJrvx/S6jGbIX7RMzy6SPXded+zuP8S8SGaS8GKhnFpSmZmbI9+PHC/rSkiBvPkwOaAruJLj7eZfpQDn9NHl3yZSCNT6DiuTwpvgy7RSVeMgHS22i/QOI17A3AhG3XyMDz6j67d2mOr6xZPwo4RS37PC+j/tXcu9LJ7SuBMEiUMcI0DKaDhUyTsE9nuGb8Qs0qMP4mjYVHerIcHlPRjcewu4m9bmIHhiVw0eWx27zuQYnnm26SaLybF0BDhDt7ZEI4W+7f3qPfH5QIHmI82CJXn4jeWDTZ1nvsOcrEdm7wD+UkF2IHdBbQq1kHprAF2lQoP2N/VvRIfNS8oF2zSmMGoCWR3bkc3us6sWV5onX9y1onFBkEpPlk+3Sb1JMkRp1qjTEAfRqGZtac6UW6GO559cqcSBXhZ7T5ReBULA4+N0C8Fsj57ShxLcwUS/Mbq4FATfEOTdLPKdOeOHwEI0DDUW3E2tAe6wTAwXEi3gjuYpn1giqKjKYLMur2DBBuigwNBodYF8RvCtvCofIY7RqhIKojcdpp2vx9qpT0Zj+s482TeyCsNCij/99viFULUItAnXeF5/hjncIitTubZizrG3SdRbv+8ZPUzQ08CAwEAAQ==";
        }
        else if (strcmp(host, accurateRipHost))
        {
            // Go Daddy Root G2 for the archive.org image redirects.
            encodedDn = "MIGDMQswCQYDVQQGEwJVUzEQMA4GA1UECBMHQXJpem9uYTETMBEGA1UEBxMKU2NvdHRzZGFsZTEaMBgGA1UEChMRR29EYWRkeS5jb20sIEluYy4xMTAvBgNVBAMTKEdvIERhZGR5IFJvb3QgQ2VydGlmaWNhdGUgQXV0aG9yaXR5IC0gRzI=";
            encodedKey = "MIIBCgKCAQEAv3FiCPH6WTT3G8kYo/eASVjpIoMTpsUgQwE7hPHmhUmfJ+r2hBtOoLTbcJjHMgGxBT4HTu70+k8vWTAi56sZVmvigAf88xZ1gDlRe+X5NbZ0TqmNghPktj+pA4P6or6KFWp/3gvDthkUBcrqw6gElDtGfDIN8wBmIsiNaW02jBEYt9OyHGC0OPoCjM7T3UYH3go+6118yHz7sCtTpJJiaVElBWEaRIGMLKlDliPfrDqBmg4pxRyp6V0etp6eMAo5zvGIgPtLXcwy7IViQyU0AlYnAZG0O3AqP26x6JyIAX2f1PnbU21gnb8s51iruF9G/M7EGwM8CetJMVxpRrPgRwIDAQAB";
        }
        if (encodedDn)
        {
            const int dnSize = av_base64_decode(serviceDn, encodedDn, sizeof(serviceDn));
            const int keySize = av_base64_decode(serviceKey, encodedKey, sizeof(serviceKey));
            if (dnSize <= 0 || (keySize != 270 && keySize != 526)) return 0;
            anchor.dn.data = serviceDn;
            anchor.dn.len = dnSize;
            anchor.pkey.key.rsa.n = serviceKey + 9;
            anchor.pkey.key.rsa.nlen = keySize - 14;
        }

        unsigned char x2Dn[81], x2Key[97];
        if (strcmp(host, accurateRipHost) && strcmp(host, musicBrainzHost))
        {
            // Some Internet Archive image servers use Let's Encrypt rather than Go Daddy.
            const int dnSize = av_base64_decode(x2Dn,
                "ME8xCzAJBgNVBAYTAlVTMSkwJwYDVQQKEyBJbnRlcm5ldCBTZWN1cml0eSBSZXNlYXJjaCBHcm91cDEVMBMGA1UEAxMMSVNSRyBSb290IFgy",
                sizeof(x2Dn));
            const int keySize = av_base64_decode(x2Key,
                "BM2b1Z+AgwrsCUrzFko+XM93rN5nBQ0dB7bcFvtaixTb4nFgxLpFlRGJjuoG3/cqFhykucXFMuAD4B6CGDiL10XYCmpu5gB3+wJRfSLYCm6aW3ff8PpB7DncdcpoBwwf6g==",
                sizeof(x2Key));
            if (dnSize != sizeof(x2Dn) || keySize != sizeof(x2Key)) return 0;
            br_x509_trust_anchor& x2 = anchors[anchorCount++];
            x2.dn.data = x2Dn;
            x2.dn.len = dnSize;
            x2.flags = BR_X509_TA_CA;
            x2.pkey.key_type = BR_KEYTYPE_EC;
            x2.pkey.key.ec.curve = BR_EC_secp384r1;
            x2.pkey.key.ec.q = x2Key;
            x2.pkey.key.ec.qlen = keySize;
        }
        DatabaseTls* tls = static_cast<DatabaseTls*>(malloc(sizeof(DatabaseTls)));
        failure = "out of memory";
        if (!tls) return 0;
        br_ssl_client_init_full(&tls->client, &tls->validator, anchors, anchorCount);
        br_ssl_engine_set_buffer(&tls->client.eng, tls->buffer, sizeof(tls->buffer), 1);
        FILETIME now;
        GetSystemTimeAsFileTime(&now);
        const uint64_t seconds = ((uint64_t(now.dwHighDateTime) << 32) | now.dwLowDateTime) / 10000000;
        br_x509_minimal_set_time(&tls->validator, uint32_t(seconds / 86400 + 584754),
                                 uint32_t(seconds % 86400));
        unsigned char seed[32] = {};
        const int seedError = XNetRandom(seed, sizeof(seed));
        if (!seedError) br_ssl_engine_inject_entropy(&tls->client.eng, seed, sizeof(seed));
        SecureZeroMemory(seed, sizeof(seed));
        failure = "TLS setup failed";
        int size = 0;
        if (!seedError && br_ssl_client_reset(&tls->client, host, 0))
        {
            br_sslio_context io;
            br_sslio_init(&io, &tls->client.eng, ReadTls, &socket, WriteTls, &socket);
            failure = "TLS handshake failed";
            const int written = br_sslio_write_all(&io, request, strlen(request));
            if (!written) failure = "HTTPS send failed";
            if (!written && !br_sslio_flush(&io))
            {
                failure = "incomplete HTTPS response";
                int expected = 0;
                bool untilClose = false; // Its scripts give no length; the caller looks for the end of the XML.
                while (size < capacity)
                {
                    const int count = br_sslio_read(&io, response + size, capacity - size);
                    if (count <= 0) break;
                    size += count;
                    response[size] = '\0';
                    if (!expected && !untilClose)
                    {
                        const char* body = strstr(response, "\r\n\r\n");
                        if (!body) continue;
                        const char* status = strchr(response, ' ');
                        if (!status || strncmp(response, "HTTP/", 5)) break;
                        if (atoi(status + 1) != 200)
                            expected = int(body + 4 - response);
                        else
                        {
                            const char* header = strstr(response, "\r\n") + 2;
                            while (header < body && _strnicmp(header, "Content-Length:", 15))
                                header = strstr(header, "\r\n") + 2;
                            if (header >= body && !strcmp(host, cueToolsHost))
                            {
                                untilClose = true;
                                continue;
                            }
                            if (header >= body)
                            {
                                failure = "missing HTTPS content length";
                                break;
                            }
                            char* end;
                            const unsigned long length = strtoul(header + 15, &end, 10);
                            const int headerSize = int(body + 4 - response);
                            if (end == header + 15 || *end != '\r' || length > unsigned(capacity - headerSize))
                            {
                                failure = tooLarge;
                                break;
                            }
                            expected = headerSize + int(length);
                        }
                    }
                    if (!untilClose && size >= expected)
                    {
                        wrongClock = 0;
                        free(tls);
                        return expected;
                    }
                }
                if (untilClose)
                {
                    wrongClock = 0;
                    free(tls);
                    return size;
                }
            }
            if (!socket.error) socket.error = br_ssl_engine_last_error(&tls->client.eng);
            if (br_ssl_engine_last_error(&tls->client.eng) == BR_ERR_X509_EXPIRED)
            {
                failure = "certificate not valid at the console's time";
                wrongClock = 1;
            }
            if (socket.error == WSAETIMEDOUT && socket.sent && !socket.received)
                failure = "no TLS reply after ClientHello";
        }
        free(tls);
        return 0;
    }

    int GetDatabase(const char* host, const char* request, char* response, int capacity, HANDLE stop, HANDLE cancel,
                    const char*& failure, int& socketError)
    {
        XNetStartupParams params = {};
        params.cfgSizeOfStruct = sizeof(params);
        params.cfgFlags = XNET_STARTUP_BYPASS_SECURITY;
        failure = "network startup failed";
        if (XNetStartup(&params)) return 0;
        WSADATA data;
        if (WSAStartup(MAKEWORD(2, 2), &data))
        {
            XNetCleanup();
            return 0;
        }
        // Give XNet time to acquire its title address before opening the socket.
        XNADDR titleAddress = {};
        const DWORD start = GetTickCount();
        DWORD addressStatus = XNetGetTitleXnAddr(&titleAddress);
        while (addressStatus == XNET_GET_XNADDR_PENDING && GetTickCount() - start < 6000 &&
               WaitForSingleObject(stop, 100) == WAIT_TIMEOUT)
            addressStatus = XNetGetTitleXnAddr(&titleAddress);
        if (addressStatus == XNET_GET_XNADDR_PENDING || (!titleAddress.ina.s_addr && !(addressStatus & XNET_GET_XNADDR_PPPOE)) || Cancelled(stop, cancel))
        {
            failure = "no network address";
            WSACleanup();
            XNetCleanup();
            return 0;
        }
        WSAEVENT event = WSACreateEvent();
        XNDNS* dns = NULL;
        SOCKET socketFd = INVALID_SOCKET;
        int size = 0;
        failure = "DNS lookup failed or timed out";
        if (event != WSA_INVALID_EVENT && !XNetDnsLookup(host, event, &dns))
        {
            HANDLE events[] = {event, stop, cancel};
            if (WaitForMultipleObjects(stop == cancel ? 2 : 3, events, FALSE, 5000) == WAIT_OBJECT_0 &&
                !dns->iStatus && dns->cina)
            {
                failure = "server connection failed";
                sockaddr_in address = {};
                address.sin_family = AF_INET;
                address.sin_port = htons(443);
                int plainTcpError = 0;
                for (int i = 0; i < dns->cina && !Cancelled(stop, cancel); ++i)
                {
                    address.sin_addr = dns->aina[i];
                    failure = "socket creation failed";
                    socketFd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                    socketError = socketFd == INVALID_SOCKET ? WSAGetLastError() :
                        ConnectDatabase(socketFd, address, stop, failure, plainTcpError);
                    if (!socketError) break;
                    if (!Cancelled(stop, cancel))
                    {
                        char localIp[16] = {};
                        char remoteIp[16] = {};
                        XNetInAddrToString(titleAddress.ina, localIp, sizeof(localIp));
                        XNetInAddrToString(address.sin_addr, remoteIp, sizeof(remoteIp));
                        char message[192];
                        sprintf_s(message, sizeof(message),
                                  "%s TCP %s -> %s:443: %s (%d), XNet flags=0x%08X, TCP override=%d",
                                  host, localIp, remoteIp, failure, socketError, unsigned(addressStatus), plainTcpError);
                        LogCdDiagnostic(message);
                    }
                    if (socketFd != INVALID_SOCKET) closesocket(socketFd);
                    socketFd = INVALID_SOCKET;
                }
                if (socketFd != INVALID_SOCKET && !Cancelled(stop, cancel))
                {
                    TlsSocket io = {socketFd, stop, cancel, GetTickCount(), GetTickCount(), socketError, 0, 0};
                    size = ReadDatabaseHttps(io, host, request, response, capacity, failure);
                    if (!size && !Cancelled(stop, cancel))
                    {
                        char message[192];
                        sprintf_s(message, sizeof(message),
                                  "%s %u.%u.%u.%u:443: %s (%d), TCP override=%d, TLS sent=%u received=%u",
                                  host, unsigned(address.sin_addr.S_un.S_un_b.s_b1),
                                  unsigned(address.sin_addr.S_un.S_un_b.s_b2),
                                  unsigned(address.sin_addr.S_un.S_un_b.s_b3),
                                  unsigned(address.sin_addr.S_un.S_un_b.s_b4), failure, socketError,
                                  plainTcpError, io.sent, io.received);
                        LogCdDiagnostic(message);
                    }
                }
            }
        }
        if (socketFd != INVALID_SOCKET) closesocket(socketFd);
        if (dns) XNetDnsRelease(dns);
        if (event != WSA_INVALID_EVENT) WSACloseEvent(event);
        WSACleanup();
        XNetCleanup();
        return size;
    }

}
namespace
{
    void FetchPreview(CdCoverPreview& preview, HANDLE stop, const char (*ids)[37], unsigned count);

    // Waiting between requests, during which the covers asked for are fetched
    struct LookupPause
    {
        HANDLE stop;
        CdCoverPreview* preview;
        const char (*ids)[37];
        const unsigned* count;

        bool Wait(DWORD milliseconds) // False: cancelled
        {
            const DWORD start = GetTickCount();
            for (;;)
            {
                const DWORD gone = GetTickCount() - start;
                HANDLE events[] = {stop, preview ? preview->request : NULL};
                const DWORD event = WaitForMultipleObjects(preview ? 2 : 1, events, FALSE,
                                                           gone < milliseconds ? milliseconds - gone : 0);
                if (event != WAIT_OBJECT_0 + 1) return event == WAIT_TIMEOUT;
                FetchPreview(*preview, stop, ids, *count);
            }
        }
    };

    // What the databases have said, for DISC360_LOOKUP_KEEP. Only the one lookup that can be open touches these.
    struct Answer { Answer* next; int size; char* request; char* response; };
    Answer* answers;
    DWORD lastRequest;
    bool requested;

    void KeepAnswer(const char* request, const char* response, int size)
    {
        const size_t length = strlen(request) + 1;
        Answer* answer = static_cast<Answer*>(malloc(sizeof(Answer) + length + size + 1));
        if (!answer) return;
        answer->request = reinterpret_cast<char*>(answer + 1);
        answer->response = answer->request + length;
        answer->size = size;
        memcpy(answer->request, request, length);
        memcpy(answer->response, response, size + 1);
        answer->next = answers;
        answers = answer;
    }

    int KeptAnswer(const char* request, char* response, int capacity)
    {
        for (const Answer* answer = answers; answer; answer = answer->next)
            if (answer->size <= capacity && !strcmp(answer->request, request))
            {
                memcpy(response, answer->response, answer->size + 1);
                return answer->size;
            }
        return 0;
    }

    // One request a second at most. A busy server (503) is asked again after growing pauses: five times in
    // 16 seconds, or three times in 3 when there is something else to go by. The pauses go to the covers.
    int AskMusicBrainz(const char* request, char* response, int capacity, HANDLE stop, bool keep, bool patient,
                       LookupPause& idle, const char*& failure, int& error)
    {
        if (const int size = KeptAnswer(request, response, capacity)) return size;
        DWORD pause = 1100;
        for (unsigned attempt = 0;; ++attempt)
        {
            const DWORD since = GetTickCount() - lastRequest;
            if (requested && since < 1100 && !idle.Wait(1100 - since)) break;
            error = 0;
            const int size = GetDatabase(musicBrainzHost, request, response, capacity, stop, stop, failure, error);
            lastRequest = GetTickCount();
            requested = true;
            response[size] = '\0';
            const char* code = strchr(response, ' ');
            const int status = code ? atoi(code + 1) : 0;
            if ((status != 503 && status != 429) || attempt == (patient ? 4u : 2u))
            {
                if (keep && (status == 200 || status == 404)) KeepAnswer(request, response, size);
                return size;
            }
            DWORD wait = pause;
            for (const char* line = response; (line = strstr(line, "\r\n")) != NULL;)
            {
                line += 2;
                if (!_strnicmp(line, "Retry-After:", 12)) wait = max(wait, DWORD(min(atoi(line + 12), 10)) * 1000);
            }
            if (!idle.Wait(wait)) break;
            pause *= 2;
        }
        failure = "cancelled";
        response[0] = '\0';
        return 0;
    }

    void AppendTag(std::string& list, const char* value)
    {
        if (!*value) return;
        if (!list.empty()) list += "; ";
        list += value;
    }

    // Room for a server's answer. The largest blocks of a lookup: without memory there is no answer, not the end of the program.
    struct AnswerBuffer
    {
        explicit AnswerBuffer(int capacity) : size(capacity), text(static_cast<char*>(malloc(capacity + 1))) {}
        ~AnswerBuffer() { free(text); }
        char* data() const { return text; }

        const int size;

    private:
        AnswerBuffer(const AnswerBuffer&);
        char* const text;
    };

    // Reads in place: strings are decoded where they are, so the text has to stay as long as this.
    struct MetadataJson
    {
        struct Token { const char* text; unsigned end; char kind; }; // The text of a number ends at what follows it.
        struct TokenList
        {
            TokenList() : items(NULL), count(0), room(0) {}
            ~TokenList() { free(items); }
            Token& operator[](size_t i) { return items[i]; }
            const Token& operator[](size_t i) const { return items[i]; }
            size_t size() const { return count; }
            bool empty() const { return !count; }
            void clear() { count = 0; }
            bool Add(const Token& token)
            {
                if (count == room)
                {
                    const size_t more = room ? room * 2 : 1024;
                    Token* moved = static_cast<Token*>(realloc(items, more * sizeof(Token)));
                    if (!moved) return false;
                    items = moved;
                    room = more;
                }
                items[count++] = token;
                return true;
            }

        private:
            TokenList(const TokenList&);
            Token* items;
            size_t count, room;
        } tokens;

        static void Space(char*& p) { p += strspn(p, " \r\n\t"); }

        static bool Hex(char*& p, unsigned& value)
        {
            value = 0;
            for (unsigned i = 0; i < 4; ++i)
            {
                const char digit = *p;
                if (digit >= '0' && digit <= '9') value = value * 16 + digit - '0';
                else if (digit >= 'a' && digit <= 'f') value = value * 16 + digit - 'a' + 10;
                else if (digit >= 'A' && digit <= 'F') value = value * 16 + digit - 'A' + 10;
                else return false;
                ++p;
            }
            return true;
        }

        // The decoded text is never longer than what stood there.
        static bool String(char*& p)
        {
            char* to = ++p;
            while (*p && *p != '"')
            {
                if (*p != '\\')
                {
                    *to++ = *p++;
                    continue;
                }
                ++p;
                if (!*p) return false;
                const char escape = *p++;
                if (escape == '"' || escape == '\\' || escape == '/') *to++ = escape;
                else if (escape == 'n' || escape == 'r' || escape == 't' || escape == 'b' || escape == 'f')
                    *to++ = ' ';
                else if (escape == 'u')
                {
                    unsigned cp;
                    if (!Hex(p, cp) || !cp) return false;
                    if (cp >= 0xd800 && cp <= 0xdbff)
                    {
                        if (p[0] != '\\' || p[1] != 'u') return false;
                        p += 2;
                        unsigned low;
                        if (!Hex(p, low) || low < 0xdc00 || low > 0xdfff) return false;
                        cp = 0x10000 + ((cp - 0xd800) << 10) + low - 0xdc00;
                    }
                    else if (cp >= 0xdc00 && cp <= 0xdfff) return false;
                    if (cp >= 0x10000) *to++ = char(0xf0 | (cp >> 18));
                    if (cp >= 0x800) *to++ = char((cp >= 0x10000 ? 0x80 : 0xe0) | ((cp >> 12) & 63));
                    if (cp >= 0x80) *to++ = char((cp >= 0x800 ? 0x80 : 0xc0) | ((cp >> 6) & 63));
                    *to++ = char(cp >= 0x80 ? 0x80 | (cp & 63) : cp);
                }
                else return false;
            }
            if (*p != '"') return false;
            ++p;
            *to = '\0';
            return true;
        }

        bool Read(char*& p, unsigned depth)
        {
            Space(p);
            if (!*p || depth > 32 || tokens.size() >= 400000) return false;
            const unsigned index = unsigned(tokens.size());
            const char kind = *p;
            if (!tokens.Add(Token{"", 0, kind})) return false;
            if (kind == '{' || kind == '[')
            {
                ++p;
                Space(p);
                const char close = kind == '{' ? '}' : ']';
                if (*p != close)
                    for (;;)
                    {
                        if (kind == '{')
                        {
                            if (*p != '"' || !Read(p, depth + 1)) return false;
                            Space(p);
                            if (*p != ':') return false;
                            ++p;
                        }
                        if (!Read(p, depth + 1)) return false;
                        Space(p);
                        if (*p != ',') break;
                        ++p;
                        Space(p);
                    }
                if (*p != close) return false;
                ++p;
            }
            else if (kind == '"')
            {
                tokens[index].text = p + 1;
                if (!String(p)) return false;
            }
            else
            {
                const size_t length = strcspn(p, ",]} \r\n\t");
                if (!length) return false;
                tokens[index].text = p;
                p += length;
            }
            tokens[index].end = unsigned(tokens.size());
            return true;
        }

        unsigned Field(unsigned object, const char* key) const
        {
            if (object >= tokens.size() || tokens[object].kind != '{') return unsigned(tokens.size());
            for (unsigned i = object + 1; i + 1 < tokens[object].end; i = tokens[i + 1].end)
                if (!strcmp(tokens[i].text, key)) return i + 1;
            return unsigned(tokens.size());
        }

        const char* Text(unsigned object, const char* key) const
        {
            const unsigned field = Field(object, key);
            return field < tokens.size() && tokens[field].kind == '"' ? tokens[field].text : "";
        }

        std::string Artist(unsigned object) const
        {
            std::string artist;
            const unsigned credits = Field(object, "artist-credit");
            if (credits < tokens.size() && tokens[credits].kind == '[')
                for (unsigned i = credits + 1; i < tokens[credits].end; i = tokens[i].end)
                {
                    artist += Text(i, "name");
                    artist += Text(i, "joinphrase");
                }
            return artist;
        }

        unsigned Number(unsigned object, const char* key) const
        {
            const unsigned field = Field(object, key);
            return field < tokens.size() ? unsigned(strtoul(tokens[field].text, NULL, 10)) : 0;
        }

        bool Array(unsigned index) const
        {
            return index < tokens.size() && tokens[index].kind == '[';
        }

        std::string List(unsigned array, const char* field = NULL) const
        {
            std::string list;
            if (Array(array))
                for (unsigned i = array + 1; i < tokens[array].end; i = tokens[i].end)
                    AppendTag(list, field ? Text(i, field) :
                              tokens[i].kind == '"' ? tokens[i].text : "");
            return list;
        }
    };

    void CopyTag(char* output, size_t size, const char* text)
    {
        size_t length = min(strlen(text), size - 1);
        while (length && (BYTE(text[length]) & 0xc0) == 0x80) --length;
        memcpy(output, text, length);
        output[length] = '\0';
    }

    // Of a list ("; ") that is too long the last entries are left out: half an identifier is a wrong one.
    void CopyList(char* output, size_t size, const std::string& list)
    {
        CopyTag(output, size, list.c_str());
        size_t end = strlen(output);
        if (!end || end == list.size() || !list.compare(end, 2, "; ")) return;
        end = list.rfind("; ", end - 1);
        if (end != std::string::npos) output[end] = '\0'; // One alone is cut
    }

    void ArtistTags(const MetadataJson& json, unsigned object, char* ids, char* names, char* sort)
    {
        std::string idList, nameList, sorted;
        const unsigned credits = json.Field(object, "artist-credit");
        if (json.Array(credits))
            for (unsigned i = credits + 1; i < json.tokens[credits].end; i = json.tokens[i].end)
            {
                const unsigned artist = json.Field(i, "artist");
                AppendTag(idList, json.Text(artist, "id"));
                AppendTag(nameList, json.Text(i, "name"));
                const char* sortName = json.Text(artist, "sort-name");
                sorted += *sortName ? sortName : json.Text(i, "name");
                sorted += json.Text(i, "joinphrase");
            }
        CopyList(ids, 256, idList);
        if (names) CopyList(names, 256, nameList);
        CopyTag(sort, 256, sorted.c_str());
    }

    bool ReleaseId(const char* id)
    {
        if (strlen(id) != 36) return false;
        for (unsigned i = 0; i < 36; ++i)
            if ((i == 8 || i == 13 || i == 18 || i == 23) ? id[i] != '-' :
                !strchr("0123456789abcdef", id[i]))
                return false;
        return true;
    }

    const char* NormalizedBarcode(const char* code)
    {
        const size_t length = strlen(code);
        if ((length != 12 && length != 13 && length != 14) ||
            strspn(code, "0123456789") != length) return "";
        unsigned sum = 0;
        for (size_t i = 0; i < length; ++i)
            sum += unsigned(code[length - 1 - i] - '0') * (i % 2 ? 3 : 1);
        if (!sum || sum % 10) return "";
        while (*code == '0') ++code;
        return code;
    }

    enum EvidenceMatch { Unspecified, Agreement, Conflict };

    bool ValidIsrc(const char* value)
    {
        if (strlen(value) != 12 || strspn(value + 5, "0123456789") != 7) return false;
        const char alphabet[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
        return strspn(value, alphabet) == 12 && strcmp(value, "000000000000");
    }

    EvidenceMatch MatchEvidence(const MetadataJson& json, unsigned release, unsigned tracks,
                                const disc360_cd_lookup_evidence& evidence)
    {
        const char* mcn = NormalizedBarcode(evidence.mcn);
        const char* barcode = NormalizedBarcode(json.Text(release, "barcode"));
        const bool barcodeKnown = *mcn && *barcode;
        if (barcodeKnown && strcmp(mcn, barcode)) return Conflict;
        if (evidence.isrc_track && ValidIsrc(evidence.isrc))
        {
            for (unsigned t = tracks + 1; t < json.tokens[tracks].end; t = json.tokens[t].end)
            {
                if (json.Number(t, "position") != evidence.isrc_track) continue;
                const unsigned isrcs = json.Field(json.Field(t, "recording"), "isrcs");
                bool isrcKnown = false;
                if (json.Array(isrcs))
                    for (unsigned i = isrcs + 1; i < json.tokens[isrcs].end; i = json.tokens[i].end)
                    {
                        const auto& value = json.tokens[i];
                        if (value.kind != '"' || !ValidIsrc(value.text)) continue;
                        isrcKnown = true;
                        if (!_stricmp(evidence.isrc, value.text)) return Agreement;
                    }
                if (isrcKnown) return Conflict;
                break;
            }
        }
        return barcodeKnown ? Agreement : Unspecified;
    }

    struct RecordingCredits
    {
        std::string composer, lyricist, producer, performer, writer;

        void Read(const MetadataJson& json, unsigned object, bool followWorks)
        {
            const unsigned relations = json.Field(object, "relations");
            if (!json.Array(relations)) return;
            for (unsigned i = relations + 1; i < json.tokens[relations].end; i = json.tokens[i].end)
            {
                const char* type = json.Text(i, "type");
                const char* name = json.Text(json.Field(i, "artist"), "name");
                if (!strcmp(type, "composer")) AppendTag(composer, name);
                else if (!strcmp(type, "lyricist")) AppendTag(lyricist, name);
                else if (!strcmp(type, "writer")) AppendTag(writer, name);
                else if (!strcmp(type, "producer")) AppendTag(producer, name);
                else if (*name && (!strcmp(type, "instrument") || !strcmp(type, "vocal") ||
                                   !strcmp(type, "performer") || !strcmp(type, "performing orchestra") ||
                                   !strcmp(type, "programming")))
                {
                    auto roles = json.List(json.Field(i, "attributes"));
                    if (roles.empty()) roles = type;
                    AppendTag(performer, (std::string(name) + " (" + roles + ")").c_str());
                }
                if (followWorks) Read(json, json.Field(i, "work"), false);
            }
        }
    };

    void ReadRecordingCredits(CdMetadata& metadata, HANDLE stop, bool keep)
    {
        LookupPause idle = {stop, NULL, NULL, NULL};
        if (!ReleaseId(metadata.releaseId)) return;
        char request[512];
        sprintf_s(request, sizeof(request),
            "GET /ws/2/release/%s?fmt=json&inc=recordings+recording-level-rels+work-level-rels+artist-rels+work-rels HTTP/1.0\r\n"
            "Host: musicbrainz.org\r\nUser-Agent: " DISC360_USER_AGENT "\r\n"
            "Accept: application/json\r\nConnection: close\r\n\r\n", metadata.releaseId);
        const AnswerBuffer response(4 * 1024 * 1024); // All discs of the release are in it.
        metadata.incomplete = true;
        if (!response.data()) return;
        const char* failure = NULL;
        int error = 0;
        const int size = AskMusicBrainz(request, response.data(), response.size, stop, keep, false, idle,
                                        failure, error);
        response.data()[size] = '\0';
        const char* status = strchr(response.data(), ' ');
        char* body = strstr(response.data(), "\r\n\r\n");
        if (status && atoi(status + 1) == 404) return;
        metadata.incomplete = !failure || strcmp(failure, tooLarge); // That one stays so.
        if (!body || !status || atoi(status + 1) != 200) return;
        metadata.incomplete = false; // Asking again would bring the same.
        body += 4;
        MetadataJson json;
        if (!json.Read(body, 0)) return;
        const unsigned media = json.Field(0, "media");
        if (!json.Array(media)) return;
        for (unsigned m = media + 1; m < json.tokens[media].end; m = json.tokens[m].end)
        {
            if (json.Number(m, "position") != metadata.discNumber) continue;
            const unsigned tracks = json.Field(m, "tracks");
            if (!json.Array(tracks)) return;
            for (unsigned i = tracks + 1; i < json.tokens[tracks].end; i = json.tokens[i].end)
            {
                const unsigned position = json.Number(i, "position");
                if (!position || position > DISC360_MAX_TRACKS) continue;
                auto& track = metadata.tracks[position - 1];
                const unsigned recording = json.Field(i, "recording");
                if (!*track.recording_id || strcmp(track.recording_id, json.Text(recording, "id"))) continue;
                RecordingCredits credits;
                credits.Read(json, recording, true);
                CopyList(track.composers, sizeof(track.composers), credits.composer);
                CopyList(track.lyricists, sizeof(track.lyricists), credits.lyricist);
                CopyList(track.producers, sizeof(track.producers), credits.producer);
                CopyList(track.performers, sizeof(track.performers), credits.performer);
                CopyList(track.writers, sizeof(track.writers), credits.writer);
            }
            return;
        }
    }

    // missing: the server says that there is none, or has something that is no use. All else may work another time.
    void DownloadCover(const char* release, HANDLE stop, BYTE*& cover, unsigned& coverSize,
                       bool& coverPng, unsigned pixels, bool* missing = NULL)
    {
        if (!ReleaseId(release)) return;
        char host[128], path[512];
        strcpy_s(host, sizeof(host), coverArtHost);
        if (pixels)
            sprintf_s(path, sizeof(path), "/release/%s/front-%u", release, pixels);
        else
            sprintf_s(path, sizeof(path), "/release/%s/front", release);
        const unsigned maxImageBytes = pixels == 250 ? 768 * 1024 : 8 * 1024 * 1024;
        const int capacity = maxImageBytes + 16 * 1024; // Allow room for HTTP headers.
        BYTE* buffer = static_cast<BYTE*>(malloc(capacity + 1));
        if (!buffer) return;
        char* response = reinterpret_cast<char*>(buffer);
        for (unsigned redirect = 0; redirect < 4 && !Cancelled(stop, stop); ++redirect)
        {
            char request[768];
            sprintf_s(request, sizeof(request),
                      "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: " DISC360_USER_AGENT "\r\n"
                      "Accept: image/jpeg, image/png\r\nConnection: close\r\n\r\n", path, host);
            const char* failure = "network startup failed";
            int error = 0;
            const int size = GetDatabase(host, request, response, capacity, stop, stop, failure, error);
            response[size] = '\0';
            const char* code = strchr(response, ' ');
            const char* body = strstr(response, "\r\n\r\n");
            if (missing && !size && !strcmp(failure, tooLarge)) *missing = true;
            if (!code || !body) break;
            const int status = atoi(code + 1);
            if (status == 200)
            {
                body += 4;
                const unsigned length = unsigned(response + size - body);
                const char* header = strstr(response, "\r\n") + 2;
                while (header < body && _strnicmp(header, "Content-Length:", 15)) header = strstr(header, "\r\n") + 2;
                if (header < body && length < unsigned(atoi(header + 15))) break;      // It broke off.
                const bool jpeg = length >= 3 && BYTE(body[0]) == 0xff && BYTE(body[1]) == 0xd8 &&
                                  BYTE(body[2]) == 0xff;
                const bool png = length >= 8 && !memcmp(body, "\x89PNG\r\n\x1a\n", 8);
                if (length > maxImageBytes || (!jpeg && !png))
                {
                    if (missing) *missing = true;
                    break;
                }
                memmove(buffer, body, length);
                BYTE* image = static_cast<BYTE*>(realloc(buffer, length));
                cover = image ? image : buffer;
                coverSize = length;
                coverPng = png;
                LogCdDiagnostic("Cover Art Archive front cover cached in RAM");
                return;
            }
            if (missing && status == 404) *missing = true;
            if (status != 301 && status != 302 && status != 303 && status != 307 && status != 308)
                break;
            const char* location = strstr(response, "\r\n") + 2;
            while (location < body && _strnicmp(location, "Location:", 9))
                location = strstr(location, "\r\n") + 2;
            if (location >= body) break;
            location += 9;
            while (*location == ' ' || *location == '\t') ++location;
            if (strncmp(location, "https://", 8)) break;
            location += 8;
            const char* end = strstr(location, "\r\n");
            const char* slash = strchr(location, '/');
            if (!end || !slash || slash >= end || slash - location >= sizeof(host) ||
                end - slash >= sizeof(path)) break;
            const std::string destination(location, slash);
            const size_t length = destination.size();
            if (destination != coverArtHost && destination != "archive.org" &&
                (length <= 12 || destination.compare(length - 12, 12, ".archive.org")))
                break;
            if (destination.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.-") != std::string::npos)
                break;
            bool validPath = true;
            for (const char* p = slash; p < end; ++p)
                if (*p <= ' ' || BYTE(*p) >= 127) validPath = false;
            if (!validPath) break;
            strcpy_s(host, sizeof(host), destination.c_str());
            memcpy(path, slash, end - slash);
            path[end - slash] = '\0';
        }
        free(buffer);
    }
    void FetchCover(CdMetadata& metadata, HANDLE stop)
    {
        // Keep the original for embedding when it fits the extraction limit.
        const unsigned sizes[] = {0, 1200, 500, 250};
        for (unsigned pixels : sizes)
        {
            if (metadata.cover || Cancelled(stop, stop)) break;
            DownloadCover(metadata.releaseId, stop, metadata.cover, metadata.coverSize,
                          metadata.coverPng, pixels);
        }
        if (!metadata.cover && !Cancelled(stop, stop))
            LogCdDiagnostic("Cover Art Archive front cover unavailable");
    }

    // Releases from CUETools' database: <metadata id= album= artist= ..><track name=/>..<label/><release/></metadata>
    struct CtdbXml
    {
        std::string text;

        void Ask(const XboxOpticalDrive::CdAudioProbe& disc, HANDLE stop, bool keep)
        {
            std::string toc;
            char number[16];
            for (unsigned i = 0; i <= disc.audioTracks; ++i)
            {
                sprintf_s(number, sizeof(number), i ? ":%u" : "%u",
                          i < disc.audioTracks ? disc.tracks[i].start : disc.tracks[i - 1].end);
                toc += number;
            }
            const std::string request = std::string("GET /lookup2.php?version=3&ctdb=0&fuzzy=0&metadata=fast&toc=") + toc +
                " HTTP/1.0\r\nHost: db.cue.tools\r\nUser-Agent: " DISC360_USER_AGENT "\r\nConnection: close\r\n\r\n";
            const int capacity = 512 * 1024;
            const AnswerBuffer response(capacity);
            if (!response.data()) return;
            const char* failure = NULL;
            int error = 0, size = KeptAnswer(request.c_str(), response.data(), capacity);
            const bool kept = size != 0;
            if (!kept) size = GetDatabase(cueToolsHost, request.c_str(), response.data(), capacity, stop, stop, failure, error);
            response.data()[size] = '\0';
            const char* code = strchr(response.data(), ' ');
            const char* body = strstr(response.data(), "\r\n\r\n");
            const int status = code ? atoi(code + 1) : 0;
            const bool complete = status == 404 || (status == 200 && body && strstr(body, "</ctdb>"));
            if (complete && keep && !kept) KeepAnswer(request.c_str(), response.data(), size);
            if (complete && status == 200)
            {
                void* room = malloc(size + 64);     // A string can't say that there is no memory for it.
                free(room);
                if (room) text = body + 4;
            }
            LogCdDiagnostic(complete ? "CUETools database answered" : "CUETools database unavailable");
        }

        // The next <metadata, zero at the end
        unsigned Next(unsigned at) const
        {
            const size_t next = text.find("<metadata ", at + 1);
            return next == std::string::npos ? 0 : unsigned(next);
        }

        size_t End(unsigned release) const { return min(text.find("</metadata>", release), text.size()); }

        std::string Attribute(size_t element, const char* name) const
        {
            std::string value;
            const size_t end = min(text.find('>', element), text.size());
            const std::string key = std::string(" ") + name + "=";
            size_t at = text.find(key, element);
            if (at == std::string::npos || at + key.size() >= end) return value;
            at += key.size();
            const char quote = text[at];
            if (quote != '"' && quote != '\'') return value;
            for (++at; at < end && text[at] != quote; ++at)
            {
                static const struct { const char* name; char character; } entities[] = {
                    {"&amp;", '&'}, {"&quot;", '"'}, {"&apos;", '\''}, {"&lt;", '<'}, {"&gt;", '>'}};
                char character = text[at];
                if (character == '&')
                {
                    for (const auto& entity : entities)
                        if (!text.compare(at, strlen(entity.name), entity.name))
                        {
                            character = entity.character;
                            at += strlen(entity.name) - 1;
                            break;
                        }
                    if (!text.compare(at, 2, "&#"))
                    {
                        const bool hex = text[at + 2] == 'x';
                        char* after;
                        const unsigned code = strtoul(text.c_str() + at + (hex ? 3 : 2), &after, hex ? 16 : 10);
                        if (*after == ';' && code >= 32 && code < 0x10000)
                        {
                            if (code >= 0x800) value += char(0xe0 | (code >> 12));
                            if (code >= 0x80) value += char((code >= 0x800 ? 0x80 : 0xc0) | ((code >> 6) & 63));
                            character = char(code >= 0x80 ? 0x80 | (code & 63) : code);
                            at = after - text.c_str();
                        }
                    }
                }
                value += character;
            }
            return value;
        }

        // The element after another within a release, or npos
        size_t Element(const char* name, unsigned release, size_t after) const
        {
            const size_t at = text.find(std::string("<") + name + " ", after + 1);
            return at < End(release) ? at : std::string::npos;
        }

        std::string Of(const char* element, unsigned release, const char* name) const
        {
            const size_t at = Element(element, release, release);
            return at == std::string::npos ? std::string() : Attribute(at, name);
        }

        // A disc it doesn't know: it sends similar ones, with their relevance from 0 to 99.
        bool Similar(unsigned release) const { return !Attribute(release, "relevance").empty(); }

        std::string Date(unsigned release) const
        {
            const std::string date = Of("release", release, "date");
            return date.empty() ? Attribute(release, "year") : date;
        }

        unsigned Tracks(unsigned release) const
        {
            unsigned count = 0;
            for (size_t at = release; (at = Element("track", release, at)) != std::string::npos;) ++count;
            return count;
        }

        void Fill(unsigned release, CdMetadata& metadata) const
        {
            const auto copy = [](char* to, size_t size, const std::string& from) { CopyTag(to, size, from.c_str()); };
            copy(metadata.releaseId, sizeof(metadata.releaseId), Attribute(release, "id"));
            copy(metadata.album, sizeof(metadata.album), Attribute(release, "album"));
            copy(metadata.artist, sizeof(metadata.artist), Attribute(release, "artist"));
            copy(metadata.barcode, sizeof(metadata.barcode), Attribute(release, "barcode"));
            copy(metadata.disc_subtitle, sizeof(metadata.disc_subtitle), Attribute(release, "discname"));
            copy(metadata.date, sizeof(metadata.date), Date(release));
            copy(metadata.country, sizeof(metadata.country), Of("release", release, "country"));
            copy(metadata.label, sizeof(metadata.label), Of("label", release, "name"));
            copy(metadata.catalog, sizeof(metadata.catalog), Of("label", release, "catno"));
            copy(metadata.labels, sizeof(metadata.labels), metadata.label);
            copy(metadata.catalogs, sizeof(metadata.catalogs), metadata.catalog);
            CopyTag(metadata.metadataSource, sizeof(metadata.metadataSource), "CUETools DB");
            metadata.discNumber = max(atoi(Attribute(release, "discnumber").c_str()), 1);
            metadata.disc_total = max(atoi(Attribute(release, "disccount").c_str()), 0);
            unsigned index = 0;
            for (size_t at = release; index < DISC360_MAX_TRACKS &&
                 (at = Element("track", release, at)) != std::string::npos; ++index)
            {
                auto& track = metadata.tracks[index];
                copy(track.title, sizeof(track.title), Attribute(at, "name"));
                copy(track.artist, sizeof(track.artist), Attribute(at, "artist"));
                if (!*track.artist) copy(track.artist, sizeof(track.artist), metadata.artist);
            }
        }
    };

    struct Edition
    {
        unsigned release, medium; // In MusicBrainz' answer, zero without
        unsigned at;              // In CUETools', zero without
        bool similar;             // Of another disc: only if there is nothing else, and never without being chosen
        EvidenceMatch match;
        char id[37];
    };

    size_t FindEdition(const std::vector<Edition>& editions, const char* id)
    {
        size_t i = 0;
        while (i < editions.size() && strcmp(editions[i].id, id)) ++i;
        return i;
    }

    // Shows an edition, or more about one that is shown already. The host may be reading.
    void ListEdition(CdEditionPicker& picker, char (*editionIds)[37], unsigned index, const Edition& edition,
                     const CtdbXml& ctdb, const MetadataJson* json)
    {
        disc360_musicbrainz_edition_details details = {};
        CopyTag(details.release_id, sizeof(details.release_id), edition.id);
        const auto copy = [](char* to, size_t size, const std::string& from) { CopyTag(to, size, from.c_str()); };
        if (json)
        {
            const unsigned release = edition.release;
            const unsigned labels = json->Field(release, "label-info");
            CopyTag(details.title, sizeof(details.title), json->Text(release, "title"));
            copy(details.artist, sizeof(details.artist), json->Artist(release));
            CopyTag(details.date, sizeof(details.date), json->Text(release, "date"));
            CopyTag(details.country, sizeof(details.country), json->Text(release, "country"));
            if (json->Array(labels) && labels + 1 < json->tokens[labels].end)
            {
                CopyTag(details.label, sizeof(details.label), json->Text(json->Field(labels + 1, "label"), "name"));
                CopyTag(details.catalog, sizeof(details.catalog), json->Text(labels + 1, "catalog-number"));
            }
            CopyTag(details.barcode, sizeof(details.barcode), json->Text(release, "barcode"));
            CopyTag(details.media, sizeof(details.media), json->Text(edition.medium, "format"));
            CopyTag(details.disambiguation, sizeof(details.disambiguation), json->Text(release, "disambiguation"));
        }
        else
        {
            copy(details.title, sizeof(details.title), ctdb.Attribute(edition.at, "album"));
            copy(details.artist, sizeof(details.artist), ctdb.Attribute(edition.at, "artist"));
            copy(details.date, sizeof(details.date), ctdb.Date(edition.at));
            copy(details.country, sizeof(details.country), ctdb.Of("release", edition.at, "country"));
            copy(details.label, sizeof(details.label), ctdb.Of("label", edition.at, "name"));
            copy(details.catalog, sizeof(details.catalog), ctdb.Of("label", edition.at, "catno"));
            copy(details.barcode, sizeof(details.barcode), ctdb.Attribute(edition.at, "barcode"));
            if (edition.similar) CopyTag(details.disambiguation, sizeof(details.disambiguation), "similar disc");
        }
        if (picker.lock) EnterCriticalSection(picker.lock);
        if (editionIds) CopyTag(editionIds[index], 37, edition.id);
        sprintf_s(picker.labels[index], sizeof(picker.labels[index]), "%.48s | %.8s %.10s | %.22s | %.16s",
                  details.title, details.country, details.date, details.catalog, details.barcode);
        if (picker.details) picker.details[index] = details;
        picker.count = max(picker.count, index + 1);
        if (picker.lock) LeaveCriticalSection(picker.lock);
    }

    void FetchPreview(CdCoverPreview& preview, HANDLE stop, const char (*ids)[37], unsigned count)
    {
        EnterCriticalSection(&preview.lock);
        const unsigned index = preview.index;
        const bool pending = preview.pending && !Cancelled(stop, stop);
        if (pending) ResetEvent(preview.cancel);
        LeaveCriticalSection(&preview.lock);
        if (!pending || index >= count) return;
        BYTE* cover = NULL;
        unsigned size = 0;
        bool png = false;
        DownloadCover(ids[index], preview.cancel, cover, size, png, 250);
        EnterCriticalSection(&preview.lock);
        if (preview.index == index && preview.pending && !Cancelled(preview.cancel, preview.cancel))
        {
            preview.data = cover;
            preview.size = size;
            preview.pending = false;
            cover = NULL;
        }
        LeaveCriticalSection(&preview.lock);
        free(cover);
    }
}

HRESULT FetchCdCover(const char* releaseId, unsigned pixels, HANDLE cancel, BYTE*& data, unsigned& size)
{
    bool png, missing = false;
    data = NULL;
    size = 0;
    DownloadCover(releaseId, cancel, data, size, png, pixels, &missing);
    if (data) return S_OK;
    return Cancelled(cancel, cancel) ? E_ABORT : missing ? S_FALSE : E_FAIL;
}

void ForgetMusicBrainz()
{
    while (Answer* answer = answers)
    {
        answers = answer->next;
        free(answer);
    }
}

disc360_cd_lookup_status LookupMusicBrainz(const XboxOpticalDrive::CdAudioProbe& disc, HANDLE stop,
                                           CdMetadata& metadata, CdEditionPicker& picker,
                                           bool useSavedEdition, unsigned services, char* releaseId,
                                           char (*editionIds)[37], CdCoverPreview* preview,
                                           const disc360_cd_lookup_evidence* evidence)
{
    memset(&metadata, 0, sizeof(metadata));
    if (Cancelled(stop, stop)) return DISC360_CD_LOOKUP_CANCELLED;
    if (disc.dataTracks || !disc.audioTracks) return DISC360_CD_LOOKUP_UNAVAILABLE;
    char toc[805];
    int pos = sprintf_s(toc, sizeof(toc), "%02X%02X%08X", disc.tocFirst, disc.tocLast,
                        disc.tracks[disc.audioTracks - 1].end + 150);
    for (unsigned i = 0; i < 99; ++i)
        pos += sprintf_s(toc + pos, sizeof(toc) - pos, "%08X",
                        i < disc.audioTracks ? disc.tracks[i].start + 150 : 0);
    AVSHA* sha = av_sha_alloc();
    if (!sha) return DISC360_CD_LOOKUP_UNAVAILABLE;
    BYTE hash[20];
    av_sha_init(sha, 160);
    av_sha_update(sha, reinterpret_cast<const BYTE*>(toc), pos);
    av_sha_final(sha, hash);
    av_free(sha);
    char discId[32];
    av_base64_encode(discId, sizeof(discId), hash, sizeof(hash));
    for (char* p = discId; *p; ++p)
    {
        if (*p == '+') *p = '.';
        else if (*p == '/') *p = '_';
        else if (*p == '=') *p = '-';
    }
    const bool keep = (services & DISC360_LOOKUP_KEEP) != 0;
    std::vector<Edition> editions; // In the order they are shown in: later ones are added at the end.
    unsigned listed = 0;
    LookupPause idle = {stop, preview, editionIds, &picker.count};

    // CUETools' database answers at once and has MusicBrainz' releases: it fills the list while MusicBrainz,
    // which is often busy, is asked for the rest, and stands in when that doesn't answer.
    CtdbXml ctdb;
    if ((services & DISC360_LOOKUP_CTDB) && !evidence) ctdb.Ask(disc, stop, keep);
    const auto listCtdb = [&](bool similar)
    {
        for (unsigned at = ctdb.Next(0); at; at = ctdb.Next(at))
        {
            const std::string id = ctdb.Attribute(at, "id");
            if (editions.size() == DISC360_CD_MAX_EDITIONS || !ReleaseId(id.c_str()) || ctdb.Similar(at) != similar ||
                ctdb.Tracks(at) != disc.audioTracks || FindEdition(editions, id.c_str()) < editions.size()) continue;
            if (similar && atoi(ctdb.Attribute(at, "relevance").c_str()) < 50) continue;
            Edition edition = {0, 0, at, similar, Unspecified, {}};
            CopyTag(edition.id, sizeof(edition.id), id.c_str());
            editions.push_back(edition);
            if (picker.ready && picker.decided) ListEdition(picker, editionIds, unsigned(editions.size()) - 1, edition, ctdb, NULL);
        }
    };
    listCtdb(false);
    // With fewer than five songs nearly any album is similar.
    const bool similarHelp = disc.audioTracks >= 5;
    // Before MusicBrainz' own: those may be more than the list has room for.
    if ((services & DISC360_LOOKUP_SIMILAR) && similarHelp) listCtdb(true);
    if (editions.size() > 1 && picker.ready && picker.decided)
    {
        listed = unsigned(editions.size());
        SetEvent(picker.ready);
    }

    char request[512];
    sprintf_s(request, sizeof(request),
              "GET /ws/2/discid/%s?fmt=json&inc=recordings+artist-credits+labels+isrcs+release-groups+genres HTTP/1.0\r\n"
              "Host: musicbrainz.org\r\nUser-Agent: " DISC360_USER_AGENT "\r\n"
              "Accept: application/json\r\nConnection: close\r\n\r\n", discId);
    const int capacity = 2 * 1024 * 1024; // Popular discs have many editions, each with all its tracks.
    const AnswerBuffer response(capacity);
    const char* failure = "network startup failed";
    int error = 0;
    char detail[192];
    sprintf_s(detail, sizeof(detail), "MusicBrainz: requesting disc ID %s", discId);
    LogCdDiagnostic(detail);
    if (!response.data()) return DISC360_CD_LOOKUP_UNAVAILABLE;
    const int size = AskMusicBrainz(request, response.data(), capacity, stop, keep,
        editions.empty() && !(services & DISC360_LOOKUP_SIMILAR), idle, failure, error);
    response.data()[size] = '\0';
    const char* code = strchr(response.data(), ' ');
    char* body = strstr(response.data(), "\r\n\r\n");
    if (Cancelled(stop, stop))
    {
        sprintf_s(detail, sizeof(detail), "MusicBrainz: cancelled during disc request (%s)", failure);
        LogCdDiagnostic(detail);
        return DISC360_CD_LOOKUP_CANCELLED;
    }
    MetadataJson json;
    const int status = code ? atoi(code + 1) : 0;
    unsigned releases = 0;
    if (status == 200 && body)
    {
        char* text = body + 4;
        if (!json.Read(text, 0)) json.tokens.clear();
        else releases = json.Field(0, "releases");
    }
    else if (status != 404)
    {
        if (code)
            sprintf_s(detail, sizeof(detail), "MusicBrainz disc lookup: HTTP %d", status);
        else
            sprintf_s(detail, sizeof(detail), "MusicBrainz disc lookup: %s (%d)", failure, error);
        LogCdDiagnostic(detail);
    }
    const bool answered = status == 404 || !json.tokens.empty();
    char selectedRelease[37] = {};
    char selectionPath[96];
    sprintf_s(selectionPath, sizeof(selectionPath), "game:\\release-%s.txt", discId);
    HANDLE selection = useSavedEdition ? CreateFile(selectionPath, GENERIC_READ, FILE_SHARE_READ, NULL,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL) : INVALID_HANDLE_VALUE;
    if (selection != INVALID_HANDLE_VALUE)
    {
        char line[64] = {};
        DWORD bytes = 0;
        if (ReadFile(selection, line, sizeof(line) - 1, &bytes, NULL) && bytes)
        {
            line[strcspn(line, " \t\r\n")] = '\0';
            if (ReleaseId(line)) strcpy_s(selectedRelease, sizeof(selectedRelease), line);
        }
        CloseHandle(selection);
    }
    unsigned exactCount = 0;
    if (json.Array(releases))
        for (unsigned release = releases + 1; release < json.tokens[releases].end; release = json.tokens[release].end)
        {
            const unsigned media = json.Field(release, "media");
            if (media >= json.tokens.size() || json.tokens[media].kind != '[') continue;
            for (unsigned i = media + 1; i < json.tokens[media].end; i = json.tokens[i].end)
            {
                const unsigned discs = json.Field(i, "discs");
                const unsigned tracks = json.Field(i, "tracks");
                if (!json.Array(discs) || !json.Array(tracks) ||
                    json.Number(i, "track-count") != disc.audioTracks) continue;
                bool exact = false;
                for (unsigned d = discs + 1; d < json.tokens[discs].end; d = json.tokens[d].end)
                    if (!strcmp(json.Text(d, "id"), discId)) exact = true;
                if (!exact) continue;
                char message[280];
                const char* id = json.Text(release, "id");
                sprintf_s(message, sizeof(message), "MusicBrainz edition %.36s: %.150s (%.16s, %.8s)",
                          id, json.Text(release, "title"), json.Text(release, "date"), json.Text(release, "country"));
                LogCdDiagnostic(message);
                if (selectedRelease[0] && strcmp(selectedRelease, id)) continue;
                ++exactCount;
                const auto match = evidence ? MatchEvidence(json, release, tracks, *evidence) : Unspecified;
                if (match == Conflict) continue;
                size_t place = FindEdition(editions, id);
                if (place == editions.size()) editions.push_back(Edition{});
                Edition& edition = editions[place];
                if (edition.release) continue;
                edition.release = release;
                edition.medium = i;
                edition.match = match;
                edition.similar = false;
                CopyTag(edition.id, sizeof(edition.id), id);
                if (picker.ready && picker.decided && place < DISC360_CD_MAX_EDITIONS)
                    ListEdition(picker, editionIds, unsigned(place), edition, ctdb, &json);
            }
        }
    if (editions.empty() && similarHelp) listCtdb(true);
    if (editions.empty()) return answered ? DISC360_CD_LOOKUP_NOT_FOUND : DISC360_CD_LOOKUP_UNAVAILABLE;
    if (evidence && exactCount > 1 &&
        (editions.size() != 1 || editions[0].match != Agreement))
    {
        LogCdDiagnostic("MusicBrainz: no unique edition corroborated by the disc");
        return DISC360_CD_LOOKUP_NOT_FOUND;
    }
    unsigned choice = 0;
    if (editions.size() > 1 || editions[0].similar)
    {
        if (!picker.ready || !picker.decided) return DISC360_CD_LOOKUP_UNAVAILABLE;
        if (!listed) SetEvent(picker.ready);
        HANDLE events[] = {stop, picker.decided, preview ? preview->request : NULL};
        DWORD selected;
        do
        {
            selected = WaitForMultipleObjects(preview ? 3 : 2, events, FALSE, INFINITE);
            if (selected == WAIT_OBJECT_0 + 2)
                FetchPreview(*preview, stop, editionIds, picker.count);
        } while (selected == WAIT_OBJECT_0 + 2);
        if (selected != WAIT_OBJECT_0 + 1) return DISC360_CD_LOOKUP_CANCELLED;
        if (picker.selected < 0 || unsigned(picker.selected) >= picker.count)
            return DISC360_CD_LOOKUP_CANCELLED;
        choice = unsigned(picker.selected);
    }
    if (!editions[choice].release) // MusicBrainz has said nothing about it
    {
        ctdb.Fill(editions[choice].at, metadata);
        metadata.incomplete = !answered && !editions[choice].similar; // Asking again could bring another album.
        if (releaseId) CopyTag(releaseId, 37, metadata.releaseId);
        if (services & DISC360_LOOKUP_COVER_ART) FetchCover(metadata, stop);
        return Cancelled(stop, stop) ? DISC360_CD_LOOKUP_CANCELLED : DISC360_CD_LOOKUP_FOUND;
    }
    const unsigned chosen = editions[choice].release, medium = editions[choice].medium;
    if (!chosen || !*json.Text(chosen, "title")) return DISC360_CD_LOOKUP_UNAVAILABLE;
    if (releaseId) CopyTag(releaseId, 37, json.Text(chosen, "id"));
    CopyTag(metadata.releaseId, sizeof(metadata.releaseId), json.Text(chosen, "id"));
    CopyTag(metadata.metadataSource, sizeof(metadata.metadataSource), "MusicBrainz");
    const struct { char* value; size_t size; const char* field; } releaseTags[] = {
        {metadata.barcode, sizeof(metadata.barcode), "barcode"},
        {metadata.country, sizeof(metadata.country), "country"},
        {metadata.status, sizeof(metadata.status), "status"},
        {metadata.packaging, sizeof(metadata.packaging), "packaging"},
        {metadata.disambiguation, sizeof(metadata.disambiguation), "disambiguation"},
        {metadata.album_sort, sizeof(metadata.album_sort), "sort-name"}
    };
    for (const auto& tag : releaseTags) CopyTag(tag.value, tag.size, json.Text(chosen, tag.field));
    const unsigned representation = json.Field(chosen, "text-representation");
    CopyTag(metadata.language, sizeof(metadata.language), json.Text(representation, "language"));
    CopyTag(metadata.script, sizeof(metadata.script), json.Text(representation, "script"));
    CopyTag(metadata.media, sizeof(metadata.media), json.Text(medium, "format"));
    CopyTag(metadata.disc_subtitle, sizeof(metadata.disc_subtitle), json.Text(medium, "title"));
    ArtistTags(json, chosen, metadata.album_artist_ids, NULL, metadata.album_artist_sort);
    const unsigned group = json.Field(chosen, "release-group");
    CopyTag(metadata.releaseGroupId, sizeof(metadata.releaseGroupId), json.Text(group, "id"));
    CopyTag(metadata.original_date, sizeof(metadata.original_date), json.Text(group, "first-release-date"));
    std::string types = json.Text(group, "primary-type");
    AppendTag(types, json.List(json.Field(group, "secondary-types")).c_str());
    CopyTag(metadata.release_type, sizeof(metadata.release_type), types.c_str());
    std::string genres = json.List(json.Field(chosen, "genres"), "name");
    if (genres.empty()) genres = json.List(json.Field(group, "genres"), "name");
    CopyList(metadata.genre, sizeof(metadata.genre), genres);
    const unsigned allMedia = json.Field(chosen, "media");
    if (json.Array(allMedia))
        for (unsigned i = allMedia + 1; i < json.tokens[allMedia].end; i = json.tokens[i].end)
            ++metadata.disc_total;
    CopyTag(metadata.album, sizeof(metadata.album), json.Text(chosen, "title"));
    CopyTag(metadata.artist, sizeof(metadata.artist), json.Artist(chosen).c_str());
    CopyTag(metadata.date, sizeof(metadata.date), json.Text(chosen, "date"));
    metadata.discNumber = json.Number(medium, "position");
    const unsigned labels = json.Field(chosen, "label-info");
    std::string labelNames, catalogs;
    if (json.Array(labels))
        for (unsigned i = labels + 1; i < json.tokens[labels].end; i = json.tokens[i].end)
        {
            AppendTag(labelNames, json.Text(json.Field(i, "label"), "name"));
            AppendTag(catalogs, json.Text(i, "catalog-number"));
        }
    CopyList(metadata.labels, sizeof(metadata.labels), labelNames);
    CopyList(metadata.catalogs, sizeof(metadata.catalogs), catalogs);
    if (labels < json.tokens.size() && labels + 1 < json.tokens[labels].end &&
        json.tokens[labels + 1].end == json.tokens[labels].end)
    {
        CopyTag(metadata.label, sizeof(metadata.label), json.Text(json.Field(labels + 1, "label"), "name"));
        CopyTag(metadata.catalog, sizeof(metadata.catalog), json.Text(labels + 1, "catalog-number"));
    }
    const unsigned tracks = json.Field(medium, "tracks");
    for (unsigned i = tracks + 1; i < json.tokens[tracks].end; i = json.tokens[i].end)
    {
        const unsigned position = json.Number(i, "position");
        if (!position || position > disc.audioTracks) continue;
        CdTrackMetadata& track = metadata.tracks[position - 1];
        const unsigned recording = json.Field(i, "recording");
        CopyTag(track.track_id, sizeof(track.track_id), json.Text(i, "id"));
        CopyTag(track.recording_id, sizeof(track.recording_id), json.Text(recording, "id"));
        const char* title = json.Text(i, "title");
        CopyTag(track.title, sizeof(track.title), *title ? title : json.Text(recording, "title"));
        std::string artist = json.Artist(i);
        if (artist.empty()) artist = json.Artist(recording);
        CopyTag(track.artist, sizeof(track.artist), artist.empty() ? metadata.artist : artist.c_str());
        const unsigned credits = json.Array(json.Field(i, "artist-credit")) ? i :
            json.Array(json.Field(recording, "artist-credit")) ? recording : chosen;
        ArtistTags(json, credits, track.artist_ids, track.artists, track.artist_sort);
        const unsigned isrc = json.Field(recording, "isrcs");
        CopyList(track.isrcs, sizeof(track.isrcs), json.List(isrc));
        if (isrc < json.tokens.size() && isrc + 2 == json.tokens[isrc].end &&
            json.tokens[isrc + 1].kind == '"' && strlen(json.tokens[isrc + 1].text) == 12)
            CopyTag(track.isrc, sizeof(track.isrc), json.tokens[isrc + 1].text);
    }
    LogCdDiagnostic("MusicBrainz album and track metadata downloaded");
    if (services & DISC360_LOOKUP_NO_PEOPLE) metadata.incomplete = true;
    else if (!useSavedEdition && !evidence) ReadRecordingCredits(metadata, stop, (services & DISC360_LOOKUP_KEEP) != 0);
    if (services & DISC360_LOOKUP_COVER_ART) FetchCover(metadata, stop);
    return Cancelled(stop, stop) ? DISC360_CD_LOOKUP_CANCELLED : DISC360_CD_LOOKUP_FOUND;
}

#ifndef DISC360_NO_LEGACY_LOOKUP
void LookupCdMetadata(const XboxOpticalDrive::CdAudioProbe& disc, HANDLE stop, CdMetadata& metadata,
                      CdEditionPicker& picker)
{
    LookupMusicBrainz(disc, stop, metadata, picker, true, DISC360_LOOKUP_COVER_ART, NULL, NULL);
}

namespace
{
    std::string EncodeCddb(const std::string& text)
    {
        const char hex[] = "0123456789ABCDEF";
        std::string encoded;
        for (unsigned char ch : text)
        {
            if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.')
                encoded += ch;
            else if (ch == ' ') encoded += '+';
            else
            {
                encoded += '%';
                encoded += hex[ch >> 4];
                encoded += hex[ch & 15];
            }
        }
        return encoded;
    }

    std::string CddbRequest(const std::string& command, const char* email, HANDLE stop)
    {
        std::string hello(email);
        const auto separator = hello.find('@');
        if (separator == std::string::npos || separator == 0 || separator + 1 == hello.size() ||
            hello.find_first_of(" \t\r\n") != std::string::npos) return {};
        const std::string request = "GET /~cddb/cddb.cgi?cmd=" + EncodeCddb(command) +
            "&hello=" + EncodeCddb(hello + " localhost lib360disc 1.0") +
            "&proto=6 HTTP/1.0\r\nHost: gnudb.gnudb.org\r\n"
            "User-Agent: lib360disc/1.0\r\nConnection: close\r\n\r\n";
        std::vector<char> response(64 * 1024 + 1);
        const char* failure = NULL;
        int error = 0;
        const int size = GetDatabase(gnudbHost, request.c_str(), response.data(),
                                     int(response.size() - 1), stop, stop, failure, error);
        response[size] = '\0';
        const char* body = strstr(response.data(), "\r\n\r\n");
        const char* code = strchr(response.data(), ' ');
        return body && code && atoi(code + 1) == 200 ? body + 4 : "";
    }

    std::string CddbField(const std::string& response, const std::string& name)
    {
        const std::string key = "\n" + name + "=";
        std::string result;
        for (size_t start = 0; (start = response.find(key, start)) != std::string::npos;)
        {
            start += key.size();
            const size_t end = response.find_first_of("\r\n", start);
            result += response.substr(start, end - start);
            if (end == std::string::npos) break;
            start = end;
        }
        return result;
    }

    bool CddbMatchesToc(const std::string& record, const XboxOpticalDrive::CdAudioProbe& disc)
    {
        const size_t header = record.find("\n# Track frame offsets:");
        if (header == std::string::npos) return false;
        const char* line = strchr(record.c_str() + header + 1, '\n');
        for (unsigned i = 0; i < disc.audioTracks; ++i)
        {
            if (!line || line[1] != '#') return false;
            const char* number = line + 2;
            number += strspn(number, " \t");
            char* end;
            if (*number < '0' || *number > '9' ||
                strtoul(number, &end, 10) != disc.tracks[i].start + 150) return false;
            end += strspn(end, " \t\r");
            if (*end != '\n') return false;
            line = end;
        }
        // The offset block ends with an empty comment before the disc length.
        const char* end = line + 1;
        if (*end++ != '#') return false;
        end += strspn(end, " \t\r");
        if (*end != '\n') return false;
        const char prefix[] = "# Disc length: ";
        if (strncmp(end + 1, prefix, sizeof(prefix) - 1)) return false;
        char* suffix;
        const unsigned length = strtoul(end + sizeof(prefix), &suffix, 10);
        return !strncmp(suffix, " seconds", 8) &&
            length == (disc.tracks[disc.audioTracks - 1].end + 150) / 75;
    }
}

disc360_cd_lookup_status LookupGnudb(const XboxOpticalDrive::CdAudioProbe& disc, HANDLE stop,
                                      const char* email, CdMetadata& metadata, bool exactOnly)
{
    if (Cancelled(stop, stop)) return DISC360_CD_LOOKUP_CANCELLED;
    if (!email || !*email || !disc.audioTracks || disc.dataTracks) return DISC360_CD_LOOKUP_UNAVAILABLE;
    const auto id = IdentifyAccurateRip(disc);
    char part[64];
    sprintf_s(part, sizeof(part), "cddb query %08x %u", id.cddb, disc.audioTracks);
    std::string command = part;
    for (unsigned i = 0; i < disc.audioTracks; ++i)
    {
        sprintf_s(part, sizeof(part), " %u", disc.tracks[i].start + 150);
        command += part;
    }
    sprintf_s(part, sizeof(part), " %u", (disc.tracks[disc.audioTracks - 1].end + 150) / 75);
    const std::string query = CddbRequest(command + part, email, stop);
    if (Cancelled(stop, stop)) return DISC360_CD_LOOKUP_CANCELLED;
    const int code = atoi(query.c_str());
    if (code == 202 || code == 211 || (exactOnly && code == 210)) return DISC360_CD_LOOKUP_NOT_FOUND;
    if (code != 200 && code != 210) return DISC360_CD_LOOKUP_UNAVAILABLE;
    const char* match = strchr(query.c_str(), code == 200 ? ' ' : '\n');
    char category[24] = {}, discId[9] = {};
    if (!match || sscanf_s(match + 1, "%23[a-zA-Z] %8[0-9a-fA-F]", category, unsigned(sizeof(category)),
                            discId, unsigned(sizeof(discId))) != 2 || strlen(discId) != 8)
        return DISC360_CD_LOOKUP_UNAVAILABLE;
    if (exactOnly && strtoul(discId, NULL, 16) != id.cddb) return DISC360_CD_LOOKUP_NOT_FOUND;
    const std::string record = CddbRequest(std::string("cddb read ") + category + " " + discId, email, stop);
    if (Cancelled(stop, stop)) return DISC360_CD_LOOKUP_CANCELLED;
    if (atoi(record.c_str()) != 210) return DISC360_CD_LOOKUP_UNAVAILABLE;
    if (exactOnly && !CddbMatchesToc(record, disc)) return DISC360_CD_LOOKUP_NOT_FOUND;
    const auto title = CddbField(record, "DTITLE");
    if (title.empty()) return DISC360_CD_LOOKUP_NOT_FOUND;
    const auto split = title.find(" / ");
    if (split != std::string::npos) CopyTag(metadata.artist, sizeof(metadata.artist), title.substr(0, split).c_str());
    CopyTag(metadata.album, sizeof(metadata.album), (split == std::string::npos ? title : title.substr(split + 3)).c_str());
    CopyTag(metadata.date, sizeof(metadata.date), CddbField(record, "DYEAR").c_str());
    CopyTag(metadata.genre, sizeof(metadata.genre), CddbField(record, "DGENRE").c_str());
    CopyTag(metadata.metadataSource, sizeof(metadata.metadataSource), "GnuDB");
    CopyTag(metadata.cddbId, sizeof(metadata.cddbId), discId);
    for (unsigned i = 0; i < disc.audioTracks; ++i)
    {
        auto& track = metadata.tracks[i];
        sprintf_s(part, sizeof(part), "TTITLE%u", i);
        const auto trackTitle = CddbField(record, part);
        const auto split = trackTitle.find(" / ");
        CopyTag(track.title, sizeof(track.title),
                (split == std::string::npos ? trackTitle : trackTitle.substr(split + 3)).c_str());
        CopyTag(track.artist, sizeof(track.artist),
                split == std::string::npos ? metadata.artist : trackTitle.substr(0, split).c_str());
    }
    return DISC360_CD_LOOKUP_FOUND;
}

#endif

disc360_cd_lookup_status LookupAccurateRipResult(const XboxOpticalDrive::CdAudioProbe& disc,
                                                 HANDLE stop, AccurateRipLookup& lookup)
{
    if (disc.dataTracks)
    {
        strcpy_s(lookup.status, sizeof(lookup.status), "Mixed-mode AccurateRip lookup unsupported");
        return DISC360_CD_LOOKUP_UNAVAILABLE;
    }
    const DiscId id = IdentifyAccurateRip(disc);
    const unsigned tracks = disc.audioTracks;
    char request[256];
    sprintf_s(request, sizeof(request),
              "GET /accuraterip/%x/%x/%x/dBAR-%03u-%08x-%08x-%08x.bin HTTP/1.0\r\n"
              "Host: www.accuraterip.com\r\nUser-Agent: " DISC360_USER_AGENT "\r\nConnection: close\r\n\r\n",
              id.first & 15, (id.first >> 4) & 15, (id.first >> 8) & 15,
              tracks, id.first, id.second, id.cddb);
    const int capacity = 256 * 1024;
    char* response = static_cast<char*>(malloc(capacity + 1));
    const char* failure = "out of memory";
    int socketError = 0;
    const int size = response ? GetDatabase(accurateRipHost, request, response, capacity,
                                           stop, stop, failure, socketError) : 0;
    if (response) response[size] = '\0';
    const char* body = size ? strstr(response, "\r\n\r\n") : NULL;
    const char* code = size ? strchr(response, ' ') : NULL;
    const int httpStatus = code && !strncmp(response, "HTTP/", 5) ? atoi(code + 1) : 0;
    const unsigned recordSize = 13 + 9 * tracks;
    if (body) body += 4;
    if (httpStatus == 200 && body && body < response + size &&
        (response + size - body) % recordSize == 0)
    {
        for (const char* entry = body; entry < response + size; entry += recordSize)
        {
            if (!MatchingAccurateRipRecord(reinterpret_cast<const BYTE*>(entry), tracks, id)) continue;
            lookup.response = response;
            lookup.size = size;
            strcpy_s(lookup.status, sizeof(lookup.status), "AccurateRip database record downloaded");
            return DISC360_CD_LOOKUP_FOUND;
        }
    }
    if (httpStatus == 404)
        strcpy_s(lookup.status, sizeof(lookup.status), "Disc not in AccurateRip");
    else if (httpStatus && httpStatus != 200)
        sprintf_s(lookup.status, sizeof(lookup.status), "AccurateRip HTTP %d", httpStatus);
    else if (socketError)
        sprintf_s(lookup.status, sizeof(lookup.status), "AccurateRip: %s (%d)", failure, socketError);
    else
        sprintf_s(lookup.status, sizeof(lookup.status), "AccurateRip: %s",
                  size ? "invalid database response" : failure);
    free(response);
    if (Cancelled(stop, stop)) return DISC360_CD_LOOKUP_CANCELLED;
    return httpStatus == 404 ? DISC360_CD_LOOKUP_NOT_FOUND : DISC360_CD_LOOKUP_UNAVAILABLE;
}

void LookupAccurateRip(const XboxOpticalDrive::CdAudioProbe& disc, HANDLE stop, AccurateRipLookup& lookup)
{
    LookupAccurateRipResult(disc, stop, lookup);
}

void VerifyAccurateRip(const disc360_accuraterip_id& id, unsigned tracks,
                       const disc360_accuraterip_crc* crc, uint32_t* confidence,
                       const AccurateRipLookup& lookup)
{
    if (!lookup.response) return;
    const char* header = strstr(lookup.response, "\r\n\r\n");
    if (!header) return;
    const char* end = lookup.response + lookup.size;
    const unsigned recordSize = 13 + 9 * tracks;
    for (const char* body = header + 4; end - body >= recordSize; body += recordSize)
    {
        const auto* record = reinterpret_cast<const BYTE*>(body);
        if (!MatchingAccurateRipRecord(record, tracks, id)) continue;
        for (unsigned i = 0; i < tracks; ++i)
        {
            const BYTE* entry = record + 13 + 9 * i;
            const uint32_t expected = AV_RL32(entry + 1);
            if ((expected == crc[i].v1 || expected == crc[i].v2) && entry[0] > confidence[i])
                confidence[i] = entry[0];
        }
    }
}

void VerifyAccurateRipTrack(const disc360_accuraterip_id& id, unsigned tracks, unsigned index,
                            const disc360_accuraterip_crc& crc, uint32_t& v1, uint32_t& v2,
                            const AccurateRipLookup& lookup)
{
    if (!lookup.response || index >= tracks) return;
    const char* header = strstr(lookup.response, "\r\n\r\n");
    if (!header) return;
    const char* end = lookup.response + lookup.size;
    const unsigned recordSize = 13 + 9 * tracks;
    for (const char* body = header + 4; end - body >= recordSize; body += recordSize)
    {
        const auto* record = reinterpret_cast<const BYTE*>(body);
        if (!MatchingAccurateRipRecord(record, tracks, id)) continue;
        const BYTE* entry = record + 13 + 9 * index;
        const uint32_t expected = AV_RL32(entry + 1);
        if (expected == crc.v1 && entry[0] > v1) v1 = entry[0];
        if (expected == crc.v2 && entry[0] > v2) v2 = entry[0];
    }
}

int CdClockIsWrong()
{
    return wrongClock;
}
