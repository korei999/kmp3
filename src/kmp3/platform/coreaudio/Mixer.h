#pragma once

#include "audio.h"

#include <AudioToolbox/AudioToolbox.h>

typedef struct platform_coreaudio_Mixer platform_coreaudio_Mixer;
struct platform_coreaudio_Mixer
{
    audio_IMixer base;

    AudioUnit unit;
};

platform_coreaudio_Mixer platform_coreaudio_MixerCreate(void);
