#include "key.h"

#define KEY_PORT GPIOA
#define KEY_PIN GPIO_PIN_15
#define KEY_DEBOUNCE_MS 20U

static bool initialized;
static bool stable_pressed;
static bool candidate_pressed;
static uint32_t candidate_since;

void key_init(void)
{
    GPIO_InitTypeDef gpio = {0};

    __HAL_RCC_GPIOA_CLK_ENABLE();
    gpio.Pin = KEY_PIN;
    gpio.Mode = GPIO_MODE_INPUT;
    gpio.Pull = GPIO_PULLUP;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(KEY_PORT, &gpio);

    /* The board switch connects PA15 to ground when pressed. */
    stable_pressed = HAL_GPIO_ReadPin(KEY_PORT, KEY_PIN) == GPIO_PIN_RESET;
    candidate_pressed = stable_pressed;
    candidate_since = HAL_GetTick();
    initialized = true;
}

key_event_t key_scan_event(void)
{
    if (!initialized) {
        return KEY_EVENT_NONE;
    }

    uint32_t now = HAL_GetTick();
    bool raw_pressed = HAL_GPIO_ReadPin(KEY_PORT, KEY_PIN) == GPIO_PIN_RESET;
    if (raw_pressed != candidate_pressed) {
        candidate_pressed = raw_pressed;
        candidate_since = now;
        return KEY_EVENT_NONE;
    }

    if (candidate_pressed != stable_pressed &&
        (uint32_t)(now - candidate_since) >= KEY_DEBOUNCE_MS) {
        stable_pressed = candidate_pressed;
        return stable_pressed ? KEY_EVENT_PRESSED : KEY_EVENT_RELEASED;
    }

    return KEY_EVENT_NONE;
}
