#include "Mixer.h"

#include "app.h"

#include "klib/Ctx.h"
#include "klib/assert.h"

#include <fcntl.h>
#include <sys/soundcard.h>
#include <unistd.h>

#define PLATFORM_OSS_MIXER_N_BUF_FRAMES 4096

/* Virtual. */
static bool platform_oss_MixerInit(platform_oss_Mixer* s);
static void platform_oss_MixerDeinit(platform_oss_Mixer* s);
static bool platform_oss_MixerPlay(platform_oss_Mixer* s, k_StringView svPath);
static void platform_oss_MixerPause(platform_oss_Mixer* s, bool bPause);
static void platform_oss_MixerChangeSampleRate(platform_oss_Mixer* s, uint64_t sampleRate, bool bSave);
/* Virtual end. */

static void platform_oss_MixerSetConfig(platform_oss_Mixer* s, uint64_t sampleRate, int nChannels, bool bSaveNewConfig);
static K_THREAD_RESULT platform_oss_MixerLoop(void* pArg);

platform_oss_Mixer
platform_oss_MixerCreate(void)
{
#define CAST_FUNC(func, name) (K_TYPEOF(((audio_IMixer*)(NULL))->vtable.func))platform_oss_Mixer##name

    return (platform_oss_Mixer){.base.vtable = {
        .init = CAST_FUNC(init, Init),
        .deinit = CAST_FUNC(deinit, Deinit),
        .play = CAST_FUNC(play, Play),
        .pause = CAST_FUNC(pause, Pause),
        .changeSampleRate = CAST_FUNC(changeSampleRate, ChangeSampleRate),
    }};

#undef CAST_FUNC
}

static bool
platform_oss_MixerInit(platform_oss_Mixer* s)
{
    K_CTX_LOG_DEBUG("initializing oss");

    k_MutexInit(&s->mtxLoop, K_MUTEX_TYPE_PLAIN);
    k_CndVarInit(&s->cndLoop);

    s->base.bRunning = true;
    s->base.bMuted = false;

    int fdDsp = open("/dev/dsp", O_WRONLY);
    K_ASSERT(fdDsp != -1, "fdDsp: {i}", fdDsp);
    if (fdDsp == -1)
    {
        fprintf(stderr, "failed to open /dev/dsp: %s\n", strerror(errno));
        return false;
    }

    s->fdDsp = fdDsp;

    s->base.nChannels = 2;
    s->base.sampleRate = 48000;

    int format = AFMT_F32_NE;
    ioctl(fdDsp, SNDCTL_DSP_SETFMT, &format);
    ioctl(fdDsp, SNDCTL_DSP_CHANNELS, &s->base.nChannels);
    ioctl(fdDsp, SNDCTL_DSP_SPEED, &s->base.sampleRate);

    k_atomic_U8Store(&s->atom_bRunning, true);
    k_ThreadInit(&s->thrdLoop, platform_oss_MixerLoop, s);

    return true;
}

static void
platform_oss_MixerDeinit(platform_oss_Mixer* s)
{
    k_atomic_U8Store(&s->atom_bRunning, false);

    while (!k_atomic_U8Load(&s->atom_bLoopDone))
        k_CndVarSignal(&s->cndLoop);

    k_ThreadJoin(&s->thrdLoop);
    k_MutexDestroy(&s->mtxLoop);
    k_CndVarDestroy(&s->cndLoop);

    close(s->fdDsp);

    K_CTX_LOG_DEBUG("oss MixerDestroy()");
}

static bool
platform_oss_MixerPlay(platform_oss_Mixer* s, k_StringView svPath)
{
    const double prevSpeed = (double)s->base.changedSampleRate / (double)s->base.sampleRate;

    platform_oss_MixerPause(s, true);

    if (!audio_IMixerPlayFinal(&s->base, svPath)) return false;

    platform_oss_MixerSetConfig(s, ffmpeg_DecoderGetSampleRate(&app_g_decoder), ffmpeg_DecoderGetChannelsCount(&app_g_decoder), true);

    if (!k_doubleEq(prevSpeed, 1.0))
        platform_oss_MixerChangeSampleRate(s, (double)s->base.sampleRate * prevSpeed, false);

    platform_oss_MixerPause(s, false);

    return true;
}

