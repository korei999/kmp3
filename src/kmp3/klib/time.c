#include "time.h"

#if defined K_WINDOWS_BUILD

    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN 1
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
    #undef near
    #undef far
    #undef NEAR
    #undef FAR
    #undef min
    #undef max
    #undef MIN
    #undef MAX
    #include <sysinfoapi.h>

#elif defined K_UNIX_BUILD

    #include <unistd.h>
    #include <time.h>

#endif

k_time_Type
k_time_now(void)
{
#if defined _WIN32

    LARGE_INTEGER ret;
    QueryPerformanceCounter(&ret);
    return ret.QuadPart;

#elif defined K_UNIX_BUILD

    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ((k_time_Type)ts.tv_sec * 1000000000ll) + (k_time_Type)ts.tv_nsec;

#endif
}

k_time_Type
k_time_frequency(void)
{
#if defined _WIN32

    static k_time_Type s_freq;
    if (s_freq == 0)
    {
        LARGE_INTEGER t;
        QueryPerformanceFrequency(&t);
        s_freq = t.QuadPart;
    }
    return s_freq;

#elif defined K_UNIX_BUILD

    return 1000000000ll;

#endif
}
