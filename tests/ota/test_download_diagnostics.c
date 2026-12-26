#include "../../ota/download_probe.h"
#include "../../ota/remote_update.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static ota_write_status_t begin_status;

ota_write_status_t ota_remote_begin_signed(const uint8_t *manifest, size_t length, uint32_t crc,
                                           uint32_t *size)
{
    assert(length == OTA_SIGNED_MANIFEST_BYTES && manifest[0] == 0U && crc == 0x12345678U);
    if (begin_status == OTA_WRITE_OK) {
        *size = OTA_DOWNLOAD_BLOCK_BYTES;
    }
    return begin_status;
}

ota_write_status_t ota_remote_write(uint32_t offset, const uint8_t *block, size_t size)
{
    (void)offset;
    (void)block;
    (void)size;
    assert(!"Unexpected firmware data write");
    return OTA_WRITE_LAYOUT;
}

ota_write_status_t ota_remote_finish(void)
{
    assert(!"Unexpected firmware finish");
    return OTA_WRITE_LAYOUT;
}

static ota_download_t receive_manifest(const char *suffix, ota_write_status_t status)
{
    ota_download_t download;
    ota_download_init(&download, 0U);
    ota_download_requested(&download, 8000U);
    begin_status = status;
    char manifest[OTA_BASE64_BYTES(OTA_SIGNED_MANIFEST_BYTES) + 1U];
    memset(manifest, 'A', sizeof(manifest) - 1U);
    manifest[sizeof(manifest) - 1U] = '\0';
    char line[OTA_DOWNLOAD_LINE_BYTES + 1U];
    const int length = snprintf(line, sizeof(line), "OTA3 META 12345678 %s%s", manifest, suffix);
    assert(length > 0 && (size_t)length < sizeof(line));
    ota_download_receive(&download, (const uint8_t *)line, (size_t)length, 8001U);
    return download;
}

int main(void)
{
    ota_download_t legacy = receive_manifest("", OTA_WRITE_OK);
    assert(legacy.job_id[0] == '\0' && legacy.size == OTA_DOWNLOAD_BLOCK_BYTES);
    ota_download_t invalid = receive_manifest(" 000000000000abcd!", OTA_WRITE_OK);
    assert(invalid.job_id[0] == '\0' && invalid.size == 0U);
    const ota_write_status_t errors[] = {OTA_WRITE_AUTHORIZATION, OTA_WRITE_ERASE};
    for (size_t i = 0; i < sizeof(errors) / sizeof(errors[0]); ++i) {
        ota_download_t failed = receive_manifest(" 000000000000abcd", errors[i]);
        assert(failed.state == OTA_DOWNLOAD_FLASH_ERROR && failed.flash_status == errors[i]);
        assert(strcmp(failed.job_id, "000000000000abcd") == 0 && failed.size == 0U);
    }
    puts("OTA3 download diagnostics tests passed");
    return 0;
}
