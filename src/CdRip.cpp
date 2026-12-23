#include <xtl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <string>
#include <vector>
#include <new>
#include "CdRip.h"
extern "C" {
#ifdef DISC360_LIBOPUS
#include <opus.h>
#endif
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswresample/swresample.h>
#include <libavutil/base64.h>
#include <libavutil/opt.h>
#include <libavutil/intreadwrite.h>
#include <libavutil/mem.h>
}
namespace
{
    const unsigned framesPerSector = 588;
    const unsigned batch = 48;
    const unsigned edgeFrames = 5 * framesPerSector;
    const DWORD MostRetrying = 30000;       // ms after which a place that can't be read isn't tried again

    // Prevent RXDK's protected store-conditional sequence from being split.
    __attribute__((optnone)) void PublishProgress(volatile LONG& progress, LONG value)
    {
        InterlockedExchange(&progress, value);
    }

    bool Cancelled(HANDLE stop, HANDLE cancel)
    {
        return WaitForSingleObject(stop, 0) == WAIT_OBJECT_0 ||
               WaitForSingleObject(cancel, 0) == WAIT_OBJECT_0;
    }

    struct OutputFile
    {
        HANDLE handle;
        DWORD error;                        // Why a write failed: FFmpeg only passes on that it did.
    };

    int WriteOutput(void* opaque, const uint8_t* bytes, int count)
    {
        auto& file = *static_cast<OutputFile*>(opaque);
        DWORD written = 0;
        if (WriteFile(file.handle, bytes, count, &written, NULL) && written == unsigned(count)) return count;
        file.error = GetLastError();
        if (!file.error) file.error = ERROR_DISK_FULL;
        return AVERROR(EIO);
    }

    int64_t SeekOutput(void* opaque, int64_t offset, int whence)
    {
        HANDLE file = static_cast<OutputFile*>(opaque)->handle;
        if (whence == AVSEEK_SIZE)
        {
            LARGE_INTEGER size;
            return GetFileSizeEx(file, &size) ? size.QuadPart : AVERROR(EIO);
        }
        whence &= ~AVSEEK_FORCE;
        if (whence < SEEK_SET || whence > SEEK_END ||
            offset < INT32_MIN || offset > INT32_MAX)
            return AVERROR(EINVAL);
        const DWORD position = SetFilePointer(file, LONG(offset), NULL, whence);
        return position == INVALID_SET_FILE_POINTER ? AVERROR(EIO) : int64_t(position);
    }

    using Checksum = disc360_accuraterip_crc;

    int EncodeAudio(AVCodecContext* codec, AVFormatContext* output, AVFrame* frame, AVPacket* packet)
    {
        int result = avcodec_send_frame(codec, frame);
        if (result < 0) return result;
        while ((result = avcodec_receive_packet(codec, packet)) >= 0)
        {
            result = av_write_frame(output, packet);
            av_packet_unref(packet);
            if (result < 0) return result;
        }
        return result == (frame ? AVERROR(EAGAIN) : AVERROR_EOF) ? 0 : result;
    }

    void WriteVorbisComments(AVFormatContext* output, const CdMetadata& metadata, unsigned index,
                             unsigned tracks, const char* isrc)
    {
        const auto& track = metadata.tracks[index];
        const struct { const char* key; const char* value; bool multiple; } tags[] = {
            {"ALBUMARTIST", metadata.artist}, {"MUSICBRAINZ_ALBUMID", metadata.releaseId},
            {"MUSICBRAINZ_RELEASEGROUPID", metadata.releaseGroupId},
            {"MUSICBRAINZ_RELEASETRACKID", track.track_id}, {"MUSICBRAINZ_TRACKID", track.recording_id},
            {"LABEL", *metadata.labels ? metadata.labels : metadata.label, true},
            {"CATALOGNUMBER", *metadata.catalogs ? metadata.catalogs : metadata.catalog, true},
            {"ISRC", *track.isrcs ? track.isrcs : isrc, true},
            {"MUSICBRAINZ_ARTISTID", track.artist_ids, true},
            {"MUSICBRAINZ_ALBUMARTISTID", metadata.album_artist_ids, true},
            {"ARTISTS", track.artists, true}, {"ARTISTSORT", track.artist_sort},
            {"ALBUMARTISTSORT", metadata.album_artist_sort}, {"ALBUMSORT", metadata.album_sort},
            {"ORIGINALDATE", metadata.original_date}, {"RELEASETYPE", metadata.release_type, true},
            {"DISCSUBTITLE", metadata.disc_subtitle}, {"COMPOSER", track.composers, true},
            {"LYRICIST", track.lyricists, true}, {"PRODUCER", track.producers, true},
            {"PERFORMER", track.performers, true}, {"WRITER", track.writers, true},
            {"GENRE", metadata.genre, true}, {"BARCODE", metadata.barcode}, {"RELEASECOUNTRY", metadata.country},
            {"RELEASESTATUS", metadata.status}, {"MEDIA", metadata.media}, {"PACKAGING", metadata.packaging},
            {"LANGUAGE", metadata.language}, {"SCRIPT", metadata.script},
            {"DISAMBIGUATION", metadata.disambiguation}, {"METADATASOURCE", metadata.metadataSource},
            {"CDDBID", metadata.cddbId}
        };
        for (const auto& tag : tags)
        {
            const char* value = tag.value;
            while (*value)
            {
                const char* end = tag.multiple ? strstr(value, "; ") : NULL;
                const std::string entry(value, end ? end : value + strlen(value));
                av_dict_set(&output->metadata, tag.key, entry.c_str(), AV_DICT_MULTIKEY);
                if (!end) break;
                value = end + 2;
            }
        }
        if (strlen(metadata.original_date) >= 4)
            av_dict_set(&output->metadata, "ORIGINALYEAR", std::string(metadata.original_date, 4).c_str(), 0);
        av_dict_set_int(&output->metadata, "TRACKTOTAL", tracks, 0);
        if (metadata.discNumber) av_dict_set_int(&output->metadata, "DISCNUMBER", metadata.discNumber, 0);
        if (metadata.disc_total) av_dict_set_int(&output->metadata, "DISCTOTAL", metadata.disc_total, 0);
    }

    bool CoverSize(const CdMetadata& metadata, unsigned& width, unsigned& height)
    {
        const BYTE* data = metadata.cover;
        const unsigned size = metadata.coverSize;
        width = height = 0;
        if (!data || size < 24) return false;
        if (metadata.coverPng)
        {
            width = AV_RB32(data + 16);
            height = AV_RB32(data + 20);
        }
        else
        {
            for (unsigned i = 2; i + 8 < size;)
            {
                if (data[i++] != 0xff) break;
                const BYTE marker = data[i++];
                if (marker == 0xff) { --i; continue; }
                const unsigned length = AV_RB16(data + i);
                if (length < 2 || length > size - i) break;
                if ((marker == 0xc0 || marker == 0xc1 || marker == 0xc2) && length >= 7)
                {
                    height = AV_RB16(data + i + 3);
                    width = AV_RB16(data + i + 5);
                    break;
                }
                i += length;
            }
        }
        return width && height && width <= INT_MAX && height <= INT_MAX;
    }

