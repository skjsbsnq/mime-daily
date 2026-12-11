#include "ci_private.h"
#include <mime/ci_backend.h>

#ifdef MIME_DRIVER_POLICY_HEADER
/* Provisioned by the kernel build. The header defines static const
 * CI_DRIVER_AUTHORIZATION ci_boot_rules[] and its immutable evidence. */
#include MIME_DRIVER_POLICY_HEADER
#endif

/* The full file digest covers the certificate table and padding too. Slot
 * identity binds the decision to a file and to one effective driver rule.
 * All entries and outstanding leases are invalidated together on replacement
 * of any policy/trust/revocation input, and on an observed clock rollback. */
static ERESOURCE policy_lock;
static BOOLEAN enforcing;
static ERESOURCE cache_lock;
static const CI_DRIVER_AUTHORIZATION *policy_rules;
static ULONG rule_count;
static ULONG64 generation = 1;
static LONG64 last_clock;
static struct {
    const CI_DRIVER_AUTHORIZATION *rule;
    CI_IMAGE_LEASE lease;
    CI_PROOF proof;
} cache[16];

void SepInitializeImageTrust(void)
{
    ExInitializeResourceLite(&policy_lock);
    ExInitializeResourceLite(&cache_lock);
#ifdef MIME_DRIVER_POLICY_HEADER
    policy_rules = ci_boot_rules;
    rule_count = RTL_NUMBER_OF(ci_boot_rules);
#endif
    __atomic_store_n(&enforcing, TRUE, __ATOMIC_RELEASE);
}

static void invalidate(void)
{
    for (ULONG i = 0; i < RTL_NUMBER_OF(cache); i++)
        CiFreeProof(&cache[i].proof);
    memset(cache, 0, sizeof(cache));
    if (generation)
        generation++; /* exhausted generations permanently deny publication */
}

void SepReplaceImagePolicy(const CI_DRIVER_AUTHORIZATION *rules, ULONG count)
{
    ExAcquireResourceExclusiveLite(&policy_lock, TRUE);
    ExAcquireResourceExclusiveLite(&cache_lock, TRUE);
    invalidate();
    policy_rules = rules;
    rule_count = rules ? count : 0;
    ExReleaseResourceLite(&cache_lock);
    ExReleaseResourceLite(&policy_lock);
}

static LONG64 sample_clock(void)
{
    LONG64 now = ci_clock();
    if (now < last_clock)
        invalidate();
    last_clock = now;
    return last_clock;
}

static BOOLEAN current(const CI_IMAGE_LEASE *lease, LONG64 now)
{
    return generation && lease->generation == generation && lease->checked <= now && now < lease->until;
}

BOOLEAN SepBeginImagePublication(const CI_IMAGE_LEASE *lease)
{
    ExAcquireResourceExclusiveLite(&cache_lock, TRUE);
    if (current(lease, sample_clock()))
        return TRUE;
    ExReleaseResourceLite(&cache_lock);
    return FALSE;
}

void SepEndImagePublication(void)
{
    ExReleaseResourceLite(&cache_lock);
}

static BOOLEAN identity_authorized(ULONG volume, ULONG64 id)
{
    BOOLEAN present = FALSE;
    ExAcquireResourceSharedLite(&policy_lock, TRUE);
    for (ULONG i = 0; i < rule_count && !present; i++)
        present = policy_rules[i].volume == volume && policy_rules[i].file_id == id;
    ExReleaseResourceLite(&policy_lock);
    return present;
}

