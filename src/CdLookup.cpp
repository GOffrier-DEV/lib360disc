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
    const char musicBrainzHost[] = "musicbrainz.org";
    const char gnudbHost[] = "gnudb.gnudb.org";
    const char coverArtHost[] = "coverartarchive.org";

    struct TlsSocket
    {
        SOCKET socket;
        HANDLE stop, cancel;
        DWORD start;
        int& error;
        unsigned sent, received;
    };

    int TransferTls(TlsSocket& io, void* buffer, size_t length, bool writing)
    {
        while (!Cancelled(io.stop, io.cancel) && GetTickCount() - io.start < 15000)
        {
            char* bytes = static_cast<char*>(buffer);
            const int count = writing ? send(io.socket, bytes, int(length), 0)
                                      : recv(io.socket, bytes, int(length), 0);
            if (count > 0)
            {
                (writing ? io.sent : io.received) += count;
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
            sscanf_s(modulusHex + 2 * i, "%2x", &value);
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
        else if (!strcmp(host, coverArtHost) || !strcmp(host, gnudbHost))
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
                while (size < capacity)
                {
                    const int count = br_sslio_read(&io, response + size, capacity - size);
                    if (count <= 0) break;
                    size += count;
                    response[size] = '\0';
                    if (!expected)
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
                                failure = "invalid HTTPS content length";
                                break;
                            }
                            expected = headerSize + int(length);
                        }
                    }
                    if (size >= expected)
                    {
                        free(tls);
                        return expected;
                    }
                }
            }
            if (!socket.error) socket.error = br_ssl_engine_last_error(&tls->client.eng);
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
        if (addressStatus == XNET_GET_XNADDR_PENDING || Cancelled(stop, cancel))
        {
            failure = "network address not ready";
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
                    TlsSocket io = {socketFd, stop, cancel, GetTickCount(), socketError, 0, 0};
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
    void AppendTag(std::string& list, const char* value)
    {
        if (!*value) return;
        if (!list.empty()) list += "; ";
        list += value;
    }

    struct MetadataJson
    {
        struct Token { std::string text; unsigned end; char kind; };
        std::vector<Token> tokens;

        static void Space(const char*& p) { p += strspn(p, " \r\n\t"); }

        static bool Hex(const char*& p, unsigned& value)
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

        static bool String(const char*& p, std::string& text)
        {
            ++p;
            while (*p && *p != '"')
            {
                if (*p != '\\')
                {
                    text += *p++;
                    continue;
                }
                ++p;
                if (!*p) return false;
                const char escape = *p++;
                if (escape == '"' || escape == '\\' || escape == '/') text += escape;
                else if (escape == 'n' || escape == 'r' || escape == 't' || escape == 'b' || escape == 'f')
                    text += ' ';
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
                    if (cp >= 0x10000) text += char(0xf0 | (cp >> 18));
                    if (cp >= 0x800) text += char((cp >= 0x10000 ? 0x80 : 0xe0) | ((cp >> 12) & 63));
                    if (cp >= 0x80) text += char((cp >= 0x800 ? 0x80 : 0xc0) | ((cp >> 6) & 63));
                    text += char(cp >= 0x80 ? 0x80 | (cp & 63) : cp);
                }
                else return false;
            }
            if (*p != '"') return false;
            ++p;
            return true;
        }

        bool Read(const char*& p, unsigned depth)
        {
            Space(p);
            if (!*p || depth > 32 || tokens.size() >= 60000) return false;
            const unsigned index = unsigned(tokens.size());
            const char kind = *p;
            tokens.push_back(Token{std::string(), 0, kind});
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
                if (!String(p, tokens[index].text)) return false;
            }
            else
            {
                const size_t length = strcspn(p, ",]} \r\n\t");
                if (!length) return false;
                tokens[index].text.assign(p, length);
                p += length;
            }
            tokens[index].end = unsigned(tokens.size());
            return true;
        }

        unsigned Field(unsigned object, const char* key) const
        {
            if (object >= tokens.size() || tokens[object].kind != '{') return unsigned(tokens.size());
            for (unsigned i = object + 1; i + 1 < tokens[object].end; i = tokens[i + 1].end)
                if (tokens[i].text == key) return i + 1;
            return unsigned(tokens.size());
        }

        const char* Text(unsigned object, const char* key) const
        {
            const unsigned field = Field(object, key);
            return field < tokens.size() && tokens[field].kind == '"' ? tokens[field].text.c_str() : "";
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
            return field < tokens.size() ? unsigned(strtoul(tokens[field].text.c_str(), NULL, 10)) : 0;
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
                              tokens[i].kind == '"' ? tokens[i].text.c_str() : "");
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
        CopyTag(ids, 256, idList.c_str());
        if (names) CopyTag(names, 256, nameList.c_str());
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
                        if (value.kind != '"' || !ValidIsrc(value.text.c_str())) continue;
                        isrcKnown = true;
                        if (!_stricmp(evidence.isrc, value.text.c_str())) return Agreement;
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

    void ReadRecordingCredits(CdMetadata& metadata, HANDLE stop)
    {
        if (!ReleaseId(metadata.releaseId) || WaitForSingleObject(stop, 1100) != WAIT_TIMEOUT) return;
        char request[512];
        sprintf_s(request, sizeof(request),
            "GET /ws/2/release/%s?fmt=json&inc=recordings+recording-level-rels+work-level-rels+artist-rels+work-rels HTTP/1.0\r\n"
            "Host: musicbrainz.org\r\nUser-Agent: lib360disc/1.0 (https://github.com/GOffrier-DEV/360DVD)\r\n"
            "Accept: application/json\r\nConnection: close\r\n\r\n", metadata.releaseId);
        std::vector<char> response(1024 * 1024 + 1);
        const char* failure = NULL;
        int error = 0;
        const int size = GetDatabase(musicBrainzHost, request, response.data(), int(response.size() - 1),
                                     stop, stop, failure, error);
        response[size] = '\0';
        const char* status = strchr(response.data(), ' ');
        const char* body = strstr(response.data(), "\r\n\r\n");
        if (!body || !status || atoi(status + 1) != 200) return;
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
                CopyTag(track.composers, sizeof(track.composers), credits.composer.c_str());
                CopyTag(track.lyricists, sizeof(track.lyricists), credits.lyricist.c_str());
                CopyTag(track.producers, sizeof(track.producers), credits.producer.c_str());
                CopyTag(track.performers, sizeof(track.performers), credits.performer.c_str());
                CopyTag(track.writers, sizeof(track.writers), credits.writer.c_str());
            }
            return;
        }
    }

    void DownloadCover(const char* release, HANDLE stop, BYTE*& cover, unsigned& coverSize,
                       bool& coverPng, unsigned pixels)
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
                      "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: 360DVD/1.6.1\r\n"
                      "Accept: image/jpeg, image/png\r\nConnection: close\r\n\r\n", path, host);
            const char* failure = "network startup failed";
            int error = 0;
            const int size = GetDatabase(host, request, response, capacity, stop, stop, failure, error);
            response[size] = '\0';
            const char* code = strchr(response, ' ');
            const char* body = strstr(response, "\r\n\r\n");
            if (!code || !body) break;
            const int status = atoi(code + 1);
            if (status == 200)
            {
                body += 4;
                const unsigned length = unsigned(response + size - body);
                const bool jpeg = length >= 3 && BYTE(body[0]) == 0xff && BYTE(body[1]) == 0xd8 &&
                                  BYTE(body[2]) == 0xff;
                const bool png = length >= 8 && !memcmp(body, "\x89PNG\r\n\x1a\n", 8);
                if (length > maxImageBytes || (!jpeg && !png)) break;
                memmove(buffer, body, length);
                BYTE* image = static_cast<BYTE*>(realloc(buffer, length));
                cover = image ? image : buffer;
                coverSize = length;
                coverPng = png;
                LogCdDiagnostic("Cover Art Archive front cover cached in RAM");
                return;
            }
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