    AVStream* ConfigureCover(AVFormatContext* output, const CdMetadata& metadata)
    {
        unsigned width, height;
        if (!CoverSize(metadata, width, height)) return NULL;
        AVStream* picture = avformat_new_stream(output, NULL);
        if (!picture) return NULL;
        picture->disposition = AV_DISPOSITION_ATTACHED_PIC;
        picture->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
        picture->codecpar->codec_id = metadata.coverPng ? AV_CODEC_ID_PNG : AV_CODEC_ID_MJPEG;
        picture->codecpar->width = width;
        picture->codecpar->height = height;
        av_dict_set(&picture->metadata, "comment", "Cover (front)", 0);
        return picture;
    }

    // The cover in Ogg files: a FLAC picture block as a base64 comment
    int AddPictureComment(AVFormatContext* output, const CdMetadata& metadata)
    {
        unsigned width, height;
        if (!CoverSize(metadata, width, height)) return 0;
        const char* mime = metadata.coverPng ? "image/png" : "image/jpeg";
        const unsigned mimeSize = unsigned(strlen(mime));
        const unsigned size = 32 + mimeSize + metadata.coverSize;
        const size_t textSize = AV_BASE64_SIZE(size);
        BYTE* block = static_cast<BYTE*>(av_malloc(size));
        char* text = static_cast<char*>(av_malloc(textSize));
        if (!block || !text)
        {
            av_free(block);
            av_free(text);
            return AVERROR(ENOMEM);
        }
        BYTE* p = block;
        AV_WB32(p, 3); // Front cover
        AV_WB32(p + 4, mimeSize);
        memcpy(p + 8, mime, mimeSize);
        p += 8 + mimeSize;
        AV_WB32(p, 0); // No description
        AV_WB32(p + 4, width);
        AV_WB32(p + 8, height);
        AV_WB32(p + 12, metadata.coverPng ? 32 : 24);
        AV_WB32(p + 16, 0);
        AV_WB32(p + 20, metadata.coverSize);
        memcpy(p + 24, metadata.cover, metadata.coverSize);
        av_base64_encode(text, int(textSize), block, size);
        av_free(block);
        return av_dict_set(&output->metadata, "METADATA_BLOCK_PICTURE", text, AV_DICT_DONT_STRDUP_VAL);
    }

    void ReadTrackIsrc(XboxOpticalDrive& drive, unsigned track, char (&isrc)[13])
    {
        const BYTE cdb[] = {0x42, 0, 0x40, 3, 0, 0, BYTE(track), 0, 24, 0};
        __declspec(align(16)) BYTE response[24] = {};
        BYTE sense[18];
        unsigned bytes;
        if (drive.ReadOpticalInfo(cdb, sizeof(cdb), response, sizeof(response), bytes, sense) != S_OK ||
            bytes < 24 || AV_RB16(response + 2) < 20 ||
            response[4] != 3 || response[6] != track || !(response[8] & 0x80))
            return;
        for (unsigned i = 0; i < 12; ++i)
        {
            const BYTE value = response[9 + i];
            const bool letter = value >= 'A' && value <= 'Z';
            const bool digit = value >= '0' && value <= '9';
            if (!(i < 2 ? letter : i < 5 ? letter || digit : digit)) return;
        }
        memcpy(isrc, response + 9, 12);
    }

