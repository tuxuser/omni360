#pragma once
#pragma warning(push, 1)
#include "inc/bearssl.h"
#pragma warning(pop)

// Replaces the portable ChaCha20 and Poly1305 of BearSSL with the vector and
// floating-point code of OpenSSL.
void SetVectorChaCha20Poly1305(br_ssl_engine_context* engine);

uint32_t VectorChaCha20(const void* key, const void* iv, uint32_t counter, void* data, size_t size);
void VectorPoly1305(const void* key, const void* iv, void* data, size_t size, const void* aad, size_t aadSize, void* tag,
    br_chacha20_run chacha20, int encrypt);