static NTSTATUS authorize_rule(CI_BYTES image, ULONG index, ULONG slot, CI_IMAGE_LEASE *lease,
                               BOOLEAN cached_only, BOOLEAN fresh)
{
    const CI_DRIVER_AUTHORIZATION *rule = &policy_rules[index];
    ExAcquireResourceExclusiveLite(&cache_lock, TRUE);
    LONG64 checked = sample_clock();
    if (rule->signing_level < 4 || rule->signing_level > 15 || checked < rule->valid_from ||
        (rule->valid_until && checked >= rule->valid_until)) {
        ExReleaseResourceLite(&cache_lock);
        return cached_only ? STATUS_NOT_FOUND : CI_BAD_IMAGE_HASH;
    }
    if (!fresh && cache[slot].rule == rule && current(&cache[slot].lease, checked)) {
        *lease = cache[slot].lease;
        ExReleaseResourceLite(&cache_lock);
        return STATUS_SUCCESS;
    }
    CI_IMAGE_LEASE decision = {.generation = generation, .checked = checked, .signing_level = rule->signing_level,
                               .rule_index = index, .cache_slot = slot};
    ExReleaseResourceLite(&cache_lock);
    if (cached_only || !decision.generation)
        return cached_only ? STATUS_NOT_FOUND : CI_BAD_IMAGE_HASH;
    CI_PROOF proof = {};
    NTSTATUS status = CiVerifyDriverWithReport(image, &rule->signer, &decision.until, &decision.digest, &proof);
    if (rule->valid_until && rule->valid_until < decision.until)
        decision.until = rule->valid_until;
    ExAcquireResourceExclusiveLite(&cache_lock, TRUE);
    if (status == STATUS_SUCCESS && current(&decision, sample_clock())) {
        cache[slot].rule = rule;
        cache[slot].lease = decision;
        CiFreeProof(&cache[slot].proof);
        cache[slot].proof = proof;
        *lease = decision;
    } else {
        CiFreeProof(&proof);
        if (status == STATUS_SUCCESS)
            status = CI_BAD_IMAGE_HASH;
    }
    ExReleaseResourceLite(&cache_lock);
    return status;
}

static NTSTATUS authorize(CI_BYTES image, ULONG volume, ULONG64 id, CI_IMAGE_LEASE *lease,
                          BOOLEAN cached_only, UCHAR minimum)
{
    UCHAR hash[32];
    mime_hash(&mime_sha256, image.bytes, image.size, hash);
    NTSTATUS status = cached_only ? STATUS_NOT_FOUND : CI_BAD_IMAGE_HASH;
    ExAcquireResourceSharedLite(&policy_lock, TRUE);
    for (ULONG i = 0; i < rule_count; i++) {
        const CI_DRIVER_AUTHORIZATION *rule = &policy_rules[i];
        if (rule->volume != volume || rule->file_id != id || rule->signing_level < minimum ||
            memcmp(hash, rule->image_sha256, sizeof(hash)))
            continue;
        ULONG slot = (hash[0] ^ (ULONG)id ^ i) % RTL_NUMBER_OF(cache);
        status = authorize_rule(image, i, slot, lease, cached_only, FALSE);
        if (status == STATUS_SUCCESS)
            break;
    }
    ExReleaseResourceLite(&policy_lock);
    return status;
}

static NTSTATUS read_signed_file(PFILE_OBJECT file, PUCHAR *bytes, PULONG size,
                                 PULONG volume, PULONG64 file_id, CI_IMAGE_LEASE *lease, BOOLEAN cached_only, UCHAR minimum)
{
    if (!MimeFsLockIdentity(file, volume, file_id) || !identity_authorized(*volume, *file_id))
        return cached_only ? STATUS_NOT_FOUND : CI_BAD_IMAGE_HASH;
    ULONG64 length;
    NTSTATUS status = IoQueryFileSize(file, &length);
    if (!NT_SUCCESS(status))
        return status;
    if (!length || length > (64u << 20))
        return STATUS_INVALID_IMAGE_FORMAT;
    PUCHAR copy = ExAllocatePool2(POOL_FLAG_NON_PAGED, length, KI_TAG('M','m','L','d'));
    if (!copy)
        return STATUS_INSUFFICIENT_RESOURCES;
    ULONG got = 0;
    status = IoReadFileObject(file, copy, (ULONG)length, 0, &got);
    if (NT_SUCCESS(status))
        status = got == length ? authorize((CI_BYTES){copy, got}, *volume, *file_id, lease, cached_only, minimum)
                               : STATUS_END_OF_FILE;
    if (status != STATUS_SUCCESS) {
        ExFreePool(copy);
        return NT_SUCCESS(status) ? CI_BAD_IMAGE_HASH : status;
    }
    *bytes = copy;
    *size = got;
    return STATUS_SUCCESS;
}

NTSTATUS SepReadAuthorizedDriver(PFILE_OBJECT file, PUCHAR *bytes, PULONG size,
                                 PULONG volume, PULONG64 file_id, CI_IMAGE_LEASE *lease)
{
    return read_signed_file(file, bytes, size, volume, file_id, lease, FALSE, 0);
}

