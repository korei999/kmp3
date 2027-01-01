#include "ThreadPool.h"

#if defined K_WINDOWS_BUILD
    #include <sysinfoapi.h>
#elif defined K_UNIX_BUILD
    #include <unistd.h>
#endif

#include "Gpa.h"

#ifdef __GNUC__
#pragma GCC diagnostic push
    #pragma GCC diagnostic ignored "-Wpedantic"
#endif

static K_THREAD_LOCAL k_Arena stl_arena;
static K_THREAD_LOCAL int stl_threadI;
static K_THREAD_LOCAL uint8_t* stl_pBuffer;

#define K_THREAD_POOL_PFN_SHIFT 2
#define K_THREAD_POOL_PTR_BIT 1
#define K_THREAD_POOL_FUTURE_BIT (1 << 1)

typedef uint64_t k_ThreadPoolHeader;

struct k_ThreadPoolThreadCtx
{
    k_QueueMPMC q;
    k_Semaphore sem;
};

ssize_t
k_logicalCoreCount(void)
{
    static ssize_t s_count;
    static bool s_bInit = false;

#if defined K_THREAD_WIN32

    if (!s_bInit)
    {
        SYSTEM_INFO info;
        GetSystemInfo(&info);
        s_count = info.dwNumberOfProcessors;
        s_bInit = true;
    }

#elif defined K_THREAD_UNIX

    if (!s_bInit)
    {
        s_count = sysconf(_SC_NPROCESSORS_ONLN);
        s_bInit = true;
    }

#endif

    return s_count;
}

ssize_t
k_optimalThreadCount(void)
{
    ssize_t n = k_logicalCoreCount() - 1;
    n = K_MAX(2, n);
    return  n;
}

static void
k_ThreadPoolExecLocalTask(k_ThreadPool* s, void* p)
{
    const uint64_t payload = *(uint64_t*)p;
    k_ThreadPoolTaskPfn pfn = (k_ThreadPoolTaskPfn)(payload >> K_THREAD_POOL_PFN_SHIFT);

    void** pArg = payload & K_THREAD_POOL_FUTURE_BIT ?
        (void**)((uint8_t*)p + sizeof(pfn)*2) :
        (void**)((uint8_t*)p + sizeof(pfn));
    k_Future* pFut = payload & K_THREAD_POOL_FUTURE_BIT ?
        *(k_Future**)((uint8_t*)p + sizeof(pfn)) :
        NULL;

    if (payload & K_THREAD_POOL_PTR_BIT) pfn(*pArg);
    else pfn(pArg);

    if (pFut) k_FutureSignal(pFut);

    k_atomic_IntSub(&s->nTasksActive, 1);
}

static void
k_ThreadPoolExecTask(k_ThreadPool* s, void* p)
{
    k_atomic_IntSub(&s->nSharedTasks, 1);
    k_ThreadPoolExecLocalTask(s, p);
}

static void
k_ThreadPoolStealTasks(k_ThreadPool* s)
{
    k_Arena* pArena = &stl_arena;
    k_ArenaState arenaState = k_ArenaStatePush(pArena);
    uint8_t* pBuffer = k_ArenaMalloc(pArena, s->memberSize);

    while (k_atomic_IntLoadAcquire(&s->nSharedTasks) > 0)
    {
        if (!k_QueueMPMCPop(&s->qSharedTasks, pBuffer, s->memberSize))
            continue;

        k_ThreadPoolExecTask(s, pBuffer);
    }

    k_ThreadPoolThreadCtx* pTCtx = s->pLocalCtxs + stl_threadI;
    while (k_QueueMPMCPop(&pTCtx->q, pBuffer, s->memberSize))
        k_ThreadPoolExecLocalTask(s, pBuffer);

    k_ArenaStateRestore(&arenaState);
}

