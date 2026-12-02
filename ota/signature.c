#include "signature.h"

#include <stdbool.h>
#include <string.h>

#include "flash_layout.h"
#include "vendor/monocypher/monocypher-ed25519.h"

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool valid_slot(uint32_t base)
{
    return base == OTA_SLOT_A_BASE || base == OTA_SLOT_B_BASE;
}

static ota_signature_status_t read_signed_manifest(
    const uint8_t *manifest, const uint8_t *signature, const uint8_t *public_key,
    ota_signed_image_t *result)
{
    /* Wire format: 16-byte domain, three LE32 fields, then the 64-byte SHA-512. */
    static const uint8_t domain[16] = "F407GW-OTA-SIG1";
    if (manifest == NULL || signature == NULL || public_key == NULL ||
        memcmp(manifest, domain, sizeof(domain)) != 0) {
        return OTA_SIGNATURE_METADATA;
    }
    const uint32_t base = read_le32(manifest + 16U);
    const uint32_t size = read_le32(manifest + 20U);
    const uint32_t version = read_le32(manifest + 24U);
    if (!valid_slot(base) || size == 0U || size > OTA_SLOT_BYTES || version == 0U) {
        return OTA_SIGNATURE_METADATA;
    }
    if (crypto_ed25519_check(signature, public_key, manifest, OTA_MANIFEST_BYTES) != 0) {
        return OTA_SIGNATURE_INVALID;
    }
    result->target_base = base;
    result->size = size;
    result->version = version;
    memcpy(result->digest, manifest + 28U, sizeof(result->digest));
    return OTA_SIGNATURE_OK;
}

ota_signature_status_t ota_signature_authorize_update(
    const uint8_t *signed_manifest, size_t signed_manifest_size,
    const uint8_t public_key[OTA_PUBLIC_KEY_BYTES], uint32_t running_base,
    uint32_t confirmed_version, ota_signed_image_t *authorized)
{
    if (signed_manifest == NULL || signed_manifest_size != OTA_SIGNED_MANIFEST_BYTES ||
        !valid_slot(running_base) || authorized == NULL) {
        return OTA_SIGNATURE_METADATA;
    }
    ota_signed_image_t release;
    const ota_signature_status_t status = read_signed_manifest(
        signed_manifest, signed_manifest + OTA_MANIFEST_BYTES, public_key, &release);
    if (status != OTA_SIGNATURE_OK) {
        return status;
    }
    if (release.size <= OTA_SLOT_VECTOR_BYTES) {
        return OTA_SIGNATURE_METADATA;
    }
    if (release.target_base == running_base) {
        return OTA_SIGNATURE_WRONG_SLOT;
    }
    if (release.version <= confirmed_version) {
        return OTA_SIGNATURE_VERSION_REJECTED;
    }
    *authorized = release;
    return OTA_SIGNATURE_OK;
}

static ota_signature_status_t check_digest(
    const ota_signed_image_t *authorized, const uint8_t *image, size_t image_size)
{
    if (authorized == NULL || image == NULL || image_size == 0U || image_size > OTA_SLOT_BYTES ||
        image_size != authorized->size) {
        return OTA_SIGNATURE_METADATA;
    }
    uint8_t digest[OTA_IMAGE_DIGEST_BYTES];
    crypto_sha512(digest, image, image_size);
    return crypto_verify64(digest, authorized->digest) == 0 ?
           OTA_SIGNATURE_OK : OTA_SIGNATURE_DIGEST_MISMATCH;
}

ota_signature_status_t ota_signature_check_image(
    const ota_signed_image_t *authorized, const uint8_t *image, size_t image_size)
{
    if (authorized == NULL || !valid_slot(authorized->target_base) ||
        image_size <= OTA_SLOT_VECTOR_BYTES) {
        return OTA_SIGNATURE_METADATA;
    }
    const ota_signature_status_t status = check_digest(authorized, image, image_size);
    if (status != OTA_SIGNATURE_OK) {
        return status;
    }
    const uint32_t stack = read_le32(image);
    const uint32_t reset = read_le32(image + 4U);
    const uint32_t entry = reset & ~1UL;
    const uint32_t base = authorized->target_base;
    return stack > OTA_APP_SRAM_BASE && stack <= OTA_APP_SRAM_END && (stack & 7U) == 0U &&
           (reset & 1U) != 0U && entry >= base + OTA_SLOT_VECTOR_BYTES && entry < base + image_size ?
           OTA_SIGNATURE_OK : OTA_SIGNATURE_BAD_VECTORS;
}

ota_signature_status_t ota_signature_check(
    const uint8_t manifest[OTA_MANIFEST_BYTES],
    const uint8_t signature[OTA_SIGNATURE_BYTES],
    const uint8_t public_key[OTA_PUBLIC_KEY_BYTES],
    const uint8_t *image, size_t image_size, uint32_t target_base, uint32_t version)
{
    if (manifest == NULL || image == NULL || image_size == 0U || image_size > OTA_SLOT_BYTES ||
        read_le32(manifest + 16U) != target_base ||
        read_le32(manifest + 20U) != image_size ||
        read_le32(manifest + 24U) != version) {
        return OTA_SIGNATURE_METADATA;
    }
    ota_signed_image_t release;
    const ota_signature_status_t status = read_signed_manifest(manifest, signature, public_key, &release);
    return status == OTA_SIGNATURE_OK ? check_digest(&release, image, image_size) : status;
}
