#include "ack_pacing.h"
#include "ack_pacer.h"
#include "system_net.h"

// Structures of the kernel
struct DeferredCall
{
    DWORD words[7];
};
struct KernelTimer
{
    DWORD words[10];
};

typedef BOOL (*InterceptCallback)(void* context, const BYTE* frame, UINT size);

extern "C"
{
    int NetDll_XnpEthernetInterceptSetCallbacks(DWORD caller, InterceptCallback transmit, InterceptCallback receive, void* context, DWORD flags);
    int NetDll_XnpEthernetInterceptXmit(DWORD caller, const BYTE* frame, UINT size);
    void KeInitializeDpc(DeferredCall* call, void (*routine)(DeferredCall*, void*, void*, void*), void* context);
    void KeInitializeTimerEx(KernelTimer* timer, DWORD type, DWORD processType);
    BOOLEAN KeSetTimerEx(KernelTimer* timer, LARGE_INTEGER due, LONG periodMs, DeferredCall* call);
    BOOLEAN KeCancelTimer(KernelTimer* timer);
    BYTE KfAcquireSpinLock(DWORD* lock);
    void KfReleaseSpinLock(DWORD* lock, BYTE previousLevel);
}

static AckPacer g_pacer;
static DWORD g_lock; // Never held during a call of the network stack, which calls HoldFrame under its own lock
static KernelTimer g_timer;
static DeferredCall g_call;

static ULONGLONG Microseconds()
{
    static const DWORD TICKS_PER_SECOND = 49875000;
    // The high half can be wrong while the low half is 0.
    ULONGLONG ticks;
    do
        ticks = __mftb();
    while ((DWORD)ticks == 0);
    return ticks * 1000 / (TICKS_PER_SECOND / 1000);
}

static BOOL HoldFrame(void*, const BYTE* frame, UINT size)
{
    const BYTE level = KfAcquireSpinLock(&g_lock);
    const bool held = g_pacer.Hold((BYTE*)frame, size, Microseconds());
    KfReleaseSpinLock(&g_lock, level);
    return held;
}

static BOOL IgnoreFrame(void*, const BYTE*, UINT)
{
    return FALSE;
}

static void SendFrames(ULONGLONG time)
{
    for (;;)
    {
        AckFrame frame;
        const BYTE level = KfAcquireSpinLock(&g_lock);
        const bool due = g_pacer.Take(time, &frame);
        KfReleaseSpinLock(&g_lock, level);
        if (!due)
            return;
        NetDll_XnpEthernetInterceptXmit(SYSTEM_CALLER, frame.data, frame.size);
    }
}

static void SendDueFrames(DeferredCall*, void*, void*, void*)
{
    SendFrames(Microseconds());
}

AckPacing::AckPacing(bool enabled) : m_active(false)
{
    if (!enabled)
        return;
    static bool initialized;
    if (!initialized)
    {
        static const DWORD SYNCHRONIZATION_TIMER = 1;
        static const DWORD SYSTEM_PROCESS = 2; // The timer continues when the title changes.
        KeInitializeTimerEx(&g_timer, SYNCHRONIZATION_TIMER, SYSTEM_PROCESS);
        KeInitializeDpc(&g_call, SendDueFrames, NULL);
        initialized = true;
    }
    const BYTE level = KfAcquireSpinLock(&g_lock);
    g_pacer.Start();
    KfReleaseSpinLock(&g_lock, level);
    m_active = NetDll_XnpEthernetInterceptSetCallbacks(SYSTEM_CALLER, HoldFrame, IgnoreFrame, NULL, 0) == 0;
    if (!m_active)
        return;
    LARGE_INTEGER due;
    due.QuadPart = -10000; // 1 ms from this time
    KeSetTimerEx(&g_timer, due, 1, &g_call);
}

AckPacing::~AckPacing()
{
    if (!m_active)
        return;
    NetDll_XnpEthernetInterceptSetCallbacks(SYSTEM_CALLER, NULL, NULL, NULL, 0);
    KeCancelTimer(&g_timer);
    SendFrames(~0ull);
}