    void AddId3Text(std::vector<BYTE>& tag, const char (&frame)[5], const char* text,
                    const char* description = NULL)
    {
        if (!text[0]) return;
        WCHAR wide[257];
        const int count = MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, ARRAYSIZE(wide));
        if (count <= 1) return;
        const unsigned prefix = description ? unsigned(strlen(description)) * 2 + 4 : 0;
        const unsigned length = 3 + prefix + (count - 1) * 2;
        const size_t start = tag.size();
        tag.resize(start + 10 + length);
        BYTE* output = tag.data() + start;
        memcpy(output, frame, 4);
        AV_WB32(output + 4, length);
        output[10] = 1;
        output[11] = 0xff;
        output[12] = 0xfe;
        BYTE* value = output + 13;
        if (description)
        {
            while (*description)
            {
                AV_WL16(value, BYTE(*description++));
                value += 2;
            }
            AV_WL16(value, 0);
            AV_WL16(value + 2, 0xfeff);
            value += 4;
        }
        for (int i = 0; i < count - 1; ++i)
            AV_WL16(value + i * 2, wide[i]);
    }

    bool AppendId3Tag(AVIOContext* io, const CdMetadata& metadata, unsigned track, unsigned position, unsigned total,
                      const char* isrc)
    {
        const CdTrackMetadata& entry = metadata.tracks[track];
        std::vector<BYTE> frames;
        AddId3Text(frames, "TIT2", entry.title);
        AddId3Text(frames, "TPE1", entry.artist);
        AddId3Text(frames, "TPE2", metadata.artist);
        AddId3Text(frames, "TALB", metadata.album);
        AddId3Text(frames, "TCON", metadata.genre);
        AddId3Text(frames, "TPUB", *metadata.labels ? metadata.labels : metadata.label);
        AddId3Text(frames, "TCOM", entry.composers);
        AddId3Text(frames, "TEXT", entry.lyricists);
        AddId3Text(frames, "TSOP", entry.artist_sort);
        AddId3Text(frames, "TSO2", metadata.album_artist_sort);
        AddId3Text(frames, "TSOA", metadata.album_sort);
        AddId3Text(frames, "TMED", metadata.media);
        AddId3Text(frames, "TLAN", metadata.language);
        AddId3Text(frames, "TXXX", *metadata.catalogs ? metadata.catalogs : metadata.catalog, "CATALOGNUMBER");
        AddId3Text(frames, "TXXX", metadata.date, "RELEASEDATE");
        // The names other taggers use in ID3
        AddId3Text(frames, "TXXX", metadata.releaseId, "MusicBrainz Album Id");
        AddId3Text(frames, "TXXX", metadata.releaseGroupId, "MusicBrainz Release Group Id");
        AddId3Text(frames, "TXXX", metadata.album_artist_ids, "MusicBrainz Album Artist Id");
        AddId3Text(frames, "TXXX", entry.artist_ids, "MusicBrainz Artist Id");
        AddId3Text(frames, "TXXX", entry.track_id, "MusicBrainz Release Track Id");
        AddId3Text(frames, "TXXX", metadata.release_type, "MusicBrainz Album Type");
        AddId3Text(frames, "TXXX", metadata.status, "MusicBrainz Album Status");
        AddId3Text(frames, "TXXX", metadata.country, "MusicBrainz Album Release Country");
        AddId3Text(frames, "TXXX", entry.artists, "ARTISTS");
        AddId3Text(frames, "TXXX", entry.writers, "WRITER");
        AddId3Text(frames, "TXXX", entry.producers, "PRODUCER");
        AddId3Text(frames, "TXXX", entry.performers, "PERFORMER");
        AddId3Text(frames, "TXXX", metadata.barcode, "BARCODE");
        AddId3Text(frames, "TXXX", metadata.original_date, "ORIGINALDATE");
        AddId3Text(frames, "TXXX", metadata.disc_subtitle, "DISCSUBTITLE");
        AddId3Text(frames, "TXXX", metadata.packaging, "PACKAGING");
        AddId3Text(frames, "TXXX", metadata.script, "SCRIPT");
        AddId3Text(frames, "TXXX", metadata.disambiguation, "DISAMBIGUATION");
        AddId3Text(frames, "TXXX", metadata.metadataSource, "METADATASOURCE");
        if (entry.recording_id[0])
        {
            const char owner[] = "http://musicbrainz.org";
            const unsigned length = unsigned(sizeof(owner) + strlen(entry.recording_id));
            const size_t start = frames.size();
            frames.resize(start + 10 + length);
            memcpy(frames.data() + start, "UFID", 4);
            AV_WB32(frames.data() + start + 4, length);
            memcpy(frames.data() + start + 10, owner, sizeof(owner));
            memcpy(frames.data() + start + 10 + sizeof(owner), entry.recording_id, length - sizeof(owner));
        }
        char number[20];
        if (metadata.album[0])
        {
            sprintf_s(number, sizeof(number), "%u/%u", position, total);
            AddId3Text(frames, "TRCK", number);
            if (metadata.disc_total) sprintf_s(number, sizeof(number), "%u/%u", metadata.discNumber, metadata.disc_total);
            else sprintf_s(number, sizeof(number), "%u", metadata.discNumber);
            AddId3Text(frames, "TPOS", number);
        }
        if (strlen(metadata.date) >= 4)
        {
            char year[5] = {};
            memcpy(year, metadata.date, 4);
            AddId3Text(frames, "TYER", year);
        }
        if (strlen(metadata.original_date) >= 4)
        {
            char year[5] = {};
            memcpy(year, metadata.original_date, 4);
            AddId3Text(frames, "TORY", year);
        }
        AddId3Text(frames, "TSRC", isrc);
        if (metadata.coverSize)
        {
            const char* mime = metadata.coverPng ? "image/png" : "image/jpeg";
            const unsigned mimeSize = unsigned(strlen(mime)) + 1;
            const unsigned length = 1 + mimeSize + 2 + metadata.coverSize;
            const size_t start = frames.size();
            frames.resize(start + 13 + mimeSize); // The picture itself is written from where it is.
            BYTE* output = frames.data() + start;
            memcpy(output, "APIC", 4);
            AV_WB32(output + 4, length);
            memcpy(output + 11, mime, mimeSize);
            output[11 + mimeSize] = 3; // Front cover; empty description follows.
        }
        if (frames.empty()) return true;
        const int64_t end = avio_size(io);
        const unsigned frameBytes = unsigned(frames.size()) + metadata.coverSize;
        const unsigned tagSize = 10 + frameBytes;
        if (end < 8 || end > INT32_MAX - int64_t(tagSize) - 9 || avio_seek(io, end, SEEK_SET) != end)
            return false;
        const BYTE header[] = {'I', 'D', '3', 3, 0, 0, BYTE((frameBytes >> 21) & 127),
                               BYTE((frameBytes >> 14) & 127), BYTE((frameBytes >> 7) & 127),
                               BYTE(frameBytes & 127)};
        avio_write(io, reinterpret_cast<const unsigned char*>("ID3 "), 4);
        avio_wl32(io, tagSize);
        avio_write(io, header, sizeof(header));
        avio_write(io, frames.data(), int(frames.size()));
        if (metadata.coverSize) avio_write(io, metadata.cover, metadata.coverSize);
        if (tagSize & 1) avio_w8(io, 0);
        const int64_t taggedEnd = avio_tell(io);
        if (avio_seek(io, 4, SEEK_SET) != 4) return false;
        avio_wl32(io, uint32_t(taggedEnd - 8));
        avio_flush(io);
        return io->error >= 0;
    }
}

namespace
{
    // One output file: container, encoder and tags. Takes 44.1 kHz stereo in the order of the disc (little-endian).
    class TrackWriter
    {
    public:
        TrackWriter() { memset(this, 0, sizeof(*this)); m_file.handle = INVALID_HANDLE_VALUE; }
        ~TrackWriter() { Close(); }

