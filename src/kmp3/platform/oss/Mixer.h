#pragma once

#include "audio.h"

typedef struct
{
    audio_IMixer base;

    k_Thread thrdLoop;
    k_Mutex mtxLoop;
    k_CndVar cndLoop;

    int fdDsp;

    k_atomic_U8 atom_bRunning;
    k_atomic_U8 atom_bLoopDone;
} platform_oss_Mixer;

platform_oss_Mixer platform_oss_MixerCreate(void);
