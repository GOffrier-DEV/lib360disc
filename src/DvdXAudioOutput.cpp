#include <xtl.h>
#include <lib360disc/pcm_output.h>
#include <xaudio2.h>
#include <stdlib.h>

namespace
{
    struct AudioStream
    {
        IXAudio2* engine;
        IXAudio2MasteringVoice* master;
        IXAudio2SourceVoice* voice;
    };

    void Close(void* stream)
    {
        auto* audio = static_cast<AudioStream*>(stream);
        if (audio->voice) audio->voice->DestroyVoice();
        if (audio->master) audio->master->DestroyVoice();
        if (audio->engine) audio->engine->Release();
        free(audio);
    }

    disc360_result Open(void*, uint32_t rate, void** stream)
    {
        auto* audio = static_cast<AudioStream*>(calloc(1, sizeof(AudioStream)));
        if (!audio) return E_OUTOFMEMORY;
        HRESULT result = XAudio2Create(&audio->engine, 0, XboxThread5);
        if (SUCCEEDED(result)) result = audio->engine->CreateMasteringVoice(&audio->master);
        WAVEFORMATEX format = {WAVE_FORMAT_PCM, 2, rate, rate * 4, 4, 16, 0};
        if (SUCCEEDED(result)) result = audio->engine->CreateSourceVoice(&audio->voice, &format);
        if (FAILED(result)) Close(audio);
        else *stream = audio;
        return result;
    }

    disc360_result Submit(void* stream, const int16_t* stereo, uint32_t frames)
    {
        XAUDIO2_BUFFER buffer = {};
        buffer.AudioBytes = frames * 4;
        buffer.pAudioData = reinterpret_cast<const BYTE*>(stereo);
        return static_cast<AudioStream*>(stream)->voice->SubmitSourceBuffer(&buffer);
    }

    void State(void* stream, uint64_t* frames, uint32_t* queued)
    {
        XAUDIO2_VOICE_STATE state;
        static_cast<AudioStream*>(stream)->voice->GetState(&state);
        *frames = state.SamplesPlayed;
        *queued = state.BuffersQueued;
    }

    disc360_result Pause(void* stream, int paused)
    {
        auto* voice = static_cast<AudioStream*>(stream)->voice;
        return paused ? voice->Stop(0) : voice->Start(0);
    }
}

const disc360_pcm_output* disc360_xaudio2_output()
{
    static const disc360_pcm_output output = {NULL, Open, Submit, State, Pause, Close};
    return &output;
}
