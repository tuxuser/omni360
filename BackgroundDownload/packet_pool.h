// The memory in which the network stack keeps received packets until the socket
// delivers them. All system callers share 280 KB, which is less than the receive
// buffers of several fast connections need after the loss of a packet.
#pragma once
#include <xtl.h>

struct PoolLink
{
    PoolLink* next;
    PoolLink* previous;
};

// Sizes are in units of 32 bytes. The blocks of a memory area are contiguous.
struct PacketBlock
{
    BYTE unusedBytes;
    BYTE used;
    WORD tag;
    WORD units;
    WORD previousUnits; // Of the block before this one
    PoolLink link;      // Only in a free block
};

struct PacketPool
{
    void* owner;
    BYTE* begin;
    BYTE* end;
    DWORD flags;
    PoolLink lists[6]; // Free blocks of 1 to 5 units and of more
};

// Adds a memory area of at most 2 MB, which must remain allocated. Its size is a
// multiple of 32 bytes.
void AddPacketMemory(PacketPool* pool, void* memory, DWORD size);

// The mark is in the first block of the pool, which xam initializes when it
// creates the pool again.
bool HasAddedMemory(const PacketPool& pool);
void MarkAddedMemory(PacketPool* pool);

static const DWORD ORIGINAL_PACKET_POOL_SIZE = 280 * 1024;

// Returns how much data all connections together can have in transit. After the
// loss of a packet, the pool stores all of it. If the pool is then full, it cannot
// store the lost packet either, and all system callers wait until a timeout.
DWORD ReceiveBufferSize(DWORD poolSize);

// Adds memory to the pool of the system callers unless it has it already.
// Returns the size of the pool, which is the original one if that is not possible.
// The memory remains allocated. Only one thread at a time can call this function.
DWORD EnlargePacketPool();
