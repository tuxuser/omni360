// Helpers for the generated file trust_anchors.cpp.
#pragma once
#include "net_stream.h"
#include <string.h>

template <size_t NAME_SIZE>
br_x509_trust_anchor MakeAnchor(const unsigned char (&name)[NAME_SIZE], int keyType)
{
    br_x509_trust_anchor anchor;
    memset(&anchor, 0, sizeof anchor);
    anchor.dn.data = (unsigned char*)name;
    anchor.dn.len = NAME_SIZE;
    anchor.flags = BR_X509_TA_CA;
    anchor.pkey.key_type = (unsigned char)keyType;
    return anchor;
}

template <size_t NAME_SIZE, size_t N_SIZE, size_t E_SIZE>
br_x509_trust_anchor RsaAnchor(const unsigned char (&name)[NAME_SIZE], const unsigned char (&n)[N_SIZE],
    const unsigned char (&e)[E_SIZE])
{
    br_x509_trust_anchor anchor = MakeAnchor(name, BR_KEYTYPE_RSA);
    anchor.pkey.key.rsa.n = (unsigned char*)n;
    anchor.pkey.key.rsa.nlen = N_SIZE;
    anchor.pkey.key.rsa.e = (unsigned char*)e;
    anchor.pkey.key.rsa.elen = E_SIZE;
    return anchor;
}

template <size_t NAME_SIZE, size_t Q_SIZE>
br_x509_trust_anchor EcAnchor(const unsigned char (&name)[NAME_SIZE], int curve, const unsigned char (&q)[Q_SIZE])
{
    br_x509_trust_anchor anchor = MakeAnchor(name, BR_KEYTYPE_EC);
    anchor.pkey.key.ec.curve = curve;
    anchor.pkey.key.ec.q = (unsigned char*)q;
    anchor.pkey.key.ec.qlen = Q_SIZE;
    return anchor;
}