        HRESULT Open(const char* path, const CdRipOptions& options, const CdMetadata& metadata, unsigned track,
                     unsigned number, unsigned tracks, unsigned frames, const char* isrc,
                     HANDLE stop, HANDLE cancel)
        {
            m_stop = stop;
            m_cancel = cancel;
            m_format = options.format;
            m_metadata = &metadata;
            m_track = track;
            m_number = number;
            m_tracks = tracks;
            m_length = frames;
            m_isrc = isrc;
            // A partial file from before a power cut may still be there.
            m_file.handle = CreateFile(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
            if (m_file.handle == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
            const int result = OpenOutput(options, number);
            return result < 0 ? Error(result) : S_OK;
        }

        HRESULT Write(const BYTE* pcm, unsigned frames)
        {
            int result = 0;
            if (m_format == DISC360_EXTRACT_WAV)
            {
                m_packet->data = const_cast<BYTE*>(pcm);
                m_packet->size = frames * 4;
                m_packet->pts = m_packet->dts = m_position;
                m_packet->duration = frames;
                result = av_write_frame(m_output, m_packet);
                av_packet_unref(m_packet);
                m_position += frames;
            }
            else
            {
                for (unsigned done = 0; done < frames && result >= 0;)
                {
                    int16_t samples[512 * 2];
                    const unsigned count = min(frames - done, 512u);
                    for (unsigned i = 0; i < count * 2; ++i)
                        samples[i] = static_cast<int16_t>(AV_RL16(pcm + done * 4 + i * 2));
                    result = m_format == DISC360_EXTRACT_OPUS ? Resample(samples, count) : EncodeFlac(samples, count);
                    done += count;
                }
            }
            return result < 0 ? Error(result) : S_OK;
        }

        HRESULT Finish()
        {
            int result = 0;
            if (m_format == DISC360_EXTRACT_OPUS) result = FinishOpus();
            if (result >= 0 && m_encoder)
            {
                if (m_buffered) result = SendFrame();
                if (result >= 0) result = EncodeAudio(m_encoder, m_output, NULL, m_packet);
            }
            if (result >= 0) result = av_write_trailer(m_output);
            if (result >= 0 && m_format == DISC360_EXTRACT_WAV &&
                !AppendId3Tag(m_io, *m_metadata, m_track, m_number, m_tracks, m_isrc)) result = AVERROR(EIO);
            if (result >= 0) result = m_io->error;
            if (result < 0) return Error(result);
            return FlushFileBuffers(m_file.handle) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
        }

        void Close()
        {
            av_packet_free(&m_packet);
            av_frame_free(&m_frame);
            avcodec_free_context(&m_encoder);
            swr_free(&m_resampler);
#ifdef DISC360_LIBOPUS
            StopOpus();
#endif
            avformat_free_context(m_output);
            m_output = NULL;
            if (m_io) av_freep(&m_io->buffer);
            avio_context_free(&m_io);
            if (m_file.handle != INVALID_HANDLE_VALUE) CloseHandle(m_file.handle);
            m_file.handle = INVALID_HANDLE_VALUE;
        }

    private:
        HRESULT Error(int result) const
        {
            if (m_file.error) return HRESULT_FROM_WIN32(m_file.error);
            return result == AVERROR(ENOMEM) ? E_OUTOFMEMORY : E_FAIL;
        }

        int OpenOutput(const CdRipOptions& options, unsigned number)
        {
            const char* const muxers[] = {"flac", "wav", "opus"};
            int result = avformat_alloc_output_context2(&m_output, NULL, muxers[m_format], NULL);
            if (result < 0) return result;
            // Written in blocks of this size from the start of the file: whole clusters
            const int bufferSize = 128 * 1024;
            uint8_t* buffer = static_cast<uint8_t*>(av_malloc(bufferSize));
            if (buffer) m_io = avio_alloc_context(buffer, bufferSize, 1, &m_file, NULL, WriteOutput, SeekOutput);
            if (!m_io) av_free(buffer);
            m_packet = av_packet_alloc();
            if (!m_io || !m_packet) return AVERROR(ENOMEM);
            m_output->pb = m_io;
            m_output->flags |= AVFMT_FLAG_CUSTOM_IO;
            AVStream* audio = avformat_new_stream(m_output, NULL);
            if (!audio) return AVERROR(ENOMEM);
            const unsigned rate = m_format == DISC360_EXTRACT_OPUS ? 48000 : 44100;
            audio->time_base = AVRational{1, int(rate)};
            const CdMetadata& metadata = *m_metadata;
            av_dict_set(&m_output->metadata, "title", metadata.tracks[m_track].title, 0);
            av_dict_set(&m_output->metadata, "artist", metadata.tracks[m_track].artist, 0);
            av_dict_set(&m_output->metadata, "album", metadata.album, 0);
            av_dict_set(&m_output->metadata, "date", metadata.date, 0);
            AVStream* cover = NULL;
            if (m_format == DISC360_EXTRACT_WAV)
            {
                audio->codecpar->codec_type = AVMEDIA_TYPE_AUDIO;
                audio->codecpar->codec_id = AV_CODEC_ID_PCM_S16LE;
                audio->codecpar->sample_rate = rate;
                audio->codecpar->bits_per_coded_sample = 16;
                audio->codecpar->block_align = 4;
                av_channel_layout_default(&audio->codecpar->ch_layout, 2);
                const char* end = strstr(metadata.genre, "; "); // INFO has room for one
                const std::string genre(metadata.genre, end ? end - metadata.genre : strlen(metadata.genre));
                av_dict_set(&m_output->metadata, "genre", genre.c_str(), 0);
                av_dict_set_int(&m_output->metadata, "track", number, 0);
            }
            else
            {
                av_dict_set_int(&m_output->metadata, "TRACKNUMBER", number, 0);
                WriteVorbisComments(m_output, metadata, m_track, m_tracks, m_isrc);
                result = m_format == DISC360_EXTRACT_OPUS ? OpenOpus(options, audio->codecpar)
                                                          : OpenFlac(audio->codecpar);
                if (result >= 0 && m_format == DISC360_EXTRACT_FLAC) cover = ConfigureCover(m_output, metadata);
                else if (result >= 0) result = AddPictureComment(m_output, metadata);
                if (result < 0) return result;
                if (m_format == DISC360_EXTRACT_OPUS)
                {
                    // The Ogg muxer copies those of the file to the stream and keeps one of each name.
                    av_dict_free(&audio->metadata);
                    audio->metadata = m_output->metadata;
                    m_output->metadata = NULL;
                }
            }
            result = avformat_write_header(m_output, NULL);
            if (result < 0 || !cover) return result;
            result = av_new_packet(m_packet, metadata.coverSize);
            if (result < 0) return result;
            memcpy(m_packet->data, metadata.cover, metadata.coverSize);
            m_packet->stream_index = cover->index;
            m_packet->flags = AV_PKT_FLAG_KEY;
            m_packet->pts = m_packet->dts = 0;
            result = av_write_frame(m_output, m_packet);
            av_packet_unref(m_packet);
            return result;
        }

        int OpenFlac(AVCodecParameters* parameters)
        {
            const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_FLAC);
            if (!codec) return AVERROR_ENCODER_NOT_FOUND;
            m_encoder = avcodec_alloc_context3(codec);
            if (!m_encoder) return AVERROR(ENOMEM);
            m_encoder->sample_rate = 44100;
            m_encoder->sample_fmt = AV_SAMPLE_FMT_S16;
            m_encoder->time_base = AVRational{1, 44100};
            m_encoder->compression_level = 5;
            m_encoder->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
            av_channel_layout_default(&m_encoder->ch_layout, 2);
            int result = avcodec_open2(m_encoder, codec, NULL);
            if (result < 0) return result;
            m_frame = av_frame_alloc();
            if (!m_frame) return AVERROR(ENOMEM);
            m_frame->format = m_encoder->sample_fmt;
            m_frame->sample_rate = m_encoder->sample_rate;
            av_channel_layout_default(&m_frame->ch_layout, 2);
            m_frame->nb_samples = m_encoder->frame_size;
            if (m_frame->nb_samples <= 0) return AVERROR(EINVAL);
            result = av_frame_get_buffer(m_frame, 0);
            return result < 0 ? result : avcodec_parameters_from_context(parameters, m_encoder);
        }

        int SendFrame()
        {
            m_frame->nb_samples = m_buffered;
            m_frame->pts = m_position;
            m_position += m_buffered;
            m_buffered = 0;
            const int result = EncodeAudio(m_encoder, m_output, m_frame, m_packet);
            m_frame->nb_samples = m_encoder->frame_size;
            return result < 0 ? result : av_frame_make_writable(m_frame);
        }

        int EncodeFlac(const int16_t* samples, unsigned count)
        {
            int result = 0;
            while (count && result >= 0)
            {
                const unsigned size = min(count, unsigned(m_encoder->frame_size) - m_buffered);
                memcpy(m_frame->data[0] + m_buffered * 4, samples, size * 4);
                samples += size * 2;
                count -= size;
                m_buffered += size;
                if (m_buffered == unsigned(m_encoder->frame_size)) result = SendFrame();
            }
            return result;
        }

#ifdef DISC360_LIBOPUS
        int OpenOpus(const CdRipOptions& options, AVCodecParameters* parameters)
        {
            opus_int32 delay = 0;
            for (unsigned i = 0; i < 6; ++i)                        // One encoder for each hardware thread of the mask.
            {
                if (!(options.opusProcessors ? options.opusProcessors >> i & 1 : !i)) continue;
                int error;
                OpusEncoder* opus = opus_encoder_create(48000, 2, OPUS_APPLICATION_AUDIO, &error);
                if (!opus) return AVERROR(ENOMEM);
                m_opus[m_encoders++] = opus;
                if (opus_encoder_ctl(opus, OPUS_SET_BITRATE(options.opusBitrate ? options.opusBitrate : 192000)) != OPUS_OK ||
                    opus_encoder_ctl(opus, OPUS_SET_VBR(1)) != OPUS_OK ||
                    opus_encoder_ctl(opus, OPUS_SET_VBR_CONSTRAINT(0)) != OPUS_OK ||
                    opus_encoder_ctl(opus, OPUS_SET_COMPLEXITY(10)) != OPUS_OK ||
                    opus_encoder_ctl(opus, OPUS_SET_LSB_DEPTH(16)) != OPUS_OK ||
                    opus_encoder_ctl(opus, OPUS_GET_LOOKAHEAD(&delay)) != OPUS_OK) return AVERROR(EINVAL);
            }
            // One piece is filled while the others are encoded. With less memory there are fewer: the rest is the host title's.
            while (m_pieces < m_encoders + (m_encoders > 1))
            {
                MEMORYSTATUS memory;
                GlobalMemoryStatus(&memory);
                if (m_pieces && memory.dwAvailPhys < 32 * 1024 * 1024) break;
                OpusPiece* piece = static_cast<OpusPiece*>(malloc(sizeof(OpusPiece)));
                if (!piece) break;
                piece->done = CreateEvent(NULL, FALSE, FALSE, NULL);
                if (!piece->done) { free(piece); break; }
                piece->before = 0;
                m_piece[m_pieces++] = piece;
            }
            m_ready = CreateSemaphore(NULL, 0, 16, NULL);
            if (!m_pieces || !m_ready) return AVERROR(ENOMEM);
            for (unsigned i = 0, next = 0; i < m_encoders; ++i, ++next)
            {
                while (options.opusProcessors && !(options.opusProcessors >> next & 1)) ++next;
                m_threads[i] = StartCdThread(EncodePieces, this, options.opusProcessors ? next : options.encodeProcessor,
                    128 * 1024);                                    // libopus takes 60 KB: its arrays are on the stack.
                if (!m_threads[i]) return AVERROR(ENOMEM);
                if (options.opusProcessors) SetThreadPriority(m_threads[i], THREAD_PRIORITY_BELOW_NORMAL);
            }
            m_skip = delay;

            const unsigned headSize = 19;
            BYTE* head = static_cast<BYTE*>(av_mallocz(headSize + AV_INPUT_BUFFER_PADDING_SIZE));
            if (!head) return AVERROR(ENOMEM);
            memcpy(head, "OpusHead", 8);
            head[8] = 1; // Version
            head[9] = 2; // Channels
            AV_WL16(head + 10, m_skip);
            AV_WL32(head + 12, 44100); // The rate before; players use 48 kHz.
            parameters->extradata = head;
            parameters->extradata_size = headSize;
            parameters->codec_type = AVMEDIA_TYPE_AUDIO;
            parameters->codec_id = AV_CODEC_ID_OPUS;
            parameters->sample_rate = 48000;
            parameters->frame_size = OpusFrame;
            parameters->initial_padding = m_skip;
            av_channel_layout_default(&parameters->ch_layout, 2);

            // 44.1 to 48 kHz is 160/147: an exact bank of 160 phases, flat to 20 kHz, images below
            // -110 dB up to 18 kHz.
            int result = swr_alloc_set_opts2(&m_resampler, &parameters->ch_layout, AV_SAMPLE_FMT_FLT, 48000,
                                             &parameters->ch_layout, AV_SAMPLE_FMT_S16, 44100, 0, NULL);
            if (result < 0) return result;
            av_opt_set_sample_fmt(m_resampler, "internal_sample_fmt", AV_SAMPLE_FMT_FLTP, 0);
            av_opt_set_int(m_resampler, "filter_size", 64, 0);
            av_opt_set_double(m_resampler, "cutoff", 0.96, 0);
            av_opt_set_double(m_resampler, "kaiser_beta", 11, 0);
            av_opt_set_int(m_resampler, "exact_rational", 1, 0);
            m_length = (m_length * 160 + 146) / 147;
            return swr_init(m_resampler);
        }

        // A track is encoded in pieces of six seconds by several encoders at once. Each starts a second before its piece; what comes
        // out for that is left out. Around the seam nothing is predicted from the frame before, so a decoder doesn't notice that
        // it came from another encoder.
        enum { OpusFrame = 960, Piece = 300, Before = 50, MostBytes = 1276, Encoders = 6 };       // 20 ms, in those
        struct OpusPiece
        {
            HANDLE done;
            unsigned before, frames;            // frames: all of them, with those before
            bool last;
            volatile int result;
            unsigned short sizes[Piece];
            BYTE data[Piece * MostBytes];
            float pcm[(Before + Piece) * OpusFrame * 2];
        };

        int EncodePiece(OpusEncoder* opus, OpusPiece& piece)
        {
            if (opus_encoder_ctl(opus, OPUS_RESET_STATE) != OPUS_OK) return AVERROR(EINVAL);
            BYTE* to = piece.data;
            for (unsigned i = 0; i < piece.frames && !m_quit; ++i)
            {
                const bool seam = (piece.before && (i == piece.before || i + 1 == piece.before)) || (!piece.last && i + 1 == piece.frames);
                opus_encoder_ctl(opus, OPUS_SET_PREDICTION_DISABLED(seam));
                const int size = opus_encode_float(opus, piece.pcm + i * OpusFrame * 2, OpusFrame, to, MostBytes);
                if (size < 0) return AVERROR(EINVAL);
                if (i < piece.before) continue;
                piece.sizes[i - piece.before] = static_cast<unsigned short>(size);
                to += size;
            }
            return 0;
        }

        static DWORD WINAPI EncodePieces(void* context)
        {
            DISC360_THREAD("Opus encoder");
            auto& self = *static_cast<TrackWriter*>(context);
            OpusEncoder* opus = self.m_opus[InterlockedIncrement(&self.m_started) - 1];
            for (;;)
            {
                WaitForSingleObject(self.m_ready, INFINITE);
                if (self.m_quit) return 0;
                OpusPiece& piece = *self.m_piece[unsigned(InterlockedIncrement(&self.m_taken) - 1) % self.m_pieces];
                piece.result = self.EncodePiece(opus, piece);
                SetEvent(piece.done);
            }
        }

        void StopOpus()
        {
            m_quit = 1;
            if (m_ready) ReleaseSemaphore(m_ready, Encoders, NULL);
            for (HANDLE& thread : m_threads)
            {
                if (!thread) continue;
                WaitForSingleObject(thread, INFINITE);
                CloseHandle(thread);
                thread = NULL;
            }
            // Only now: a thread doesn't have the encoder of its own number, they take them in the order they start.
            for (OpusEncoder*& opus : m_opus)
            {
                if (opus) opus_encoder_destroy(opus);
                opus = NULL;
            }
            while (m_pieces)
            {
                OpusPiece* piece = m_piece[--m_pieces];
                CloseHandle(piece->done);
                free(piece);
            }
            if (m_ready) CloseHandle(m_ready);
            m_ready = NULL;
        }

        int WritePiece()                                        // the next one, when it is ready
        {
            OpusPiece& piece = *m_piece[m_written++ % m_pieces];
            while (WaitForSingleObject(piece.done, 50) == WAIT_TIMEOUT)
                if (Cancelled(m_stop, m_cancel)) return AVERROR_EXIT;
            if (piece.result < 0) return piece.result;
            BYTE* data = piece.data;
            for (unsigned i = 0; i < piece.frames - piece.before; ++i)
            {
                const uint64_t end = m_length + m_skip;         // The last one is cut to the exact length.
                m_packet->data = data;
                m_packet->size = piece.sizes[i];
                m_packet->pts = m_packet->dts = int64_t(m_position) - m_skip;
                m_packet->duration = int(min(end - m_position, uint64_t(OpusFrame)));
                m_packet->flags = AV_PKT_FLAG_KEY;
                m_position += OpusFrame;
                data += piece.sizes[i];
                const int result = av_write_frame(m_output, m_packet);
                av_packet_unref(m_packet);
                if (result < 0) return result;
            }
            return 0;
        }

        unsigned Room() const { return (m_piece[m_filling % m_pieces]->before + Piece) * OpusFrame; }

        int EncodeOpus(bool last)                               // the piece that has been filled
        {
            OpusPiece& piece = *m_piece[m_filling % m_pieces];
            const unsigned frames = piece.frames = m_buffered / OpusFrame;
            piece.last = last;
            ++m_filling;
            ReleaseSemaphore(m_ready, 1, NULL);
            int result = 0;
            while (result >= 0 && (last ? m_written < m_filling : m_filling - m_written >= m_pieces)) result = WritePiece();
            if (last || result < 0) return result;
            OpusPiece& next = *m_piece[m_filling % m_pieces];   // This one again when it is the only one, it is ready then.
            memmove(next.pcm, piece.pcm + (frames - Before) * OpusFrame * 2, Before * OpusFrame * 2 * sizeof(float));
            next.before = Before;
            m_buffered = Before * OpusFrame;
            return 0;
        }

        int Resample(const int16_t* samples, unsigned count)     // NULL: the rest
        {
            const uint8_t* input = reinterpret_cast<const uint8_t*>(samples);
            while (m_made < m_length)
            {
                if (m_buffered == Room())
                {
                    const int result = EncodeOpus(false);
                    if (result < 0) return result;
                }
                uint8_t* output = reinterpret_cast<uint8_t*>(m_piece[m_filling % m_pieces]->pcm + m_buffered * 2);
                const int room = int(min(uint64_t(Room() - m_buffered), m_length - m_made));
                const int made = swr_convert(m_resampler, &output, room, samples ? &input : NULL, count);
                if (made < 0) return made;
                count = 0;
                m_buffered += made;
                m_made += made;
                if (made < room) return 0;
            }
            return 0;
        }

        int FinishOpus()
        {
            int result = Resample(NULL, 0);
            // The encoder gives everything back m_skip samples late: silence until the last frame is full.
            uint64_t silence = (m_length + m_skip + OpusFrame - 1) / OpusFrame * OpusFrame - m_made;
            while (result >= 0 && silence)
            {
                if (m_buffered == Room() && (result = EncodeOpus(false)) < 0) break;
                const unsigned count = unsigned(min(silence, uint64_t(Room() - m_buffered)));
                memset(m_piece[m_filling % m_pieces]->pcm + m_buffered * 2, 0, count * 2 * sizeof(float));
                m_buffered += count;
                silence -= count;
            }
            return result < 0 ? result : EncodeOpus(true);
        }
#else
        int OpenOpus(const CdRipOptions&, AVCodecParameters*) { return AVERROR(ENOSYS); }
        int Resample(const int16_t*, unsigned) { return AVERROR(ENOSYS); }
        int FinishOpus() { return AVERROR(ENOSYS); }
#endif

        OutputFile m_file;
        disc360_cd_extract_format m_format;
        HANDLE m_stop, m_cancel;
        const CdMetadata* m_metadata;
        const char* m_isrc;
        unsigned m_track, m_number, m_tracks, m_buffered;
        uint64_t m_length, m_position;      // in samples of the file
#ifdef DISC360_LIBOPUS
        OpusEncoder* m_opus[Encoders];
        HANDLE m_threads[Encoders], m_ready;    // m_ready counts the pieces that wait for an encoder
        OpusPiece* m_piece[Encoders + 1];
        unsigned m_encoders, m_pieces;
        unsigned m_filling, m_written;          // pieces since the start
        volatile LONG m_started, m_taken, m_quit;
        unsigned m_skip;                        // the encoder's delay, which players leave out
        uint64_t m_made;                        // samples that have come from the resampler
#endif
        AVFormatContext* m_output;
        AVIOContext* m_io;
        AVCodecContext* m_encoder;
        SwrContext* m_resampler;
        AVFrame* m_frame;
        AVPacket* m_packet;
    };

