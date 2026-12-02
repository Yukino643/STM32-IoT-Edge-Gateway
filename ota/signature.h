#ifndef OTA_SIGNATURE_H
#define OTA_SIGNATURE_H

#include <stddef.h>
#include <stdint.h>

#define OTA_MANIFEST_BYTES 92U
#define OTA_PUBLIC_KEY_BYTES 32U
#define OTA_SIGNATURE_BYTES 64U
#define OTA_SIGNED_MANIFEST_BYTES (OTA_MANIFEST_BYTES + OTA_SIGNATURE_BYTES)
#define OTA_IMAGE_DIGEST_BYTES 64U

typedef enum {
    OTA_SIGNATURE_OK,
    OTA_SIGNATURE_METADATA,
    OTA_SIGNATURE_INVALID,
    OTA_SIGNATURE_DIGEST_MISMATCH,
    OTA_SIGNATURE_WRONG_SLOT,
    OTA_SIGNATURE_VERSION_REJECTED,
    OTA_SIGNATURE_BAD_VECTORS,
} ota_signature_status_t;

typedef struct {
    uint32_t target_base;
    uint32_t size;
    uint32_t version;
    uint8_t digest[OTA_IMAGE_DIGEST_BYTES];
} ota_signed_image_t;

/* Untrusted manifest followed by its signature. On failure, authorized is untouched.
 * The running slot and confirmed version must come from trusted local state. */
ota_signature_status_t ota_signature_authorize_update(
    const uint8_t *signed_manifest, size_t signed_manifest_size,
    const uint8_t public_key[OTA_PUBLIC_KEY_BYTES], uint32_t running_base,
    uint32_t confirmed_version, ota_signed_image_t *authorized);

/* Check the Flash readback digest and its reset vectors against the authorized slot. */
ota_signature_status_t ota_signature_check_image(
    const ota_signed_image_t *authorized, const uint8_t *image, size_t image_size);

ota_signature_status_t ota_signature_check(
    const uint8_t manifest[OTA_MANIFEST_BYTES],
    const uint8_t signature[OTA_SIGNATURE_BYTES],
    const uint8_t public_key[OTA_PUBLIC_KEY_BYTES],
    const uint8_t *image, size_t image_size, uint32_t target_base, uint32_t version);

#endif
