#include <xtl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <string>
#include <vector>
#include "CdRip.h"
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/intreadwrite.h>
#include <libavutil/mem.h>
}
namespace
{
    const unsigned framesPerSector = 588;
    const unsigned batch = 48;
    const unsigned edgeFrames = 5 * framesPerSector;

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

    int WriteWav(void* opaque, const uint8_t* bytes, int count)
    {
        DWORD written = 0;
        return WriteFile(opaque, bytes, count, &written, NULL) && written == unsigned(count)
            ? count : AVERROR(EIO);
    }

    int64_t SeekWav(void* opaque, int64_t offset, int whence)
    {
        if (whence == AVSEEK_SIZE) return GetFileSize(opaque, NULL);
        whence &= ~AVSEEK_FORCE;
        if (whence < SEEK_SET || whence > SEEK_END ||
            offset < INT32_MIN || offset > INT32_MAX)
            return AVERROR(EINVAL);
        const DWORD position = SetFilePointer(opaque, LONG(offset), NULL, whence);
        return position == INVALID_SET_FILE_POINTER ? AVERROR(EIO) : int64_t(position);
    }

    using Checksum = disc360_accuraterip_crc;

    int EncodeFlac(AVCodecContext* codec, AVFormatContext* output, AVFrame* frame, AVPacket* packet)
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