void
k_FutureWait(k_Future* s)
{
    if (k_atomic_U8Load(&s->bDone))
        return;

    k_Arena* pArena = &stl_arena;
    k_ArenaState arenaState = k_ArenaStatePush(pArena);
    uint8_t* pBuffer = k_ArenaMalloc(pArena, s->pThreadPool->memberSize);

    while (k_atomic_IntLoadAcquire(&s->pThreadPool->nSharedTasks) > 0)
    {
        if (!k_QueueMPMCPop(&s->pThreadPool->qSharedTasks, pBuffer, s->pThreadPool->memberSize))
            continue;

        k_ThreadPoolExecTask(s->pThreadPool, pBuffer);

        if (k_atomic_U8Load(&s->bDone))
            goto done;
    }

    k_ThreadPoolThreadCtx* pTCtx = s->pThreadPool->pLocalCtxs + stl_threadI;
    while (k_QueueMPMCPop(&pTCtx->q, pBuffer, s->pThreadPool->memberSize))
        k_ThreadPoolExecLocalTask(s->pThreadPool, pBuffer);

    while (!k_atomic_U8Load(&s->bDone))
        k_ThreadYield();

done:
    k_ArenaStateRestore(&arenaState);
}

static K_THREAD_RESULT
k_TheadPoolLoop(void* pUser)
{
    k_ThreadPool* s = pUser;

    assert(s->arenaReserve > 0);
    if (!k_ArenaInit(&stl_arena, s->arenaReserve, K_SIZE_1K*4))
        goto fail;

    if (s->pfnLoopStart) s->pfnLoopStart(s->pLoopStartArg);

    stl_threadI = k_atomic_IntAdd(&s->idCounter, 1);
    stl_pBuffer = calloc(1, s->memberSize);

    uint8_t* pBuffer = stl_pBuffer;
    k_ThreadPoolThreadCtx* pTCtx = s->pLocalCtxs + stl_threadI;

    while (true)
    {
        const int nTasks = k_atomic_IntLoadAcquire(&s->nSharedTasks);
        if (nTasks > 0)
        {
            if (!k_QueueMPMCPop(&s->qSharedTasks, pBuffer, s->memberSize))
                continue;

            k_ThreadPoolExecTask(s, pBuffer);
        }
        else
        {
            while (k_QueueMPMCPop(&pTCtx->q, pBuffer, s->memberSize))
                k_ThreadPoolExecLocalTask(s, pBuffer);

            if (nTasks <= 0 && k_atomic_IntLoad(&s->bDone)) break;
            k_SemaphoreDec(&pTCtx->sem);
        }
    }

    if (s->pfnLoopEnd) s->pfnLoopEnd(s->pLoopEndArg);
    k_ArenaDestroy(&stl_arena);
    free(stl_pBuffer);
    stl_pBuffer = NULL;
    return 0;

fail:
    assert(false);
    return K_THREAD_FAIL;
}

static bool
k_ThreadPoolStart(k_ThreadPool* s)
{
    /* Main thread gets threadI 0. */
    k_atomic_IntAdd(&s->idCounter, 1);
    for (ssize_t i = 0; i < s->nThreads; ++i)
        if (!k_ThreadInit(&s->pThreads[i], k_TheadPoolLoop, s))
            goto fail;

    if (!k_ArenaInit(&stl_arena, s->arenaReserve, K_SIZE_1K*4))
        goto fail;

    stl_pBuffer = calloc(1, s->memberSize + sizeof(k_ThreadPoolHeader));

    s->bStarted = true;

    while (k_atomic_IntLoad(&s->idCounter) <= s->nThreads)
        k_ThreadYield();

    return true;

fail:
    return false;
}