    // Encodes and writes on its own thread, so that the drive keeps reading meanwhile.
    class EncoderThread
    {
    public:
        explicit EncoderThread(TrackWriter& writer) : m_writer(writer), m_storage(NULL), m_free(NULL), m_filled(NULL),
            m_thread(NULL), m_status(S_OK), m_next(0), m_busy(0), m_waited(0) {}
        ~EncoderThread()
        {
            Join();
            if (m_free) CloseHandle(m_free);
            if (m_filled) CloseHandle(m_filled);
            av_free(m_storage);
        }

        HRESULT Start(unsigned processor)
        {
            m_storage = static_cast<BYTE*>(av_malloc(Blocks * batch * 2352));
            m_free = CreateSemaphore(NULL, Blocks, Blocks, NULL);
            m_filled = CreateSemaphore(NULL, 0, Blocks, NULL);
            if (!m_storage || !m_free || !m_filled) return E_OUTOFMEMORY;
            m_thread = StartCdThread(Run, this, processor);
            return m_thread ? S_OK : E_OUTOFMEMORY;
        }

        // A block to fill, or NULL when the encoder has failed. Waits while all of them are full.
        BYTE* Block()
        {
            const DWORD started = GetTickCount();
            WaitForSingleObject(m_free, INFINITE);
            m_waited += GetTickCount() - started;
            if (Status() == S_OK) return m_storage + m_next * batch * 2352;
            ReleaseSemaphore(m_free, 1, NULL);
            return NULL;
        }

