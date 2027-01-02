#include "app.h"

#ifdef OPT_PIPEWIRE
    #include "platform/pipewire/Mixer.h"
#endif

#ifdef OPT_ALSA
    #include "platform/alsa/Mixer.h"
#endif

#ifdef OPT_SNDIO
    #include "platform/sndio/Mixer.h"
#endif

#ifdef OPT_COREAUDIO
    #include "platform/coreaudio/Mixer.h"
#endif

#ifdef OPT_OSS
    #include "platform/oss/Mixer.h"
#endif

bool app_g_bForceLoggerColors;

app_MIXER app_g_eMixer;
k_StringView app_g_svTerm;
app_TERM app_g_eTerm;
volatile bool app_g_vol_bRunning;
bool app_g_bNoImage;
bool app_g_bSixelOrKitty;
bool app_g_bChafaSymbols;

Window* app_g_pWin;
Config app_g_config;
Player* app_g_pPlayer;
audio_IMixer* app_g_pMixer;
ffmpeg_Decoder app_g_decoder;

audio_IMixer*
app_allocMixer(k_IAllocator* pAlloc)
{
    audio_IMixer* pMixer = NULL;

    switch (app_g_eMixer)
    {
        default:
        case app_MIXER_DUMMY:
        {
            audio_DummyMixer* pDummy = k_IAllocatorZalloc(pAlloc, sizeof(audio_DummyMixer));
            *pDummy = audio_DummyMixerCreate();
            pMixer = &pDummy->base;
        }
        break;

        case app_MIXER_ALSA:
        {
#ifdef OPT_ALSA
            platform_alsa_Mixer* pAlsa = k_IAllocatorZalloc(pAlloc, sizeof(*pAlsa));
            *pAlsa = platform_alsa_MixerCreate();
            pMixer = &pAlsa->base;
#endif
        }
        break;

        case app_MIXER_PIPEWIRE:
        {
#ifdef OPT_PIPEWIRE
            platform_pipewire_Mixer* pPw = k_IAllocatorZalloc(pAlloc, sizeof(*pPw));
            *pPw = platform_pipewire_MixerCreate();
            pMixer = &pPw->base;
#endif
        }
        break;

        case app_MIXER_COREAUDIO:
        {
#ifdef OPT_COREAUDIO
            platform_coreaudio_Mixer* pCA = k_IAllocatorZalloc(pAlloc, sizeof(*pCA));
            *pCA = platform_coreaudio_MixerCreate();
            pMixer = &pCA->base;
#endif
        }
        break;

        case app_MIXER_SNDIO:
        {
#ifdef OPT_SNDIO
            platform_sndio_Mixer* pSnd = k_IAllocatorZalloc(pAlloc, sizeof(*pSnd));
            *pSnd = platform_sndio_MixerCreate();
            pMixer = &pSnd->base;
#endif
        }
        break;

        case app_MIXER_OSS:
        {
#ifdef OPT_OSS
            platform_oss_Mixer* pOSS = k_IAllocatorZalloc(pAlloc, sizeof(*pOSS));
            *pOSS = platform_oss_MixerCreate();
            pMixer = &pOSS->base;
#endif
        }
        break;
    }

    return pMixer;
}
