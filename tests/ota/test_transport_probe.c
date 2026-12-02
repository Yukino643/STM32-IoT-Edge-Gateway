#include "../../ota/transport_probe.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    const char *const frames[] = {
        "OTA1 0 000102030405060708090a0b0c0d0e0f eb9a5860",
        "OTA1 1 101112131415161718191a1b1c1d1e1f 56558ccc",
        "OTA1 2 202122232425262728292a2b2c2d2e2f 4b74f779",
    };
    ota_probe_t probe;
    const uint32_t start = UINT32_MAX - 10U;
    ota_probe_init(&probe, start);
    assert(ota_probe_next(&probe, start + 7999U) == OTA_PROBE_WAITING);
    assert(ota_probe_next(&probe, start + 8000U) == OTA_PROBE_REQUEST);
    assert(!ota_probe_receive(&probe, (const uint8_t *)frames[0], strlen(frames[0])));
    ota_probe_sent(&probe, start + 8000U);

    assert(!ota_probe_receive(&probe, (const uint8_t *)frames[1], strlen(frames[1])));
    assert(!ota_probe_receive(&probe, (const uint8_t *)frames[0], strlen(frames[0]) - 1U));
    char damaged[OTA_PROBE_LINE_BYTES + 1U];
    memcpy(damaged, frames[0], sizeof(damaged));
    damaged[8] = '2';
    assert(!ota_probe_receive(&probe, (const uint8_t *)damaged, strlen(damaged)));
    assert(probe.block == 0U && probe.image[1] == 0U);
    assert(ota_probe_next(&probe, start + 10999U) == OTA_PROBE_WAITING);
    assert(ota_probe_next(&probe, start + 11000U) == OTA_PROBE_REQUEST);

    for (unsigned index = 0; index < OTA_PROBE_BLOCK_COUNT; ++index) {
        ota_probe_sent(&probe, start + 11000U + index);
        assert(ota_probe_receive(&probe, (const uint8_t *)frames[index], strlen(frames[index])));
        assert(!ota_probe_receive(&probe, (const uint8_t *)frames[index], strlen(frames[index])));
    }
    assert(ota_probe_next(&probe, start + 30000U) == OTA_PROBE_WAITING);
    for (unsigned index = 0; index < sizeof(probe.image); ++index) {
        assert(probe.image[index] == index);
    }
    assert(ota_probe_crc32(probe.image, sizeof(probe.image)) == 0x05202171U);

    ota_probe_init(&probe, 0U);
    for (uint32_t now = 8000U; now < 26000U; now += 3000U) {
        assert(ota_probe_next(&probe, now) == OTA_PROBE_REQUEST);
        ota_probe_sent(&probe, now);
    }
    assert(ota_probe_next(&probe, 26000U) == OTA_PROBE_TIMEOUT);
    puts("OTA transport probe tests passed");
    return 0;
}