        void Push(unsigned frames)          // 0: that was all
        {
            m_frames[m_next] = frames;
            m_next = (m_next + 1) % Blocks;
            ReleaseSemaphore(m_filled, 1, NULL);
        }

        DWORD Busy() const { return m_busy; }       // After Join: milliseconds of encoding and writing
        DWORD Waited() const { return m_waited; }   // and those the reader waited for it

        HRESULT Join()
        {
            if (m_thread)
            {
                WaitForSingleObject(m_free, INFINITE);
                Push(0);
                WaitForSingleObject(m_thread, INFINITE);
                CloseHandle(m_thread);
                m_thread = NULL;
            }
            return Status();
        }

    private:
        enum { Blocks = 8 };                // 5 seconds, 900 KB

        HRESULT Status() const { return m_status; }

        static DWORD WINAPI Run(void* context)
        {
            DISC360_THREAD("encoder");
            auto& self = *static_cast<EncoderThread*>(context);
            for (unsigned at = 0;; at = (at + 1) % Blocks)
            {
                WaitForSingleObject(self.m_filled, INFINITE);
                const unsigned frames = self.m_frames[at];
                if (!frames) return 0;
                const DWORD started = GetTickCount();
                if (self.m_status == S_OK) self.m_status = self.m_writer.Write(self.m_storage + at * batch * 2352, frames);
                self.m_busy += GetTickCount() - started;
                ReleaseSemaphore(self.m_free, 1, NULL);
            }
        }