bool
k_ThreadPoolInit(k_ThreadPool* s, k_ThreadPoolInitOpts opts)
{
    *s = (k_ThreadPool){0};

    k_Gpa* pGpa = k_GpaInst();
    k_Thread* pNewThreads = NULL;
    const int memberSize = opts.queueSlotSize <= 0 ? K_THREAD_POOL_DEFAULT_PAYLOAD_SIZE + (int)sizeof(k_ThreadPoolHeader) : opts.queueSlotSize + (int)sizeof(k_ThreadPoolHeader);
    if (opts.nThreads > 0)
    {
        pNewThreads = K_IZALLOC_T(&pGpa->base, k_Thread, opts.nThreads);
        if (!pNewThreads) return false;

        if (!k_QueueMPMCInit(&s->qSharedTasks, &pGpa->base, (k_QueueMPMCInitOpts){
            .slotSize = memberSize,
            .cap = opts.queueCap <= 0 ? K_THREAD_POOL_DEFAULT_QUEUE_CAP : opts.queueCap,
        })) goto fail2;

        /* +1 for main thread. */
        const ssize_t nCtxs = opts.nThreads + 1;
        k_ThreadPoolThreadCtx* pCtxs = K_IZALLOC_T(&pGpa->base, k_ThreadPoolThreadCtx, nCtxs);
        if (!pCtxs) goto fail1;
        s->pLocalCtxs = pCtxs;
        s->nCtxs = nCtxs;
        for (ssize_t i = 0; i < s->nCtxs; ++i)
        {
            k_ThreadPoolThreadCtx* pCtx = s->pLocalCtxs + i;
            bool bSuccess = false;
            bSuccess = k_QueueMPMCInit(&pCtx->q, &pGpa->base,
                (k_QueueMPMCInitOpts){
                    .cap = opts.queueCap <= 0 ? K_THREAD_POOL_DEFAULT_QUEUE_CAP : opts.queueCap,
                    .slotSize = memberSize,
                }
            );
            bSuccess = k_SemaphoreInit(&pCtx->sem, 0);
            if (!bSuccess) goto fail0;
        }
    }

    s->pThreads = pNewThreads;
    s->nThreads = opts.nThreads;
    s->pfnLoopStart = opts.pfnLoopStart;
    s->pLoopStartArg = opts.pLoopStartArg;
    s->pfnLoopEnd = opts.pfnLoopEnd;
    s->pLoopEndArg = opts.pLoopEndArg;
    s->arenaReserve = opts.arenaReserve;
    s->memberSize = memberSize - sizeof(k_ThreadPoolHeader);

    if (!k_ThreadPoolStart(s)) goto fail0;
    return true;

fail0:
    for (ssize_t i = 0; i < s->nCtxs; ++i)
    {
        k_ThreadPoolThreadCtx* pCtx = s->pLocalCtxs + i;
        k_QueueMPMCDestroy(&pCtx->q, &pGpa->base);
        k_SemaphoreDestroy(&pCtx->sem);
    }
    k_IAllocatorFree(&pGpa->base, s->pLocalCtxs);
fail1:
    k_QueueMPMCDestroy(&s->qSharedTasks, &pGpa->base);
fail2:
    k_GpaFree(pGpa, pNewThreads);
    return false;
}

void
k_ThreadPoolDestroy(k_ThreadPool* s)
{
    k_Gpa* pGpa = k_GpaInst();

    if (s->nThreads > 0)
    {
        k_ThreadPoolWait(s);

        k_atomic_IntStoreRelease(&s->bDone, true);
        for (ssize_t i = 1; i < s->nCtxs; ++i)
            k_SemaphoreIncN(&s->pLocalCtxs[i].sem, 1);

        for (ssize_t i = 0; i < s->nThreads; ++i)
            k_ThreadJoin(&s->pThreads[i]);

        assert(k_atomic_IntLoadAcquire(&s->nSharedTasks) == 0);

        k_IAllocatorFree(&pGpa->base, s->pThreads);
        k_QueueMPMCDestroy(&s->qSharedTasks, &pGpa->base);

        for (ssize_t i = 0; i < s->nCtxs; ++i)
        {
            k_QueueMPMCDestroy(&s->pLocalCtxs[i].q, &pGpa->base);
            k_SemaphoreDestroy(&s->pLocalCtxs[i].sem);
        }
        k_IAllocatorFree(&pGpa->base, s->pLocalCtxs);
    }

    k_ArenaDestroy(&stl_arena);
    free(stl_pBuffer);
    stl_pBuffer = NULL;
}