static void
platform_oss_MixerPause(platform_oss_Mixer* s, bool bPause)
{
    uint8_t bCurr = k_atomic_U8Load(&s->base.atom_bPaused);
    if (bCurr == bPause) return;

    k_atomic_U8Store(&s->base.atom_bPaused, bPause);

    k_MutexLock(&s->mtxLoop);
    if (bCurr) k_CndVarSignal(&s->cndLoop);
    k_MutexUnlock(&s->mtxLoop);

    K_CTX_LOG_INFO("bPaused: {b}", !bCurr);
}

static void
platform_oss_MixerChangeSampleRate(platform_oss_Mixer* s, uint64_t sampleRate, bool bSave)
{
    k_MutexLock(&s->mtxLoop);
    if (ioctl(s->fdDsp, SNDCTL_DSP_SPEED, &sampleRate) == -1)
    {
        K_CTX_LOG_ERROR("ioctl failed: '{s}'", strerror(errno));
    }
    k_MutexUnlock(&s->mtxLoop);

    if (bSave) s->base.sampleRate = sampleRate;
    s->base.changedSampleRate = sampleRate;
}

static void
platform_oss_MixerSetConfig(platform_oss_Mixer* s, uint64_t sampleRate, int nChannels, bool bSaveNewConfig)
{
    k_MutexLock(&s->mtxLoop);

    int err = 0;

    if (bSaveNewConfig)
    {
        s->base.changedSampleRate = s->base.sampleRate = sampleRate;
        s->base.nChannels = nChannels;
    }

    sampleRate = K_CLAMP(sampleRate, app_g_config.minSampleRate, app_g_config.maxSampleRate);
    nChannels = K_CLAMP(nChannels, 1, 20);

    ioctl(s->fdDsp, SNDCTL_DSP_CHANNELS, &nChannels);
    ioctl(s->fdDsp, SNDCTL_DSP_SPEED, &sampleRate);

    if (err < 0)
    {
        K_CTX_LOG_ERROR("({i}): {nts}", err, strerror(err));
        /* FIXME: Recoverable? */
    }

    k_MutexUnlock(&s->mtxLoop);
}

static K_THREAD_RESULT
platform_oss_MixerLoop(void* pArg)
{
    platform_oss_Mixer* s = pArg;

    k_CtxInitArenaForThisThread(app_g_config.arenaReserveVirtualSpace);

    while (k_atomic_U8Load(&s->atom_bRunning))
    {
        const ssize_t nSamplesRequested = PLATFORM_OSS_MIXER_N_BUF_FRAMES * s->base.nChannels;
        audio_RingBufferPop(&s->base.ring, audio_g_aDrainBuffer, nSamplesRequested);

        const float vol = s->base.bMuted ? 0.0f : s->base.volume / 100.0f;
        for (ssize_t i = 0; i < nSamplesRequested; ++i)
            audio_g_aDrainBuffer[i] *= vol;

        {
            k_MutexLock(&s->mtxLoop);

            while (k_atomic_U8Load(&s->base.atom_bPaused))
            {
                k_CndVarWait(&s->cndLoop, &s->mtxLoop);

                if (!k_atomic_U8Load(&s->atom_bRunning))
                {
                    k_MutexUnlock(&s->mtxLoop);
                    goto done;
                }
            }

            write(s->fdDsp, audio_g_aDrainBuffer, nSamplesRequested * sizeof(audio_g_aDrainBuffer[0]));

            k_MutexUnlock(&s->mtxLoop);
        }
    }

done:
    k_atomic_U8Store(&s->atom_bLoopDone, true);
    K_CTX_LOG_DEBUG("oss loop done");
    k_CtxDestroyArenaForThisThread();
    return (K_THREAD_RESULT){0};
}
