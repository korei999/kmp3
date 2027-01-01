#include "Mixer.h"

#include "app.h"

#include "klib/Ctx.h"

static bool platform_coreaudio_MixerInit(platform_coreaudio_Mixer* s);
static void platform_coreaudio_MixerDeinit(platform_coreaudio_Mixer* s);
static bool platform_coreaudio_MixerPlay(platform_coreaudio_Mixer* s, k_StringView svPath);
static void platform_coreaudio_MixerPause(platform_coreaudio_Mixer* s, bool bPause);
static void platform_coreaudio_MixerChangeSampleRate(platform_coreaudio_Mixer* s, uint64_t sampleRate, bool bSave);

static void platform_coreaudio_MixerSetConfig(platform_coreaudio_Mixer* s, double sampleRate, int nChannels, bool bSaveNewConfig);

static void
platform_coreaudio_MixerSetConfig(platform_coreaudio_Mixer* s, double sampleRate, int nChannels, bool bSaveNewConfig)
{
    sampleRate = K_CLAMP(sampleRate, (double)app_g_config.minSampleRate, (double)(app_g_config.maxSampleRate));

    if (bSaveNewConfig)
    {
        s->base.changedSampleRate = s->base.sampleRate = sampleRate;
        s->base.nChannels = nChannels;
    }

    AudioStreamBasicDescription desk = {0};
    desk.mSampleRate = sampleRate;
    desk.mFormatID = kAudioFormatLinearPCM;
    desk.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    desk.mFramesPerPacket = 1;
    desk.mChannelsPerFrame = nChannels;
    desk.mBitsPerChannel = 32;
    desk.mBytesPerFrame = (desk.mBitsPerChannel / 8) * desk.mChannelsPerFrame;
    desk.mBytesPerPacket = desk.mBytesPerFrame * desk.mFramesPerPacket;

    AudioUnitSetProperty(
        s->unit,
        kAudioUnitProperty_StreamFormat,
        kAudioUnitScope_Input,
        0,
        &desk,
        sizeof(desk)
    );
}

static OSStatus
platform_coreaudio_MixerWriteCallBack(
    platform_coreaudio_Mixer* s,
    AudioUnitRenderActionFlags* pIOActionFlags,
    const AudioTimeStamp* pInTimeStamp,
    uint32_t inBusNumber,
    uint32_t inNumberFrames,
    AudioBufferList* pIOData
)
{
    float *pDest = (float*)pIOData->mBuffers[0].mData;
    const float vol = s->base.bMuted ? 0.0f : powf(s->base.volume * (1.f/100.f), 3.0f);
    const ssize_t nSamplesRequested = inNumberFrames * s->base.nChannels;
    audio_RingBufferPop(&s->base.ring, pDest, nSamplesRequested);

    for (ssize_t sampleI = 0; sampleI < nSamplesRequested; ++sampleI)
        pDest[sampleI] *= vol;

    return noErr;
}

static bool
platform_coreaudio_MixerInit(platform_coreaudio_Mixer* s)
{
    K_CTX_LOG_DEBUG("initializing coreaudio...");

    AudioComponentDescription desc = {0};
    desc.componentType = kAudioUnitType_Output;
    desc.componentSubType = kAudioUnitSubType_DefaultOutput;
    desc.componentManufacturer = kAudioUnitManufacturer_Apple;

    AudioComponent comp = AudioComponentFindNext(NULL, &desc);
    AudioComponentInstanceNew(comp, &s->unit);

    AudioStreamBasicDescription streamFormat = {0};
    streamFormat.mSampleRate = s->base.sampleRate;
    streamFormat.mFormatID = kAudioFormatLinearPCM;
    streamFormat.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    streamFormat.mFramesPerPacket = 1;
    streamFormat.mChannelsPerFrame = s->base.nChannels;
    streamFormat.mBitsPerChannel = 32;
    streamFormat.mBytesPerFrame = (streamFormat.mBitsPerChannel / 8) * streamFormat.mChannelsPerFrame;
    streamFormat.mBytesPerPacket = streamFormat.mBytesPerFrame * streamFormat.mFramesPerPacket;

    AudioUnitSetProperty(
        s->unit,
        kAudioUnitProperty_StreamFormat,
        kAudioUnitScope_Input,
        0,
        &streamFormat,
        sizeof(streamFormat)
    );

    AURenderCallbackStruct callbackStruct = {0};
    callbackStruct.inputProc = (K_TYPEOF(callbackStruct.inputProc))platform_coreaudio_MixerWriteCallBack;
    callbackStruct.inputProcRefCon = s;

    AudioUnitSetProperty(
        s->unit,
        kAudioUnitProperty_SetRenderCallback,
        kAudioUnitScope_Input,
        0,
        &callbackStruct,
        sizeof(callbackStruct)
    );

    AudioUnitInitialize(s->unit);
    k_atomic_U8Store(&s->base.atom_bPaused, true);

    return true;
}

static void
platform_coreaudio_MixerDeinit(platform_coreaudio_Mixer* s)
{
    AudioOutputUnitStop(s->unit);
    AudioUnitUninitialize(s->unit);
    AudioComponentInstanceDispose(s->unit);
}

static bool
platform_coreaudio_MixerPlay(platform_coreaudio_Mixer* s, k_StringView svPath)
{
    const double prevSpeed = (double)s->base.changedSampleRate / (double)s->base.sampleRate;

    platform_coreaudio_MixerPause(s, true);

    if (!audio_IMixerPlayFinal(&s->base, svPath)) return false;

    platform_coreaudio_MixerSetConfig(s, ffmpeg_DecoderGetSampleRate(&app_g_decoder), ffmpeg_DecoderGetChannelsCount(&app_g_decoder), true);

    if (!k_doubleEq(prevSpeed, 1.0))
        platform_coreaudio_MixerChangeSampleRate(s, (double)s->base.sampleRate * prevSpeed, false);

    platform_coreaudio_MixerPause(s, false);

    return true;
}

static void
platform_coreaudio_MixerPause(platform_coreaudio_Mixer* s, bool bPause)
{
    bool bCurr = k_atomic_U8Load(&s->base.atom_bPaused);;
    if (bCurr == bPause) return;

    k_atomic_U8Store(&s->base.atom_bPaused, bPause);

    if (bPause) AudioOutputUnitStop(s->unit);
    else AudioOutputUnitStart(s->unit);
}

static void
platform_coreaudio_MixerChangeSampleRate(platform_coreaudio_Mixer* s, uint64_t sampleRate, bool bSave)
{
    platform_coreaudio_MixerPause(s, true);
    platform_coreaudio_MixerSetConfig(s, sampleRate, s->base.nChannels, false);
    platform_coreaudio_MixerPause(s, false);

    if (bSave) s->base.sampleRate = sampleRate;
    s->base.changedSampleRate = sampleRate;
}

platform_coreaudio_Mixer
platform_coreaudio_MixerCreate(void)
{
#define CAST_FUNC(func, name) (K_TYPEOF(((audio_IMixer*)(NULL))->vtable.func))platform_coreaudio_Mixer##name

    return (platform_coreaudio_Mixer){.base.vtable = {
        .init = CAST_FUNC(init, Init),
        .deinit = CAST_FUNC(deinit, Deinit),
        .play = CAST_FUNC(play, Play),
        .pause = CAST_FUNC(pause, Pause),
        .changeSampleRate = CAST_FUNC(changeSampleRate, ChangeSampleRate),
    }};

#undef CAST_FUNC
}
