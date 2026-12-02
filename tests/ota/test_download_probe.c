#include "../../ota/download_probe.h"
#include "../../ota/transport_probe.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void receive(ota_download_t *download, const char *line)
{
    ota_download_receive(download, (const uint8_t *)line, strcspn(line, "\r\n"), 8000U);
}

static void receive_one_byte(ota_download_t *download)
{
    char frame[OTA_DOWNLOAD_LINE_BYTES + 1U];
    const char prefix[] = "OTA2 00000000 61";
    const uint32_t crc = ota_crc32_update(0U, (const uint8_t *)prefix, sizeof(prefix) - 1U);
    int length = snprintf(frame, sizeof(frame), "%s %08lx", prefix, (unsigned long)crc);
    assert(length > 0 && (size_t)length < sizeof(frame));
    receive(download, frame);
}

static void verify_parser(void)
{
    ota_download_t download;
    const uint32_t start = UINT32_MAX - 100U;
    ota_download_init(&download, start);
    assert(!ota_download_request_due(&download, start + 7999U));
    assert(ota_download_request_due(&download, start + 8000U));
    receive(&download, "OTA2 META 00000001 e8b7be43");
    assert(download.size == 0U);
    ota_download_requested(&download, start + 8000U);
    receive(&download, "OTA2 META 00060001 e8b7be43");
    assert(download.size == 0U);
    receive(&download, "OTA2 META 00000001 e8b7be43");
    assert(download.size == 1U && download.attempts == 0U);
    ota_download_requested(&download, start + 8001U);
    receive(&download, "OTA2 00000050 61 00000000");
    receive(&download, "OTA2 00000000 61 00000000");
    assert(download.received == 0U);
    assert(!ota_download_request_due(&download, start + 11000U));
    assert(ota_download_request_due(&download, start + 11001U));
    receive_one_byte(&download);
    receive_one_byte(&download);
    assert(download.state == OTA_DOWNLOAD_OK && download.received == 1U);

    ota_download_init(&download, 0U);
    for (uint32_t now = 8000U; now < 26000U; now += 3000U) {
        assert(ota_download_request_due(&download, now));
        ota_download_requested(&download, now);
    }
    assert(!ota_download_request_due(&download, 26000U));
    assert(download.state == OTA_DOWNLOAD_TIMEOUT);

    ota_download_init(&download, 0U);
    ota_download_requested(&download, 8000U);
    receive(&download, "OTA2 META 00000001 00000000");
    ota_download_requested(&download, 8001U);
    receive_one_byte(&download);
    assert(download.state == OTA_DOWNLOAD_BAD_CRC);

    ota_download_init(&download, 0U);
    ota_download_requested(&download, 8000U);
    receive(&download, "OTA2 OFF");
    assert(download.state == OTA_DOWNLOAD_UNAVAILABLE);
}

static void verify_stream(void)
{
    ota_download_t download;
    ota_download_init(&download, 0U);
    char frame[OTA_DOWNLOAD_LINE_BYTES + 3U];
    while (fgets(frame, sizeof(frame), stdin) != NULL) {
        assert(download.state == OTA_DOWNLOAD_ACTIVE);
        ota_download_requested(&download, 8000U);
        receive(&download, frame);
        assert(download.attempts == 0U);
    }
    assert(!ferror(stdin) && download.state == OTA_DOWNLOAD_OK);
    printf("%lu bytes CRC=%08lx\n", (unsigned long)download.received, (unsigned long)download.crc);
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--stream") == 0) {
        verify_stream();
    } else {
        verify_parser();
        puts("OTA download parser tests passed");
    }
    return 0;
}