int
k_ThreadPoolThreadI(void)
{
    return stl_threadI;
}

void
k_ThreadPoolWait(k_ThreadPool* s)
{
    if (s->nThreads <= 0) return;
    k_ThreadPoolStealTasks(s);

    while (k_atomic_IntLoad(&s->nTasksActive) > 0)
        k_ThreadYield();
}

k_Arena*
k_ThreadPoolArena(k_ThreadPool* s)
{
    (void)s;
    return &stl_arena;
}

k_Arena*
k_ThreadPoolArenaUnsafe(k_ThreadPool* s)
{
    (void)s;
    return &stl_arena;
}

uint8_t**
k_ThreadPoolBuffer(void)
{
    return &stl_pBuffer;
}

static void
k_ThreadPoolAddEpilogue(k_ThreadPool* s)
{
    k_atomic_IntAdd(&s->nTasksActive, 1);
    k_atomic_IntAdd(&s->nSharedTasks, 1);
    const uint64_t i = k_atomic_U64AddRelease(&s->roundRobin, 1) % s->nCtxs;
    /* Main never decrement its semaphore. */
    if (i > 0) k_SemaphoreInc(&s->pLocalCtxs[i].sem);
}

static void
k_ThreadPoolAddLocalEpilogue(k_ThreadPool* s, k_ThreadPoolThreadCtx* pTCtx)
{
    k_atomic_IntAddRelease(&s->nTasksActive, 1);
    /* Main never decrement its semaphore. */
    if (pTCtx != s->pLocalCtxs) k_SemaphoreInc(&pTCtx->sem);
}

void
k_ThreadPoolAdd(k_ThreadPool* s, k_ThreadPoolTaskPfn pfn, void* pArg, ssize_t argSize)
{
    k_ThreadPoolHeader header = (uint64_t)pfn << K_THREAD_POOL_PFN_SHIFT;

    const k_Span aSps[] = {
        {&header, sizeof(header)},
        {pArg, argSize},
    };
    while (!k_QueueMPMCPushV(&s->qSharedTasks, aSps, K_ASIZE(aSps)))
        ;
    k_ThreadPoolAddEpilogue(s);
}

void
k_ThreadPoolAddFuture(k_ThreadPool* s, k_Future* pFut, k_ThreadPoolTaskPfn pfn, void* pArg, ssize_t argSize)
{
    assert(pFut->pThreadPool == s && "use k_FutureCreate()");

    k_ThreadPoolHeader header = ((uint64_t)pfn << K_THREAD_POOL_PFN_SHIFT) | K_THREAD_POOL_FUTURE_BIT;
    void* aPayload[] = {(void*)header, pFut};
    const k_Span aSps[] = {
        {aPayload, sizeof(aPayload)},
        {pArg, argSize},
    };
    while (!k_QueueMPMCPushV(&s->qSharedTasks, aSps, K_ASIZE(aSps)))
        ;
    k_ThreadPoolAddEpilogue(s);
}

void
k_ThreadPoolAddPFuture(k_ThreadPool* s, k_Future* pFut, k_ThreadPoolTaskPfn pfn, void* pArg)
{
    assert(pFut->pThreadPool == s && "use k_FutureCreate()");

    k_ThreadPoolHeader header = ((uint64_t)pfn << K_THREAD_POOL_PFN_SHIFT) | K_THREAD_POOL_FUTURE_BIT | K_THREAD_POOL_PTR_BIT;
    void* aPayload[] = {(void*)header, pFut, pArg};
    while (!k_QueueMPMCPush(&s->qSharedTasks, aPayload, sizeof(aPayload)))
        ;
    k_ThreadPoolAddEpilogue(s);
}

