#pragma once
#include <xtl.h>

// Allocates memory that a title change does not free. Returns NULL if too
// little is available.
void* AllocateSystemMemory(DWORD size);
