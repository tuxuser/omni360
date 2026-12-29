#!/bin/sh
# Assembles the PowerPC code of OpenSSL 3.5.4 into openssl_code.inc. Needs perl and
# the binutils for powerpc64-linux-gnu.
set -e
cd "$(dirname "$0")/.."
out=$(mktemp -d)
trap 'rm -r "$out"' EXIT

# Arguments: script, perlasm flavor, assembler option, array name, functions
assemble() {
    script=$1 flavor=$2 option=$3 name=$4
    shift 4
    perl "third_party/openssl/crypto/$script" "$flavor" "$out/code.s"
    powerpc64-linux-gnu-as "$option" -mbig -many -maltivec "$out/code.s" -o "$out/code.o"
    powerpc64-linux-gnu-objcopy -O binary -j .text --pad-to 0 "$out/code.o" "$out/code.bin"
    for function; do
        address=$(powerpc64-linux-gnu-nm "$out/code.o" | awk -v name="$function" '$2 ~ /[tT]/ && ($3 == name || $3 == "." name) { print $1 }')
        [ -n "$address" ]
        echo "static const DWORD ${function}_offset = 0x$(echo "$address" | tail -c 9);"
    done
    echo "OPENSSL_CODE const DWORD $name[] = {"
    od -An -v -tx4 --endian=big -w32 "$out/code.bin" | sed 's/ \([0-9a-f]*\)/0x\1,/g'
    echo "};"
}

{
    echo "// Created by tools/update_openssl_code.sh from third_party/openssl."
    echo "// Copyright 2016-2020 The OpenSSL Project Authors. Licensed under the Apache License 2.0."
    assemble chacha/asm/chacha-ppc.pl linux64 -a64 g_chacha20 ChaCha20_ctr32_vmx
    # The console runs in 32-bit mode, in which the 64-bit code loses carries.
    assemble poly1305/asm/poly1305-ppcfp.pl linux32 -a32 g_poly1305 poly1305_init_fpu poly1305_blocks_fpu poly1305_emit_fpu
} > "$out/openssl_code.inc"
mv "$out/openssl_code.inc" openssl_code.inc