        TrackWriter& m_writer;
        BYTE* m_storage;
        HANDLE m_free, m_filled, m_thread;
        volatile HRESULT m_status;
        unsigned m_next, m_frames[Blocks];
        DWORD m_busy, m_waited;
    };

    // One that is being read or, after that, finished on a thread of its own.
    struct TrackInWork
    {
        TrackInWork() : encoder(writer), reading(0) { isrc[0] = 0; }

        TrackWriter writer;
        EncoderThread encoder;
        char temporary[MAX_PATH], path[MAX_PATH], isrc[13];
        HANDLE stop, cancel;
        unsigned number, sectors, batch, format;
        DWORD started, reading, read;       // read: when the drive had finished with it
    };

    void DeleteTrack(TrackInWork* work)
    {
        work->~TrackInWork();
        free(work);
    }

    // Encodes what is left and gives the file its name, or deletes it.
    HRESULT FinishTrack(TrackInWork& work, HRESULT status)
    {
        const HRESULT encoded = work.encoder.Join();
        if (status == S_OK) status = encoded;
        if (status == S_OK) status = work.writer.Finish();
        work.writer.Close();
        if (Cancelled(work.stop, work.cancel)) status = S_FALSE;
        if (status == S_OK && !MoveFile(work.temporary, work.path)) status = HRESULT_FROM_WIN32(GetLastError());
        if (status != S_OK)
        {
            DeleteFile(work.temporary);
            return status;
        }
        char line[256];
        const DWORD now = GetTickCount();
        sprintf_s(line, sizeof(line), "CD rip track %02u: %u sectors in %u ms (drive %u, encoder %u, waiting for it %u), finished "
                  "%u ms later, format=%u, batch=%u sectors, ISRC=%s", work.number, work.sectors, unsigned(work.read - work.started),
                  unsigned(work.reading), unsigned(work.encoder.Busy()), unsigned(work.encoder.Waited()), unsigned(now - work.read),
                  work.format, work.batch, work.isrc[0] ? work.isrc : "unavailable");
        LogCdDiagnostic(line);
        return S_OK;
    }
}

HRESULT CdTrackFinisher::Wait()
{
    if (m_thread)
    {
        WaitForSingleObject(m_thread, INFINITE);
        CloseHandle(m_thread);
        m_thread = NULL;
    }
    return m_status;
}

DWORD WINAPI CdTrackFinisher::Run(void* context)
{
    DISC360_THREAD("finisher");
    auto& self = *static_cast<CdTrackFinisher*>(context);
    auto* work = static_cast<TrackInWork*>(self.m_work);
    const HRESULT status = FinishTrack(*work, S_OK);
    DeleteTrack(work);
    if (status == S_OK)
    {
        if (self.m_done) InterlockedExchange(self.m_done, DISC360_EXTRACT_COMPLETED);
        InterlockedIncrement(&self.m_completed);
    }
    else self.m_status = status;
    return 0;
}

HRESULT CdTrackFinisher::Take(void* track, unsigned processor)
{
    const HRESULT before = Wait();              // One at a time: they are complete in their order.
    m_work = track;
    m_done = m_next;
    if (before != S_OK)
    {
        auto* work = static_cast<TrackInWork*>(track);
        FinishTrack(*work, before);
        DeleteTrack(work);
        return before;
    }
    m_second = !m_second;
    m_thread = StartCdThread(Run, this, processor);
    if (m_thread) return S_OK;
    Run(this);
    return m_status;
}

HRESULT RipCdTrack(XboxOpticalDrive& drive, const XboxOpticalDrive::CdAudioProbe& disc,
                   unsigned track, int offset, HANDLE stop, HANDLE cancel,
                   const char* path, Checksum& crc, unsigned framesCompleted,
                   unsigned discFrames, volatile LONG& progress, const CdMetadata& metadata,
                   const CdRipOptions& options, const CdDiscWatch* watch,
                   CdTrackFinisher* finisher, bool* unreadable)
{
    if (unreadable) *unreadable = false;
    if (GetFileAttributes(path) != DWORD(-1)) return HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
    const auto& range = disc.tracks[track];
    const unsigned length = (range.end - range.start) * framesPerSector;
    const int first_track = track == 0, last_track = track + 1 == disc.audioTracks;
    void* storage = malloc(sizeof(TrackInWork));
    if (!storage) return E_OUTOFMEMORY;
    auto* work = new (storage) TrackInWork;
    work->stop = stop;
    work->cancel = cancel;
    work->number = range.number;
    work->sectors = length / framesPerSector;
    work->format = options.format;
    work->started = GetTickCount();
    strcpy_s(work->path, sizeof(work->path), path);
    // The track before this one may still have the first name.
    if (options.partial && *options.partial)
        sprintf_s(work->temporary, sizeof(work->temporary), "%s%s", options.partial, finisher && finisher->Second() ? "2" : "");
    else sprintf_s(work->temporary, sizeof(work->temporary), "%s.part", path);
    if (!Cancelled(stop, cancel)) ReadTrackIsrc(drive, range.number, work->isrc);
    if (!work->isrc[0]) strcpy_s(work->isrc, sizeof(work->isrc), metadata.tracks[track].isrc);
    EncoderThread& encoder = work->encoder;
    HRESULT status = work->writer.Open(work->temporary, options, metadata, track, range.number, disc.audioTracks, length, work->isrc,
                                       stop, cancel);

    // Offset correction may cross audio track boundaries, but never read
    // across a gap or into a mixed-mode data track.
    unsigned firstAudio = track, lastAudio = track;
    while (firstAudio && disc.tracks[firstAudio - 1].end == disc.tracks[firstAudio].start)
        --firstAudio;
    while (lastAudio + 1 < disc.audioTracks &&
           disc.tracks[lastAudio].end == disc.tracks[lastAudio + 1].start)
        ++lastAudio;
    const int discStart = int(disc.tracks[firstAudio].start * framesPerSector);
    const int discEnd = int(disc.tracks[lastAudio].end * framesPerSector);
    unsigned batchFrames = batch * framesPerSector;
    bool gone = false;                      // The disc has been asked for already, and isn't there.
    bool failing = false;                   // The drive hasn't given what it was asked for last,
    DWORD failed = 0;                       // since then
    BYTE* raw = static_cast<BYTE*>(av_malloc((batch + 1) * 2352));
    if (status == S_OK && !raw) status = E_OUTOFMEMORY;
    {
        if (status == S_OK) status = encoder.Start(options.encodeProcessor);
        for (unsigned pos = 0; pos < length && status == S_OK;)
        {
            if (Cancelled(stop, cancel)) { status = S_FALSE; break; }
            if (finisher && finisher->Failed()) { status = E_ABORT; break; }
            if (watch && (status = watch->check(watch->context, false)) != S_OK)
            {
                gone = true;                // The disc's end, not a bad place.
                failing = false;
                break;
            }
            // Publish one atomic snapshot for the UI, which runs on another thread.
            const unsigned trackPercent = unsigned(uint64_t(pos) * 100 / length);
            const unsigned discPercent = unsigned(uint64_t(framesCompleted + pos) * 100 / discFrames);
            PublishProgress(progress, (range.number << 16) | (trackPercent << 8) | discPercent);
            const int source = int(range.start * framesPerSector + pos) + offset;
            const unsigned count = min(length - pos, batchFrames);
            const int start = max(source, discStart);
            const int finish = min(source + int(count), discEnd);
            const unsigned sector = unsigned(start) / framesPerSector;
            if (finish > start)
            {
                const unsigned sectors = (unsigned(finish) + framesPerSector - 1) / framesPerSector - sector;
                unsigned bytes;
                const DWORD asked = GetTickCount();
                for (unsigned retry = 0; retry < 3; ++retry)
                {
                    status = drive.ReadCdAudio(sector, sectors, raw, bytes);
                    if (status == S_OK || Cancelled(stop, cancel)) break;
                    if (!failing) failed = asked;
                    failing = true;
                    // One request can take half a minute until the drive or its driver gives up.
                    if (GetTickCount() - failed >= MostRetrying) break;
                }
                work->reading += GetTickCount() - asked;
                if (status == S_OK) failing = false;
                else
                {
                    // Retain the known smaller request size on drives that reject larger reads.
                    if (batchFrames > 12 * framesPerSector && !Cancelled(stop, cancel) && GetTickCount() - failed < MostRetrying)
                    {
                        batchFrames = 12 * framesPerSector;
                        status = S_OK;
                        continue;
                    }
                    break;
                }
            }
            BYTE* block = encoder.Block();
            if (!block) break;
            // Raw CDDA is already little-endian; frames outside the audio are silent.
            memset(block, 0, count * 4);
            if (finish > start)
                memcpy(block + (start - source) * 4, raw + (unsigned(start) - sector * framesPerSector) * 4,
                       (finish - start) * 4);
            disc360_accuraterip_add_pcm(&crc, block, pos, count, length, first_track, last_track);
            encoder.Push(count);
            pos += count;
        }
    }
    av_free(raw);
    work->batch = batchFrames / framesPerSector;
    work->read = GetTickCount();
    if (Cancelled(stop, cancel)) status = S_FALSE;      // Not another request: each can take as long as the last.
    if (status != S_FALSE && watch && !gone)
    {
        const HRESULT disc = watch->check(watch->context, failing);
        if (disc != S_OK)
        {
            status = disc;
            failing = false;
        }
    }
    if (status == S_OK && finisher) return finisher->Take(work, options.encodeProcessor);
    if (failing && status != S_FALSE && unreadable)
    {
        const HRESULT encoded = work->encoder.Join();           // A full disk is more than this track's failure.
        if (encoded == S_OK) *unreadable = true;
        else status = encoded;
    }
    status = FinishTrack(*work, disc360_drive_error(status));
    DeleteTrack(work);
    return status;
}

disc360_result disc360_accuraterip_add_pcm(disc360_accuraterip_crc* crc, const void* pcm,
                                           uint32_t frame_offset, uint32_t frames,
                                           uint32_t track_frames, int first_track, int last_track)
{
    if (!crc || (frames && !pcm) || frames > SIZE_MAX / 4 || frame_offset > track_frames ||
        frames > track_frames - frame_offset) return E_INVALIDARG;
    const uint32_t first = first_track ? edgeFrames - 1 : 0;
    const uint32_t end = last_track ? (track_frames > edgeFrames ? track_frames - edgeFrames : 0)
                                    : track_frames;
    const auto* bytes = static_cast<const uint8_t*>(pcm);
    for (uint32_t i = 0; i < frames; ++i)
    {
        if (frame_offset + i < first || frame_offset + i >= end) continue;
        const uint64_t product = uint64_t(AV_RL32(bytes + i * 4)) * (frame_offset + i + 1);
        crc->v1 += uint32_t(product);
        crc->v2 += uint32_t(product) + uint32_t(product >> 32);
    }
    return S_OK;
}
