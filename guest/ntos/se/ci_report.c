#include "ci_private.h"

void CiFreeProof(CI_PROOF *proof)
{
    if (proof->signer.chain)
        ExFreePool(proof->signer.chain);
    if (proof->tsa.chain)
        ExFreePool(proof->tsa.chain);
    *proof = (CI_PROOF){};
}

/* The arrays precede variable-length DER bytes so their alignment is
 * independent of certificate and name lengths. */
static UCHAR *append(UCHAR **cursor, CI_BYTES src)
{
    UCHAR *start = *cursor;
    if (src.size)
        memcpy(start, src.bytes, src.size);
    *cursor += src.size;
    return src.size ? start : nullptr;
}

CI_CHAIN *CiBuildChain(const CI_MEMBER_INPUT *path, ULONG count, CI_BYTES purposes, ULONG root_policy)
{
    CI_BYTES list = purposes;
    ULONG eku_count = 0;
    CI_ITEM oid;
    while (ci_take(&list, 6, &oid))
        eku_count++;
    if (list.size || !count || eku_count > 128)
        return nullptr;
    SIZE_T size = sizeof(CI_CHAIN) + count * sizeof(CI_BLOB) + eku_count * sizeof(CI_BLOB) +
                  (count - 1) * sizeof(CI_MEMBER) + purposes.size;
    for (ULONG i = 0; i < count; i++) {
        size += path[i].key.size;
        if (i + 1 < count)
            size += (SIZE_T)path[i].der.size + path[i].subject_cn.size + path[i].issuer_cn.size;
    }
    if (size > (256u << 10))
        return nullptr;
    CI_CHAIN *chain = ExAllocatePool2(POOL_FLAG_PAGED, size, CI_CHAIN_TAG);
    if (!chain)
        return nullptr;
    chain->size = (ULONG)size;
    chain->root_policy = root_policy;
    chain->key_count = count;
    chain->eku_count = eku_count;
    chain->member_count = count - 1;
    chain->keys = (CI_BLOB *)(chain + 1);
    chain->ekus = chain->keys + count;
    chain->members = (CI_MEMBER *)(chain->ekus + eku_count);
    UCHAR *cursor = (UCHAR *)(chain->members + chain->member_count);
    for (ULONG i = 0; i < eku_count; i++) {
        ci_take(&purposes, 6, &oid);
        chain->ekus[i] = (CI_BLOB){oid.value.size, append(&cursor, oid.value)};
    }
    for (ULONG i = 0; i < count; i++) {
        const CI_MEMBER_INPUT *p = &path[i];
        chain->keys[i] = (CI_BLOB){p->key.size, append(&cursor, p->key)};
        if (i == chain->member_count)
            break;
        CI_MEMBER *m = &chain->members[i];
        m->algorithm = p->alg == &mime_sha256 ? 0x800c : p->alg == &mime_sha384 ? 0x800d : 0x800e;
        m->digest_size = p->alg->digest_size;
        mime_hash(p->alg, p->tbs.bytes, p->tbs.size, m->digest);
        m->subject = (CI_NAME){append(&cursor, p->subject_cn), (USHORT)p->subject_cn.size, p->subject_tag};
        m->issuer = (CI_NAME){append(&cursor, p->issuer_cn), (USHORT)p->issuer_cn.size, p->issuer_tag};
        m->cert = (CI_BLOB){p->der.size, append(&cursor, p->der)};
    }
    return chain;
}

CI_CHAIN *CiCopyChain(const CI_CHAIN *source)
{
    CI_CHAIN *copy = ExAllocatePool2(POOL_FLAG_PAGED, source->size, CI_CHAIN_TAG);
    if (!copy)
        return nullptr;
    memcpy(copy, source, source->size);
#define REBASE(p) do { if (p) (p) = (void *)((UCHAR *)copy + ((const UCHAR *)(p) - (const UCHAR *)source)); } while (0)
    REBASE(copy->keys);
    REBASE(copy->ekus);
    REBASE(copy->members);
    for (ULONG i = 0; i < copy->key_count; i++)
        REBASE(copy->keys[i].data);
    for (ULONG i = 0; i < copy->eku_count; i++)
        REBASE(copy->ekus[i].data);
    for (ULONG i = 0; i < copy->member_count; i++) {
        REBASE(copy->members[i].issuer.data);
        REBASE(copy->members[i].subject.data);
        REBASE(copy->members[i].cert.data);
    }
#undef REBASE
    return copy;
}