static NTSTATUS query_file(PFILE_OBJECT file, BOOLEAN cached_only, UCHAR minimum, CI_IMAGE_LEASE *lease)
{
    PUCHAR bytes;
    ULONG size, volume;
    ULONG64 id;
    NTSTATUS status = read_signed_file(file, &bytes, &size, &volume, &id, lease, cached_only, minimum);
    if (status == STATUS_SUCCESS)
        ExFreePool(bytes);
    return status;
}

NTSTATUS SepQueryDriverSigningLease(PFILE_OBJECT file, BOOLEAN cached_only, CI_IMAGE_LEASE *lease)
{
    return query_file(file, cached_only, 0, lease);
}

/* Called with cache_lock held. CiFreePolicyInfo owns a successful report's
 * one allocation. A signer without verified timestamp evidence has no TSA. */
static NTSTATUS copy_report(ULONG slot, CI_REPORT *signer, PLARGE_INTEGER time, CI_REPORT *tsa)
{
    if (signer && signer == tsa)
        return STATUS_INVALID_PARAMETER;
    CI_PROOF result = cache[slot].proof;
    result.signer.chain = signer ? CiCopyChain(result.signer.chain) : nullptr;
    if (signer && !result.signer.chain)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (tsa && result.tsa.chain) {
        result.tsa.chain = CiCopyChain(result.tsa.chain);
        if (!result.tsa.chain) {
            CiFreeProof(&result);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    if (signer)
        *signer = result.signer;
    if (tsa)
        *tsa = result.tsa;
    if (time)
        time->QuadPart = result.signing_time;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI SeCiValidateFileObject(PFILE_OBJECT file, ULONG flags, UCHAR level, PVOID signer,
                                      PVOID tsa, PLARGE_INTEGER time, PUCHAR digest, PULONG size, PULONG algorithm)
{
    if (!file || (digest && !size))
        return STATUS_INVALID_PARAMETER;
    if (flags)
        return STATUS_NOT_SUPPORTED;
    CI_IMAGE_LEASE lease;
    NTSTATUS status = query_file(file, FALSE, level, &lease);
    if (status != STATUS_SUCCESS)
        return status;
    if (lease.signing_level < level || !SepBeginImagePublication(&lease))
        return CI_BAD_IMAGE_HASH;
    ULONG slot = lease.cache_slot;
    const CI_PE_DIGEST *result = &cache[slot].lease.digest;
    if (cache[slot].rule != &policy_rules[lease.rule_index] || !current(&cache[slot].lease, last_clock)) {
        status = CI_BAD_IMAGE_HASH;
    } else if (size && *size < result->size) {
        *size = result->size;
        status = STATUS_BUFFER_TOO_SMALL;
    } else {
        status = copy_report(slot, signer, time, tsa);
        if (status == STATUS_SUCCESS) {
            if (digest)
                memcpy(digest, result->bytes, result->size);
            if (size)
                *size = result->size;
            if (algorithm)
                *algorithm = result->algorithm;
        }
    }
    SepEndImagePublication();
    return status;
}

/* A detached caller supplies neither a file identity nor all the PE bytes.
 * Only a proof over the policy owner's exact image may answer this query. */
typedef struct {
    CI_BYTES digest;
    ULONG algorithm;
    BOOLEAN catalog;
    UCHAR table_hash[32];
    CI_REPORT *signer, *tsa;
    PLARGE_INTEGER time;
    PUNICODE_STRING name;
} CI_DETACHED_QUERY;

static NTSTATUS detached_result(const CI_DETACHED_QUERY *q, ULONG slot)
{
    const CI_PE_DIGEST *digest = &cache[slot].lease.digest;
    if (digest->algorithm != q->algorithm || !ci_equal((CI_BYTES){digest->bytes, digest->size}, q->digest) ||
        (!q->catalog && memcmp(digest->table_sha256, q->table_hash, sizeof(q->table_hash))))
        return STATUS_NOT_FOUND;
    UNICODE_STRING path = {};
    if (q->name) {
        const UNICODE_STRING *source = &cache[slot].rule->signer.catalog_name;
        if (!source->Buffer || !source->Length || (source->Length & 1) || source->Length > 65532)
            return STATUS_NOT_FOUND;
        path.MaximumLength = source->Length + sizeof(WCHAR);
        path.Buffer = ExAllocatePool2(POOL_FLAG_PAGED, path.MaximumLength, KI_TAG('C','i','C','n'));
        if (!path.Buffer)
            return STATUS_INSUFFICIENT_RESOURCES;
        path.Length = source->Length;
        memcpy(path.Buffer, source->Buffer, path.Length);
        path.Buffer[path.Length / sizeof(WCHAR)] = 0;
    }
    NTSTATUS status = copy_report(slot, q->signer, q->time, q->tsa);
    if (status == STATUS_SUCCESS && q->name)
        *q->name = path;
    else if (path.Buffer)
        ExFreePool(path.Buffer);
    return status;
}

static NTSTATUS find_detached(const CI_DETACHED_QUERY *q, BOOLEAN fresh)
{
    NTSTATUS status = STATUS_NOT_FOUND;
    ExAcquireResourceSharedLite(&policy_lock, TRUE);
    for (ULONG i = 0; i < rule_count; i++) {
        const CI_DRIVER_AUTHORIZATION *rule = &policy_rules[i];
        if ((rule->signer.catalog.size != 0) != q->catalog)
            continue;
        ULONG slot = (rule->image_sha256[0] ^ (ULONG)rule->file_id ^ i) % RTL_NUMBER_OF(cache);
        ExAcquireResourceExclusiveLite(&cache_lock, TRUE);
        if (!fresh && cache[slot].rule == rule && current(&cache[slot].lease, sample_clock())) {
            status = detached_result(q, slot);
            ExReleaseResourceLite(&cache_lock);
        } else {
            ExReleaseResourceLite(&cache_lock);
            CI_BYTES image = rule->reference_image;
            if (!image.bytes || !image.size || image.size > (64u << 20))
                continue;
            UCHAR hash[32];
            mime_hash(&mime_sha256, image.bytes, image.size, hash);
            if (memcmp(hash, rule->image_sha256, sizeof(hash)))
                continue;
            CI_IMAGE_LEASE lease;
            if (authorize_rule(image, i, slot, &lease, FALSE, fresh) != STATUS_SUCCESS)
                continue;
            ExAcquireResourceExclusiveLite(&cache_lock, TRUE);
            LONG64 now = sample_clock();
            if (cache[slot].rule == rule && current(&cache[slot].lease, now))
                status = detached_result(q, slot);
            ExReleaseResourceLite(&cache_lock);
        }
        if (status != STATUS_NOT_FOUND)
            break;
    }
    ExReleaseResourceLite(&policy_lock);
    return status;
}

NTSTATUS NTAPI SeCiCheckSignedFile(PVOID hash, SIZE_T size, ULONG algorithm, PVOID table, ULONG table_size,
                                   PVOID signer, PLARGE_INTEGER time, PVOID tsa)
{
    if (!hash || !size || size > MIME_HASH_MAX_DIGEST || !table || table_size < 8 || table_size > (8u << 20))
        return CI_BAD_IMAGE_HASH;
    CI_DETACHED_QUERY q = {.digest = {hash, (ULONG)size}, .algorithm = algorithm, .signer = signer,
                           .tsa = tsa, .time = time};
    mime_hash(&mime_sha256, table, table_size, q.table_hash);
    NTSTATUS status = find_detached(&q, FALSE);
    return status == STATUS_NOT_FOUND ? CI_BAD_IMAGE_HASH : status;
}

NTSTATUS NTAPI SeCiVerifyHashInCatalog(PVOID hash, SIZE_T size, ULONG algorithm, BOOLEAN reload, ULONG flags,
                                       ULONG policy_flags, PVOID signer, PUNICODE_STRING name,
                                       PLARGE_INTEGER time, PVOID tsa)
{
    if (!hash || !size || size > MIME_HASH_MAX_DIGEST)
        return STATUS_INVALID_PARAMETER;
    if (flags || policy_flags)
        return STATUS_NOT_SUPPORTED;
    CI_DETACHED_QUERY q = {.digest = {hash, (ULONG)size}, .algorithm = algorithm, .catalog = TRUE,
                           .signer = signer, .tsa = tsa, .time = time, .name = name};
    return find_detached(&q, reload);
}


ULONG SepImageIntegrityOptions(void)
{
    /* Service images outside the built-in ROM grants need a current
     * signed-image decision before publication. */
    return __atomic_load_n(&enforcing, __ATOMIC_ACQUIRE) ? 1u : 0u;
}
