#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "flash_layout.h"
#include "signature.h"
#include "signature_fixture.h"
#include "vendor/monocypher/monocypher-ed25519.h"

static void write_le32(uint8_t *field, uint32_t value)
{
    for (size_t byte = 0U; byte < sizeof(value); ++byte) {
        field[byte] = (uint8_t)(value >> (8U * byte));
    }
}

static void check_update_authorization(uint8_t *image, size_t image_size)
{
    uint8_t wire[OTA_SIGNED_MANIFEST_BYTES];
    uint8_t wrong_key[OTA_PUBLIC_KEY_BYTES];
    ota_signed_image_t release = {0};
    const uint32_t version = OTA_FIXTURE_VERSION;
    const uint8_t *key = ota_fixture_public_key;

    memcpy(wire, ota_fixture_manifest, OTA_MANIFEST_BYTES);
    memcpy(wire + OTA_MANIFEST_BYTES, ota_fixture_signature, OTA_SIGNATURE_BYTES);
    memcpy(wrong_key, key, sizeof(wrong_key));
    wrong_key[0] ^= 1U;
    assert(ota_signature_authorize_update(wire, sizeof(wire) - 1U, key, OTA_SLOT_B_BASE,
                                          0U, &release) == OTA_SIGNATURE_METADATA);
    assert(ota_signature_authorize_update(wire, sizeof(wire), wrong_key, OTA_SLOT_B_BASE,
                                          0U, &release) == OTA_SIGNATURE_INVALID);
    assert(ota_signature_authorize_update(wire, sizeof(wire), key, OTA_SLOT_A_BASE,
                                          0U, &release) == OTA_SIGNATURE_WRONG_SLOT);
    assert(ota_signature_authorize_update(wire, sizeof(wire), key, OTA_SLOT_B_BASE,
                                          version, &release) == OTA_SIGNATURE_VERSION_REJECTED);
    assert(ota_signature_authorize_update(wire, sizeof(wire), key, OTA_SLOT_B_BASE,
                                          version + 1U, &release) == OTA_SIGNATURE_VERSION_REJECTED);
    assert(release.target_base == 0U && release.size == 0U && release.version == 0U);
    assert(ota_signature_authorize_update(wire, sizeof(wire), key, OTA_SLOT_B_BASE,
                                          version - 1U, &release) == OTA_SIGNATURE_OK);
    assert(release.target_base == OTA_SLOT_A_BASE && release.size == image_size && release.version == version);
    assert(ota_signature_check_image(&release, image, image_size) == OTA_SIGNATURE_OK);
    assert(ota_signature_check_image(&release, image, image_size - 1U) == OTA_SIGNATURE_METADATA);
    image[image_size - 1U] ^= 1U;
    assert(ota_signature_check_image(&release, image, image_size) == OTA_SIGNATURE_DIGEST_MISMATCH);
    image[image_size - 1U] ^= 1U;

    uint8_t test_seed[32] = {0};
    uint8_t test_secret[64];
    uint8_t test_public[OTA_PUBLIC_KEY_BYTES];
    crypto_ed25519_key_pair(test_secret, test_public, test_seed);
    write_le32(wire + 16U, OTA_SLOT_B_BASE);
    assert(ota_signature_authorize_update(wire, sizeof(wire), key, OTA_SLOT_A_BASE,
                                          0U, &release) == OTA_SIGNATURE_INVALID);
    crypto_ed25519_sign(wire + OTA_MANIFEST_BYTES, test_secret, wire, OTA_MANIFEST_BYTES);
    assert(ota_signature_authorize_update(wire, sizeof(wire), test_public, OTA_SLOT_A_BASE,
                                          0U, &release) == OTA_SIGNATURE_OK);
    assert(release.target_base == OTA_SLOT_B_BASE);
    assert(ota_signature_check_image(&release, image, image_size) == OTA_SIGNATURE_BAD_VECTORS);

    uint8_t b_image[OTA_SLOT_VECTOR_BYTES + 4U] = {0};
    write_le32(b_image, OTA_APP_SRAM_END);
    write_le32(b_image + 4U, OTA_SLOT_B_BASE + OTA_SLOT_VECTOR_BYTES + 1U);
    write_le32(wire + 20U, (uint32_t)sizeof(b_image));
    crypto_sha512(wire + 28U, b_image, sizeof(b_image));
    crypto_ed25519_sign(wire + OTA_MANIFEST_BYTES, test_secret, wire, OTA_MANIFEST_BYTES);
    assert(ota_signature_authorize_update(wire, sizeof(wire), test_public, OTA_SLOT_A_BASE,
                                          0U, &release) == OTA_SIGNATURE_OK);
    assert(ota_signature_check_image(&release, b_image, sizeof(b_image)) == OTA_SIGNATURE_OK);

    write_le32(wire + 20U, OTA_SLOT_VECTOR_BYTES);
    crypto_ed25519_sign(wire + OTA_MANIFEST_BYTES, test_secret, wire, OTA_MANIFEST_BYTES);
    assert(ota_signature_authorize_update(wire, sizeof(wire), test_public, OTA_SLOT_A_BASE,
                                          0U, &release) == OTA_SIGNATURE_METADATA);
}

int main(int argc, char **argv)
{
    static uint8_t image[OTA_FIXTURE_IMAGE_SIZE];
    uint8_t bad_signature[OTA_SIGNATURE_BYTES];
    uint8_t bad_manifest[OTA_MANIFEST_BYTES];
    assert(argc == 2);
    FILE *file = fopen(argv[1], "rb");
    assert(file != NULL);
    assert(fread(image, 1U, sizeof(image), file) == sizeof(image));
    assert(fgetc(file) == EOF && !ferror(file));
    assert(fclose(file) == 0);

    const uint8_t *key = ota_fixture_public_key;
    const uint8_t *manifest = ota_fixture_manifest;
    const uint8_t *signature = ota_fixture_signature;
    const uint32_t version = OTA_FIXTURE_VERSION;
    check_update_authorization(image, sizeof(image));
    assert(ota_signature_check(manifest, signature, key, image, sizeof(image),
                               OTA_SLOT_A_BASE, version) == OTA_SIGNATURE_OK);
    assert(ota_signature_check(manifest, signature, key, image, sizeof(image) - 1U,
                               OTA_SLOT_A_BASE, version) == OTA_SIGNATURE_METADATA);
    assert(ota_signature_check(manifest, signature, key, image, sizeof(image),
                               OTA_SLOT_B_BASE, version) == OTA_SIGNATURE_METADATA);
    assert(ota_signature_check(manifest, signature, key, image, sizeof(image),
                               OTA_SLOT_A_BASE, version + 1U) == OTA_SIGNATURE_METADATA);
    memcpy(bad_signature, signature, sizeof(bad_signature));
    bad_signature[32] ^= 1U;
    assert(ota_signature_check(manifest, bad_signature, key, image, sizeof(image),
                               OTA_SLOT_A_BASE, version) == OTA_SIGNATURE_INVALID);
    memcpy(bad_manifest, manifest, sizeof(bad_manifest));
    bad_manifest[sizeof(bad_manifest) - 1U] ^= 1U;
    assert(ota_signature_check(bad_manifest, signature, key, image, sizeof(image),
                               OTA_SLOT_A_BASE, version) == OTA_SIGNATURE_INVALID);
    image[sizeof(image) - 1U] ^= 1U;
    assert(ota_signature_check(manifest, signature, key, image, sizeof(image),
                               OTA_SLOT_A_BASE, version) == OTA_SIGNATURE_DIGEST_MISMATCH);
    puts("OTA signature and update authorization host checks passed.");
    return 0;
}