void
k_ThreadPoolAddP(k_ThreadPool* s, k_ThreadPoolTaskPfn pfn, void* pArg)
{
    k_ThreadPoolHeader header = ((uint64_t)pfn << K_THREAD_POOL_PFN_SHIFT) | K_THREAD_POOL_PTR_BIT;
    void* aPayload[2] = {(void*)header, pArg};

    while (!k_QueueMPMCPush(&s->qSharedTasks, aPayload, sizeof(aPayload)))
        ;
    k_ThreadPoolAddEpilogue(s);
}

void
k_ThreadPoolStageAdd(k_ThreadPool* s, int stageI, k_ThreadPoolTaskPfn pfn, void* pArg, ssize_t argSize)
{
    assert(stageI >= 0 && stageI <= s->nThreads);

    k_ThreadPoolHeader header = (uint64_t)pfn << K_THREAD_POOL_PFN_SHIFT;

    const k_Span aSps[] = {
        {&header, sizeof(header)},
        {pArg, argSize},
    };
    while (!k_QueueMPMCPushV(&s->pLocalCtxs[stageI].q, aSps, K_ASIZE(aSps)))
        ;
    k_ThreadPoolAddLocalEpilogue(s, s->pLocalCtxs + stageI);
}

void
k_ThreadPoolStageAddFuture(k_ThreadPool* s, int stageI, k_Future* pFut, k_ThreadPoolTaskPfn pfn, void* pArg, ssize_t argSize)
{
    assert(pFut->pThreadPool == s && "use k_FutureCreate()");
    assert(stageI >= 0 && stageI <= s->nThreads);

    k_ThreadPoolHeader header = ((uint64_t)pfn << K_THREAD_POOL_PFN_SHIFT) | K_THREAD_POOL_FUTURE_BIT;
    void* aPayload[] = {(void*)header, pFut};
    const k_Span aSps[] = {
        {aPayload, sizeof(aPayload)},
        {pArg, argSize},
    };
    while (!k_QueueMPMCPushV(&s->pLocalCtxs[stageI].q, aSps, K_ASIZE(aSps)))
        ;
    k_ThreadPoolAddLocalEpilogue(s, s->pLocalCtxs + stageI);
}

void
k_ThreadPoolStageAddPFuture(k_ThreadPool* s, int stageI, k_Future* pFut, k_ThreadPoolTaskPfn pfn, void* pArg)
{
    assert(pFut->pThreadPool == s && "use k_FutureCreate()");
    assert(stageI >= 0 && stageI <= s->nThreads);

    k_ThreadPoolHeader header = ((uint64_t)pfn << K_THREAD_POOL_PFN_SHIFT) | K_THREAD_POOL_FUTURE_BIT | K_THREAD_POOL_PTR_BIT;
    void* aPayload[] = {(void*)header, pFut, pArg};
    while (!k_QueueMPMCPush(&s->pLocalCtxs[stageI].q, aPayload, sizeof(aPayload)))
        ;
    k_ThreadPoolAddLocalEpilogue(s, s->pLocalCtxs + stageI);
}

void
k_ThreadPoolStageAddP(k_ThreadPool* s, int stageI, k_ThreadPoolTaskPfn pfn, void* pArg)
{
    assert(stageI >= 0 && stageI <= s->nThreads);

    k_ThreadPoolHeader header = ((uint64_t)pfn << K_THREAD_POOL_PFN_SHIFT) | K_THREAD_POOL_PTR_BIT;
    void* aPayload[2] = {(void*)header, pArg};

    while (!k_QueueMPMCPush(&s->pLocalCtxs[stageI].q, aPayload, sizeof(aPayload)))
        ;
    k_ThreadPoolAddLocalEpilogue(s, s->pLocalCtxs + stageI);
}

#ifdef __GNUC__
    #pragma GCC diagnostic pop
#endif
