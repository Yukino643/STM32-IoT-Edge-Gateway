#include "expansion_key.h"
#include "main.h"

#define EXPANSION_KEY_PINS (GPIO_PIN_3 | GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_6)
#define EXPANSION_KEY_COUNT 4U
#define EXPANSION_KEY_DEBOUNCE_MS 20U

static uint8_t stable;
static uint8_t candidate;
static uint32_t candidate_since[EXPANSION_KEY_COUNT];

static uint8_t read_pressed(void)
{
    return (uint8_t)((~GPIOE->IDR & EXPANSION_KEY_PINS) >> 3U);
}

void expansion_key_init(void)
{
    __HAL_RCC_GPIOE_CLK_ENABLE();
    GPIO_InitTypeDef gpio = {
        .Pin = EXPANSION_KEY_PINS,
        .Mode = GPIO_MODE_INPUT,
        .Pull = GPIO_PULLUP,
    };
    HAL_GPIO_Init(GPIOE, &gpio);
    /* Let the first scans debounce any low level while the capacitors charge. */
    stable = 0U;
    candidate = 0U;
}

expansion_key_events_t expansion_key_scan(void)
{
    expansion_key_events_t events = {0};
    const uint32_t now = HAL_GetTick();
    const uint8_t raw = read_pressed();
    for (unsigned int index = 0U; index < EXPANSION_KEY_COUNT; ++index) {
        const uint8_t bit = (uint8_t)(1U << index);
        if (((raw ^ candidate) & bit) != 0U) {
            candidate ^= bit;
            candidate_since[index] = now;
        } else if (((candidate ^ stable) & bit) != 0U &&
                   now - candidate_since[index] >= EXPANSION_KEY_DEBOUNCE_MS) {
            stable ^= bit;
            events.pressed |= stable & bit;
            events.released |= (uint8_t)(~stable) & bit;
        }
    }
    return events;
}
