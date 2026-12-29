#include "chacha20_poly1305.h"
#include <xtl.h>
#include <string.h>

#pragma warning(disable : 4189) // The compiler ignores the use of a variable in __asm.

#pragma section(".openssl", read, execute)
#define OPENSSL_CODE __declspec(allocate(".openssl")) __declspec(align(128)) extern
#include "openssl_code.inc"

typedef void (*ChaCha20Code)(BYTE* out, const BYTE* in, size_t size, const DWORD key[8], const DWORD counter[4]);
typedef void (*Poly1305Code)(void* state, const void* input, const void* sizeOrNonce, DWORD padBit);

static const DWORD BLOCK_SIZE = 16;

static DWORD ReadLittleEndian(const BYTE* p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (DWORD)p[3] << 24;
}

static void WriteLittleEndian(BYTE* p, DWORD value)
{
    for (int i = 0; i < 4; ++i)
        p[i] = (BYTE)(value >> 8 * i);
}

uint32_t VectorChaCha20(const void* key, const void* iv, uint32_t counter, void* data, size_t size)
{
    DWORD keyWords[8];
    DWORD counterWords[4] = { counter };
    for (int i = 0; i < 8; ++i)
        keyWords[i] = ReadLittleEndian((const BYTE*)key + 4 * i);
    for (int i = 0; i < 3; ++i)
        counterWords[i + 1] = ReadLittleEndian((const BYTE*)iv + 4 * i);

    // A function must preserve vr14 to vr19 on the console, but not on Linux.
    __declspec(align(16)) __vector4 registers[6];
    __vector4* const saved = registers;
    __asm {
        lwz r11, saved
        li r10, 0
        stvx vr14, r11, r10
        li r10, 16
        stvx vr15, r11, r10
        li r10, 32
        stvx vr16, r11, r10
        li r10, 48
        stvx vr17, r11, r10
        li r10, 64
        stvx vr18, r11, r10
        li r10, 80
        stvx vr19, r11, r10
    }
    ((ChaCha20Code)((const BYTE*)g_chacha20 + ChaCha20_ctr32_vmx_offset))((BYTE*)data, (const BYTE*)data, size, keyWords,
        counterWords);
    __asm {
        lwz r11, saved
        li r10, 0
        lvx vr14, r11, r10
        li r10, 16
        lvx vr15, r11, r10
        li r10, 32
        lvx vr16, r11, r10
        li r10, 48
        lvx vr17, r11, r10
        li r10, 64
        lvx vr18, r11, r10
        li r10, 80
        lvx vr19, r11, r10
    }
    return counter + (uint32_t)((size + 63) / 64);
}

// The 32-bit code restores only the low half of the registers r28 to r31.
static __declspec(noinline) void CallPoly1305(DWORD offset, void* state, const void* input, const void* sizeOrNonce, DWORD padBit)
{
    ULONGLONG registers[4];
    ULONGLONG* const saved = registers;
    __asm {
        lwz r11, saved
        std r28, 0(r11)
        std r29, 8(r11)
        std r30, 16(r11)
        std r31, 24(r11)
    }
    ((Poly1305Code)((const BYTE*)g_poly1305 + offset))(state, input, sizeOrNonce, padBit);
    __asm {
        lwz r11, saved
        ld r28, 0(r11)
        ld r29, 8(r11)
        ld r30, 16(r11)
        ld r31, 24(r11)
    }
}

// Pads the last block with zeros.
static void AddBlocks(void* state, const BYTE* data, size_t size)
{
    const size_t whole = size & ~(size_t)(BLOCK_SIZE - 1);
    if (whole != 0)
        CallPoly1305(poly1305_blocks_fpu_offset, state, data, (const void*)whole, 1);
    if (whole != size)
    {
        BYTE last[BLOCK_SIZE] = { 0 };
        memcpy(last, data + whole, size - whole);
        CallPoly1305(poly1305_blocks_fpu_offset, state, last, (const void*)BLOCK_SIZE, 1);
    }
}

void VectorPoly1305(const void* key, const void* iv, void* data, size_t size, const void* aad, size_t aadSize, void* tag,
    br_chacha20_run chacha20, int encrypt)
{
    BYTE oneTimeKey[32] = { 0 };
    chacha20(key, iv, 0, oneTimeKey, sizeof oneTimeKey);
    if (encrypt)
        chacha20(key, iv, 1, data, size);

    DWORD nonce[4];
    for (int i = 0; i < 4; ++i)
        nonce[i] = ReadLittleEndian(oneTimeKey + 16 + 4 * i);
    BYTE sizes[BLOCK_SIZE] = { 0 };
    WriteLittleEndian(sizes, (DWORD)aadSize);
    WriteLittleEndian(sizes + 8, (DWORD)size);

    __declspec(align(16)) BYTE state[192] = { 0 }; // OpenSSL reserves 24 doubles.
    CallPoly1305(poly1305_init_fpu_offset, state, oneTimeKey, NULL, 0);
    AddBlocks(state, (const BYTE*)aad, aadSize);
    AddBlocks(state, (const BYTE*)data, size);
    AddBlocks(state, sizes, sizeof sizes);
    CallPoly1305(poly1305_emit_fpu_offset, state, tag, nonce, 0);

    if (!encrypt)
        chacha20(key, iv, 1, data, size);
}

void SetVectorChaCha20Poly1305(br_ssl_engine_context* engine)
{
    br_ssl_engine_set_chacha20(engine, VectorChaCha20);
    br_ssl_engine_set_poly1305(engine, VectorPoly1305);
}
