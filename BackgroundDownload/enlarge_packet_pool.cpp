// Addresses of xam 17559
#include "packet_pool.h"
#include "system_memory.h"

typedef BYTE (*AcquireLock)(DWORD* lock);
typedef void (*ReleaseLock)(DWORD* lock, BYTE previousLevel);

static const DWORD ACQUIRE_ADDRESS = 0x81763388;
static const DWORD RELEASE_ADDRESS = 0x81763410;
static const DWORD ALLOCATE_ADDRESS = 0x81748718;
static const DWORD FREE_ADDRESS = 0x817488F0;
static DWORD* const LOCK = (DWORD*)0x81AC7C00;
static BYTE* const* const NETWORK = (BYTE* const*)0x81AC7C04;
static const DWORD SYSTEM_POOL_OFFSET = 0x828; // In the network object
static const DWORD MAX_ADDED_SIZE = 1024 * 1024;
static const DWORD MIN_ADDED_SIZE = 512 * 1024;

static bool HasCode(DWORD address, DWORD first, DWORD second, DWORD third)
{
    const DWORD* const code = (const DWORD*)address;
    return code[1] == first && code[2] == second && code[3] == third;
}

static bool IsKnownXam()
{
    return HasCode(ACQUIRE_ADDRESS, 0x4BFCA039, 0x9421FF80, 0x7C7B1B78)
        && HasCode(RELEASE_ADDRESS, 0x4BFC9FB9, 0x9421FF90, 0x3D6081AC)
        && HasCode(ALLOCATE_ADDRESS, 0x4BFE4CA5, 0x9421FF70, 0x3D6081AC)
        && HasCode(FREE_ADDRESS, 0x4BFE4AD9, 0x9421FF90, 0x3D6081AC);
}

static void* AllocateArea(DWORD* size)
{
    for (*size = MAX_ADDED_SIZE; *size >= MIN_ADDED_SIZE; *size /= 2)
    {
        void* const memory = AllocateSystemMemory(*size);
        if (memory)
            return memory;
    }
    return NULL;
}

static bool AddOnce(void* memory, DWORD size)
{
    BYTE* const network = *NETWORK;
    if (!network)
        return false;
    PacketPool* const pool = (PacketPool*)(network + SYSTEM_POOL_OFFSET);
    if (pool->owner != network || pool->end - pool->begin != ORIGINAL_PACKET_POOL_SIZE)
        return false;
    if (!HasAddedMemory(*pool))
    {
        AddPacketMemory(pool, memory, size);
        MarkAddedMemory(pool);
    }
    return true;
}

DWORD EnlargePacketPool()
{
    static void* memory;
    static DWORD size;
    if (!IsKnownXam())
        return ORIGINAL_PACKET_POOL_SIZE;
    if (!memory)
        memory = AllocateArea(&size);
    if (!memory)
        return ORIGINAL_PACKET_POOL_SIZE;
    const BYTE level = ((AcquireLock)ACQUIRE_ADDRESS)(LOCK);
    const bool added = AddOnce(memory, size);
    ((ReleaseLock)RELEASE_ADDRESS)(LOCK, level);
    return ORIGINAL_PACKET_POOL_SIZE + (added ? size : 0);
}
