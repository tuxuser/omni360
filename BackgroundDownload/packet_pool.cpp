#include "packet_pool.h"

static const DWORD UNIT_SIZE = 32;

// The ends of a memory area are used blocks, so that a free block never merges
// with something outside.
static void CreateEnd(PacketBlock* block, WORD tag, WORD previousUnits)
{
    block->unusedBytes = UNIT_SIZE;
    block->used = 1;
    block->tag = tag;
    block->units = 1;
    block->previousUnits = previousUnits;
}

void AddPacketMemory(PacketPool* pool, void* memory, DWORD size)
{
    BYTE* const begin = (BYTE*)memory;
    PacketBlock* const block = (PacketBlock*)(begin + UNIT_SIZE);
    block->unusedBytes = 0;
    block->used = 0;
    block->tag = 0;
    block->units = (WORD)(size / UNIT_SIZE - 2);
    block->previousUnits = 1;
    CreateEnd((PacketBlock*)begin, 0x5466, 0);
    CreateEnd((PacketBlock*)(begin + size - UNIT_SIZE), 0x5467, block->units);

    PoolLink* const list = &pool->lists[5];
    block->link.next = list;
    block->link.previous = list->previous;
    list->previous->next = &block->link;
    list->previous = &block->link;
}

DWORD ReceiveBufferSize(DWORD poolSize)
{
    return poolSize / 4 * 3; // The rest is for the headers of the packets and for other connections.
}

bool HasAddedMemory(const PacketPool& pool)
{
    return ((const PacketBlock*)pool.begin)->previousUnits != 0;
}

void MarkAddedMemory(PacketPool* pool)
{
    ((PacketBlock*)pool->begin)->previousUnits = 1; // No block is before it, so xam does not read this.
}