    void WriteFlacTags(AVFormatContext* output, const CdMetadata& metadata, unsigned index,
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

    AVStream* ConfigureCover(AVFormatContext* output, const CdMetadata& metadata)
    {
        const BYTE* data = metadata.cover;
        const unsigned size = metadata.coverSize;
        if (!data || size < 24) return NULL;
        unsigned width = 0, height = 0;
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
        if (!width || !height || width > INT_MAX || height > INT_MAX) return NULL;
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

    bool AppendId3Tag(AVIOContext* io, const CdMetadata& metadata, unsigned track, unsigned total,
                      const char* isrc)
    {
        const CdTrackMetadata& entry = metadata.tracks[track];
        std::vector<BYTE> frames;
        AddId3Text(frames, "TIT2", entry.title);
        AddId3Text(frames, "TPE1", entry.artist);
        AddId3Text(frames, "TPE2", metadata.artist);
        AddId3Text(frames, "TALB", metadata.album);
        AddId3Text(frames, "TPUB", metadata.label);
        AddId3Text(frames, "TXXX", metadata.catalog, "CATALOGNUMBER");
        AddId3Text(frames, "TXXX", metadata.date, "RELEASEDATE");
        char number[20];
        if (metadata.album[0])
        {
            sprintf_s(number, sizeof(number), "%u/%u", track + 1, total);
            AddId3Text(frames, "TRCK", number);
            sprintf_s(number, sizeof(number), "%u", metadata.discNumber);
            AddId3Text(frames, "TPOS", number);
        }
        if (strlen(metadata.date) >= 4)
        {
            char year[5] = {};
            memcpy(year, metadata.date, 4);
            AddId3Text(frames, "TYER", year);
        }
        AddId3Text(frames, "TSRC", isrc);
        if (metadata.coverSize)
        {
            const char* mime = metadata.coverPng ? "image/png" : "image/jpeg";
            const unsigned mimeSize = unsigned(strlen(mime)) + 1;
            const unsigned length = 1 + mimeSize + 2 + metadata.coverSize;
            const size_t start = frames.size();
            frames.resize(start + 10 + length);
            BYTE* output = frames.data() + start;
            memcpy(output, "APIC", 4);
            AV_WB32(output + 4, length);
            memcpy(output + 11, mime, mimeSize);
            output[11 + mimeSize] = 3; // Front cover; empty description follows.
            memcpy(output + 13 + mimeSize, metadata.cover, metadata.coverSize);
        }
        if (frames.empty()) return true;
        const int64_t end = avio_size(io);
        const unsigned frameBytes = unsigned(frames.size());
        const unsigned tagSize = 10 + frameBytes;
        if (end < 8 || end > INT32_MAX - int64_t(tagSize) - 9 || avio_seek(io, end, SEEK_SET) != end)
            return false;
        const BYTE header[] = {'I', 'D', '3', 3, 0, 0, BYTE((frameBytes >> 21) & 127),
                               BYTE((frameBytes >> 14) & 127), BYTE((frameBytes >> 7) & 127),
                               BYTE(frameBytes & 127)};
        avio_write(io, reinterpret_cast<const unsigned char*>("ID3 "), 4);
        avio_wl32(io, tagSize);
        avio_write(io, header, sizeof(header));
        avio_write(io, frames.data(), frameBytes);
        if (tagSize & 1) avio_w8(io, 0);
        const int64_t taggedEnd = avio_tell(io);
        if (avio_seek(io, 4, SEEK_SET) != 4) return false;
        avio_wl32(io, uint32_t(taggedEnd - 8));
        avio_flush(io);
        return io->error >= 0;
    }

}
HRESULT RipCdTrack(XboxOpticalDrive& drive, const XboxOpticalDrive::CdAudioProbe& disc,
                     unsigned track, int offset, HANDLE stop, HANDLE cancel,
                     const char* path, Checksum& crc, unsigned framesCompleted,
                     unsigned discFrames, volatile LONG& progress, const CdMetadata& metadata,
                     bool flac, disc360_media_watch* watch, uint32_t generation)
    {
        char temporary[MAX_PATH];
        sprintf_s(temporary, sizeof(temporary), "%s.part", path);
        HANDLE file = CreateFile(temporary, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                                 FILE_ATTRIBUTE_NORMAL, NULL);
        if (file == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());

        AVFormatContext* wav = NULL;
        AVCodecContext* encoder = NULL;
        AVFrame* frame = NULL;
        AVStream* cover = NULL;
        const auto& range = disc.tracks[track];
        char isrc[13] = {};
        int result = avformat_alloc_output_context2(&wav, NULL, flac ? "flac" : "wav", NULL);
        if (result >= 0 && !Cancelled(stop, cancel))
            ReadTrackIsrc(drive, range.number, isrc);
        if (!isrc[0]) strcpy_s(isrc, sizeof(isrc), metadata.tracks[track].isrc);
        AVIOContext* io = NULL;
        if (result >= 0)
        {
            uint8_t* buffer = static_cast<uint8_t*>(av_malloc(32768));
            if (buffer) io = avio_alloc_context(buffer, 32768, 1, file, NULL, WriteWav, SeekWav);
            if (!io) av_free(buffer);
            wav->pb = io;
            wav->flags |= AVFMT_FLAG_CUSTOM_IO;
            AVStream* audio = io ? avformat_new_stream(wav, NULL) : NULL;
            if (!audio) result = AVERROR(ENOMEM);
            else
            {
                audio->time_base = AVRational{1, 44100};
                audio->codecpar->codec_type = AVMEDIA_TYPE_AUDIO;
                audio->codecpar->codec_id = AV_CODEC_ID_PCM_S16LE;
                audio->codecpar->sample_rate = 44100;
                audio->codecpar->bits_per_coded_sample = 16;
                audio->codecpar->block_align = 4;
                av_channel_layout_default(&audio->codecpar->ch_layout, 2);
                av_dict_set(&wav->metadata, "title", metadata.tracks[track].title, 0);
                av_dict_set(&wav->metadata, "artist", metadata.tracks[track].artist, 0);
                av_dict_set(&wav->metadata, "album", metadata.album, 0);
                av_dict_set(&wav->metadata, "date", metadata.date, 0);
                if (flac)
                {
                    av_dict_set_int(&wav->metadata, "TRACKNUMBER", range.number, 0);
                    WriteFlacTags(wav, metadata, track, disc.audioTracks, isrc);
                    const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_FLAC);
                    encoder = codec ? avcodec_alloc_context3(codec) : NULL;
                    result = encoder ? 0 : AVERROR(ENOMEM);
                    if (encoder)
                    {
                        encoder->sample_rate = 44100;
                        encoder->sample_fmt = AV_SAMPLE_FMT_S16;
                        encoder->time_base = audio->time_base;
                        encoder->compression_level = 3;
                        encoder->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
                        av_channel_layout_default(&encoder->ch_layout, 2);
                        result = avcodec_open2(encoder, codec, NULL);
                        if (result >= 0) result = avcodec_parameters_from_context(audio->codecpar, encoder);
                        if (result >= 0)
                        {
                            frame = av_frame_alloc();
                            if (!frame) result = AVERROR(ENOMEM);
                            else
                            {
                                frame->format = encoder->sample_fmt;
                                frame->sample_rate = encoder->sample_rate;
                                av_channel_layout_default(&frame->ch_layout, 2);
                                frame->nb_samples = encoder->frame_size;
                                result = frame->nb_samples > 0 ? av_frame_get_buffer(frame, 0) : AVERROR(EINVAL);
                            }
                        }
                    }
                }
                if (result >= 0 && flac) cover = ConfigureCover(wav, metadata);
                if (result >= 0) result = avformat_write_header(wav, NULL);
            }
        }

        const unsigned length = (range.end - range.start) * framesPerSector;
        const unsigned first = track == 0 ? edgeFrames - 1 : 0;
        const unsigned end = track + 1 == disc.audioTracks
            ? (length > edgeFrames ? length - edgeFrames : 0) : length;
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
        BYTE* raw = static_cast<BYTE*>(av_malloc((batch + 1) * 2352));
        BYTE* outputBuffer = static_cast<BYTE*>(av_malloc(batch * 2352 + AV_INPUT_BUFFER_PADDING_SIZE));
        AVPacket* packet = av_packet_alloc();
        HRESULT status = result < 0 ? E_FAIL : !raw || !outputBuffer || !packet ? E_OUTOFMEMORY : S_OK;
        if (status == S_OK && cover)
        {
            if (av_new_packet(packet, metadata.coverSize) < 0) status = E_OUTOFMEMORY;
            else
            {
                memcpy(packet->data, metadata.cover, metadata.coverSize);
                packet->stream_index = cover->index;
                packet->flags = AV_PKT_FLAG_KEY;
                packet->pts = packet->dts = 0;
                if (av_write_frame(wav, packet) < 0) status = E_FAIL;
                av_packet_unref(packet);
            }
        }
        unsigned buffered = 0;
        DWORD started = GetTickCount();
        unsigned batchFrames = batch * framesPerSector;
        for (unsigned pos = 0; pos < length && status == S_OK;)
        {
            if (Cancelled(stop, cancel)) { status = S_FALSE; break; }
            disc360_media_state media;
            if (watch && disc360_media_watch_poll(watch, &media) == S_OK && media.generation != generation)
            {
                status = HRESULT_FROM_WIN32(ERROR_MEDIA_CHANGED);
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
                for (unsigned retry = 0; retry < 3; ++retry)
                {
                    status = drive.ReadCdAudio(sector, sectors, raw, bytes);
                    if (status == S_OK || Cancelled(stop, cancel)) break;
                }
                if (status != S_OK)
                {
                    // Retain the known smaller request size on drives that reject larger reads.
                    if (batchFrames > 12 * framesPerSector && !Cancelled(stop, cancel))
                    {
                        batchFrames = 12 * framesPerSector;
                        status = S_OK;
                        continue;
                    }
                    break;
                }
            }
            packet->data = outputBuffer;
            packet->size = count * 4;
            memset(outputBuffer + packet->size, 0, AV_INPUT_BUFFER_PADDING_SIZE);
            for (unsigned i = 0; i < count; ++i)
            {
                const int frame = source + int(i);
                BYTE* output = packet->data + i * 4;
                uint32_t sample = 0;
                if (frame >= start && frame < finish)
                {
                    const BYTE* p = raw + (unsigned(frame) - sector * framesPerSector) * 4;
                    // Raw CDDA is already little-endian. Playback swaps it
                    // for XAudio2 on Xenon; PCM_S16LE WAV needs the raw order.
                    memcpy(output, p, 4);
                    sample = AV_RL32(p);
                }
                else
                    memset(output, 0, 4);
                if (pos + i >= first && pos + i < end)
                {
                    const uint64_t product = uint64_t(sample) * (pos + i + 1);
                    crc.v1 += uint32_t(product);
                    crc.v2 += uint32_t(product) + uint32_t(product >> 32);
                }
            }
            packet->pts = packet->dts = pos;
            packet->duration = count;
            if (!flac && av_write_frame(wav, packet) < 0) status = E_FAIL;
            av_packet_unref(packet);
            if (flac)
            {
                for (unsigned consumed = 0; consumed < count && status == S_OK;)
                {
                    const unsigned size = min(count - consumed, unsigned(encoder->frame_size) - buffered);
                    if (!buffered && av_frame_make_writable(frame) < 0)
                    {
                        status = E_OUTOFMEMORY;
                        break;
                    }
                    auto* samples = reinterpret_cast<int16_t*>(frame->data[0]) + buffered * 2;
                    for (unsigned i = 0; i < size * 2; ++i)
                        samples[i] = static_cast<int16_t>(AV_RL16(outputBuffer + consumed * 4 + i * 2));
                    buffered += size;
                    consumed += size;
                    if (buffered == unsigned(encoder->frame_size))
                    {
                        frame->pts = pos + consumed - buffered;
                        if (EncodeFlac(encoder, wav, frame, packet) < 0) status = E_FAIL;
                        buffered = 0;
                    }
                }
            }
            pos += count;
        }
        if (status == S_OK && flac)
        {
            if (buffered)
            {
                frame->pts = length - buffered;
                frame->nb_samples = buffered;
                if (EncodeFlac(encoder, wav, frame, packet) < 0) status = E_FAIL;
            }
            if (status == S_OK && EncodeFlac(encoder, wav, NULL, packet) < 0) status = E_FAIL;
        }
        if (status == S_OK && (av_write_trailer(wav) < 0 || io->error < 0 ||
                              (!flac && !AppendId3Tag(io, metadata, track, disc.audioTracks, isrc)) ||
                              !FlushFileBuffers(file)))
            status = E_FAIL;
        av_packet_free(&packet);
        av_frame_free(&frame);
        avcodec_free_context(&encoder);
        av_free(outputBuffer);
        av_free(raw);
        avformat_free_context(wav);
        if (io) av_freep(&io->buffer);
        avio_context_free(&io);
        CloseHandle(file);
        if (status == S_OK && Cancelled(stop, cancel)) status = S_FALSE;
        disc360_media_state media;
        if (status != S_FALSE && watch && disc360_media_watch_poll(watch, &media) == S_OK &&
            media.generation != generation)
            status = HRESULT_FROM_WIN32(ERROR_MEDIA_CHANGED);
        if (status == S_OK && !MoveFile(temporary, path))
            status = HRESULT_FROM_WIN32(GetLastError());
        if (status == S_OK)
        {
            char line[144];
            sprintf_s(line, sizeof(line), "CD rip track %02u: %u sectors in %u ms, batch=%u sectors, ISRC=%s",
                      range.number, length / framesPerSector, unsigned(GetTickCount() - started),
                      batchFrames / framesPerSector, isrc[0] ? isrc : "unavailable");
            LogCdDiagnostic(line);
        }
        if (status != S_OK) DeleteFile(temporary);
        return status;
    }

HRESULT RipFlacTrack(XboxOpticalDrive& drive, const XboxOpticalDrive::CdAudioProbe& disc,
                     unsigned track, int offset, HANDLE cancel, const char* path,
                     disc360_accuraterip_crc& crc, unsigned framesCompleted,
                     unsigned discFrames, volatile LONG& progress, const CdMetadata& metadata,
                     bool flac, disc360_media_watch* watch, uint32_t generation)
{
    return RipCdTrack(drive, disc, track, offset, cancel, cancel, path, crc,
                      framesCompleted, discFrames, progress, metadata, flac, watch, generation);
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