disc360_cd_lookup_status LookupMusicBrainz(const XboxOpticalDrive::CdAudioProbe& disc, HANDLE stop,
                                           CdMetadata& metadata, CdEditionPicker& picker,
                                           bool useSavedEdition, bool fetchCover, char* releaseId,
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
    char request[512];
    sprintf_s(request, sizeof(request),
              "GET /ws/2/discid/%s?fmt=json&inc=recordings+artist-credits+labels+isrcs+release-groups+genres HTTP/1.0\r\n"
              "Host: musicbrainz.org\r\nUser-Agent: 360DVD/1.6.1 (https://github.com/GOffrier-DEV/360DVD)\r\n"
              "Accept: application/json\r\nConnection: close\r\n\r\n", discId);
    const int capacity = 512 * 1024;
    std::vector<char> response(capacity + 1);
    const char* failure = "network startup failed";
    int error = 0;
    char detail[192];
    sprintf_s(detail, sizeof(detail), "MusicBrainz: requesting disc ID %s", discId);
    LogCdDiagnostic(detail);
    const int size = GetDatabase(musicBrainzHost, request, response.data(), capacity, stop, stop, failure, error);
    response[size] = '\0';
    const char* code = strchr(response.data(), ' ');
    const char* body = strstr(response.data(), "\r\n\r\n");
    if (Cancelled(stop, stop))
    {
        sprintf_s(detail, sizeof(detail), "MusicBrainz: cancelled during disc request (%s)", failure);
        LogCdDiagnostic(detail);
        return DISC360_CD_LOOKUP_CANCELLED;
    }
    if (code && atoi(code + 1) == 404) return DISC360_CD_LOOKUP_NOT_FOUND;
    if (!code || atoi(code + 1) != 200 || !body)
    {
        char message[192];
        if (code)
            sprintf_s(message, sizeof(message), "MusicBrainz disc lookup: HTTP %d", atoi(code + 1));
        else
            sprintf_s(message, sizeof(message), "MusicBrainz disc lookup: %s (%d)", failure, error);
        LogCdDiagnostic(message);
        return DISC360_CD_LOOKUP_UNAVAILABLE;
    }
    body += 4;
    MetadataJson json;
    if (!json.Read(body, 0)) return DISC360_CD_LOOKUP_UNAVAILABLE;
    const unsigned releases = json.Field(0, "releases");
    if (releases >= json.tokens.size() || json.tokens[releases].kind != '[')
        return DISC360_CD_LOOKUP_NOT_FOUND;
    char selectedRelease[37] = {};
    char selectionPath[96];
    sprintf_s(selectionPath, sizeof(selectionPath), "game:\\release-%s.txt", discId);
    FILE* selection = useSavedEdition ? fopen(selectionPath, "r") : NULL;
    if (selection)
    {
        char line[64] = {};
        if (fgets(line, sizeof(line), selection))
        {
            line[strcspn(line, " \t\r\n")] = '\0';
            if (ReleaseId(line)) strcpy_s(selectedRelease, sizeof(selectedRelease), line);
        }
        fclose(selection);
    }
    struct Edition { unsigned release, medium; EvidenceMatch match; };
    std::vector<Edition> editions;
    unsigned exactCount = 0;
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
            if (match != Conflict) editions.push_back(Edition{release, i, match});
        }
    }
    if (editions.empty()) return DISC360_CD_LOOKUP_NOT_FOUND;
    if (evidence && exactCount > 1 &&
        (editions.size() != 1 || editions[0].match != Agreement))
    {
        LogCdDiagnostic("MusicBrainz: no unique edition corroborated by the disc");
        return DISC360_CD_LOOKUP_NOT_FOUND;
    }
    unsigned choice = 0;
    if (editions.size() > 1)
    {
        if (!picker.ready || !picker.decided) return DISC360_CD_LOOKUP_UNAVAILABLE;
        picker.count = min(unsigned(editions.size()), unsigned(ARRAYSIZE(picker.labels)));
        for (unsigned j = 0; j < picker.count; ++j)
        {
            const unsigned release = editions[j].release;
            if (editionIds) CopyTag(editionIds[j], 37, json.Text(release, "id"));
            const unsigned labels = json.Field(release, "label-info");
            const char* catalog = labels < json.tokens.size() && labels + 1 < json.tokens[labels].end
                ? json.Text(labels + 1, "catalog-number") : "";
            const char* barcode = json.Text(release, "barcode");
            sprintf_s(picker.labels[j], sizeof(picker.labels[j]), "%.48s | %.8s %.10s | %.22s | %.16s",
                      json.Text(release, "title"), json.Text(release, "country"),
                      json.Text(release, "date"), catalog, barcode);
        }
        SetEvent(picker.ready);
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
    CopyTag(metadata.genre, sizeof(metadata.genre), genres.c_str());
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
    CopyTag(metadata.labels, sizeof(metadata.labels), labelNames.c_str());
    CopyTag(metadata.catalogs, sizeof(metadata.catalogs), catalogs.c_str());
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
        CopyTag(track.isrcs, sizeof(track.isrcs), json.List(isrc).c_str());
        if (isrc < json.tokens.size() && isrc + 2 == json.tokens[isrc].end &&
            json.tokens[isrc + 1].kind == '"' && json.tokens[isrc + 1].text.size() == 12)
            CopyTag(track.isrc, sizeof(track.isrc), json.tokens[isrc + 1].text.c_str());
    }
    LogCdDiagnostic("MusicBrainz album and track metadata downloaded");
    if (!useSavedEdition && !evidence) ReadRecordingCredits(metadata, stop);
    if (fetchCover)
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
    return Cancelled(stop, stop) ? DISC360_CD_LOOKUP_CANCELLED : DISC360_CD_LOOKUP_FOUND;
}

void LookupCdMetadata(const XboxOpticalDrive::CdAudioProbe& disc, HANDLE stop, CdMetadata& metadata,
                      CdEditionPicker& picker)
{
    LookupMusicBrainz(disc, stop, metadata, picker, true, true, NULL, NULL);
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
              "Host: www.accuraterip.com\r\nConnection: close\r\n\r\n",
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

