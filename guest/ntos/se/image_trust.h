#ifndef MIME_SE_IMAGE_TRUST_H
#define MIME_SE_IMAGE_TRUST_H
#include "../ntos.h"

typedef struct {
    const UCHAR *bytes;
    ULONG size;
} CI_BYTES;

/* Private input from the policy owner. An effective rule is specific to this
 * image and use. The owner holds its trust/CRL snapshot through publication.
 * Root is a DER certificate. Publisher is SHA-256 of the complete leaf DER.
 * Crls contains the current complete issuer CRLs, selected by the authority. */
typedef struct CI_DRIVER_RULE {
    CI_BYTES root;
    UCHAR publisher[32];
    CI_BYTES required_eku; /* DER OID value, in addition to id-kp-codeSigning */
    const CI_BYTES *crls;
    ULONG crl_count;
    ULONG root_policy, policy_flags; /* effective CI classification of the anchor */
    CI_BYTES catalog; /* optional immutable catalog selected by this rule */
    UNICODE_STRING catalog_name;
    /* A separately authorized timestamp signer, its root and current CRLs.
     * token_policy specifies the RFC 3161 TSTInfo.policy accepted from it. */
    const struct CI_DRIVER_RULE *tsa;
    CI_BYTES token_policy;
    BOOLEAN require_timestamp;
} CI_DRIVER_RULE;

#define CI_BAD_IMAGE_HASH ((NTSTATUS)0xc0000428L)
#define CI_CERT_REVOKED ((NTSTATUS)0xc0000603L)
#define CI_REVOCATION_OFFLINE ((NTSTATUS)0xc000038bL)
typedef struct {
    ULONG algorithm, size;
    UCHAR bytes[64];
    UCHAR signer_tbs_sha256[32];
    UCHAR table_sha256[32];
} CI_PE_DIGEST;
NTSTATUS SepVerifyDriverImage(CI_BYTES image, const CI_DRIVER_RULE *rule, LONG64 *valid_until,
                              CI_PE_DIGEST *digest);

typedef struct {
    ULONG volume;
    ULONG64 file_id;
    UCHAR image_sha256[32];
    /* Optional policy-owned bytes for a detached query before the loader
     * opens this file. Subject to the same digest, CMS and usage checks. */
    CI_BYTES reference_image;
    UCHAR signing_level; /* from the effective policy */
    LONG64 valid_from, valid_until; /* zero upper bound for a policy without an expiry */
    CI_DRIVER_RULE signer;
} CI_DRIVER_AUTHORIZATION;

typedef struct {
    ULONG64 generation;
    ULONG rule_index, cache_slot;
    LONG64 checked, until;
    UCHAR signing_level;
    CI_PE_DIGEST digest;
} CI_IMAGE_LEASE;

/* Kernel-private effective policy. Every referenced byte must stay immutable
 * until a replacement call returns. Replacing even identical rules invalidates
 * every in-flight lease. There is no syscall, registry or driver export. */
void SepInitializeImageTrust(void);
void SepReplaceImagePolicy(const CI_DRIVER_AUTHORIZATION *rules, ULONG count);
NTSTATUS SepReadRomDriver(PFILE_OBJECT file, BOOLEAN boot_companion, PUCHAR *bytes, PULONG size);
NTSTATUS SepReadAuthorizedDriver(PFILE_OBJECT file, PUCHAR *bytes, PULONG size,
                                 PULONG volume, PULONG64 file_id, CI_IMAGE_LEASE *lease);
NTSTATUS SepQueryDriverSigningLease(PFILE_OBJECT file, BOOLEAN cached_only, CI_IMAGE_LEASE *lease);
BOOLEAN SepBeginImagePublication(const CI_IMAGE_LEASE *lease);
void SepEndImagePublication(void);
#endif
