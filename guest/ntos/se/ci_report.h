#ifndef MIME_CI_REPORT_H
#define MIME_CI_REPORT_H
#include "image_trust.h"
#include <crypto/crypto.h>

/* 64-bit CI.dll 26300 layouts from 6ab6fb3b. All returned nested pointers
 * refer to one allocation owned by CiFreePolicyInfo. */
typedef struct {
    ULONG size;
    UCHAR *data;
} CI_BLOB;
typedef struct {
    UCHAR *data;
    USHORT size;
    UCHAR tag;
} CI_NAME;
typedef struct {
    ULONG algorithm, digest_size;
    UCHAR digest[64];
    CI_NAME subject, issuer;
    CI_BLOB cert;
} CI_MEMBER;
typedef struct {
    ULONG size;
    CI_BLOB *keys;
    ULONG key_count;
    CI_BLOB *ekus;
    ULONG eku_count;
    CI_MEMBER *members;
    ULONG member_count, root_policy;
    CI_BLOB signer_policy;
    UCHAR reserved[32];
} CI_CHAIN;
typedef struct {
    ULONG size;
    NTSTATUS status;
    ULONG flags;
    CI_CHAIN *chain;
    LONG64 revocation, not_before, not_after;
} CI_REPORT;
typedef struct {
    CI_REPORT signer, tsa;
    LONG64 signing_time;
} CI_PROOF;
void CiFreeProof(CI_PROOF *proof);
MIME_STATIC_ASSERT(sizeof(CI_CHAIN) == 104, "CI chain header");
MIME_STATIC_ASSERT(sizeof(CI_MEMBER) == 120, "CI chain member");
MIME_STATIC_ASSERT(sizeof(CI_REPORT) == 48, "CI policy info");

#define CI_CHAIN_TAG 0x72634943u
typedef struct {
    CI_BYTES der, tbs, key, subject_cn, issuer_cn;
    UCHAR subject_tag, issuer_tag;
    const MimeHashAlg *alg;
} CI_MEMBER_INPUT;
CI_CHAIN *CiBuildChain(const CI_MEMBER_INPUT *path, ULONG count, CI_BYTES leaf_purposes, ULONG root_policy);
CI_CHAIN *CiCopyChain(const CI_CHAIN *source);
#endif
