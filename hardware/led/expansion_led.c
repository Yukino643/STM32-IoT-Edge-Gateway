#include "expansion_led.h"
#include "main.h"

#define EXPANSION_LED_PINS (GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3)
#define LED_PWM_STEPS 256U
#define LED_PWM_HZ 400U

static volatile uint8_t brightness;

void expansion_led_init(void)
{
    __HAL_RCC_GPIOC_CLK_ENABLE();
    GPIOC->BSRR = EXPANSION_LED_PINS;

    GPIO_InitTypeDef gpio = {
        .Pin = EXPANSION_LED_PINS,
        .Mode = GPIO_MODE_OUTPUT_PP,
        .Speed = GPIO_SPEED_FREQ_LOW,
    };
    HAL_GPIO_Init(GPIOC, &gpio);

    uint32_t timer_hz = HAL_RCC_GetPCLK1Freq();
    if ((RCC->CFGR & RCC_CFGR_PPRE1_2) != 0U) {
        timer_hz *= 2U;
    }
    __HAL_RCC_TIM4_CLK_ENABLE();
    __HAL_RCC_TIM4_FORCE_RESET();
    __HAL_RCC_TIM4_RELEASE_RESET();
    TIM4->PSC = (timer_hz + LED_PWM_HZ * LED_PWM_STEPS / 2U) /
                (LED_PWM_HZ * LED_PWM_STEPS) - 1U;
    TIM4->ARR = LED_PWM_STEPS - 1U;
    TIM4->EGR = TIM_EGR_UG;
    TIM4->SR = 0U;
    HAL_NVIC_SetPriority(TIM4_IRQn, 7U, 0U);
    HAL_NVIC_EnableIRQ(TIM4_IRQn);
    TIM4->DIER = TIM_DIER_UIE | TIM_DIER_CC1IE;
    TIM4->CR1 = TIM_CR1_CEN;
}

void expansion_led_set_brightness(uint8_t level)
{
    brightness = level;
}

void TIM4_IRQHandler(void)
{
    const uint32_t pending = TIM4->SR & (TIM_SR_UIF | TIM_SR_CC1IF);
    TIM4->SR = ~pending;
    if ((pending & TIM_SR_UIF) != 0U) {
        const uint8_t level = brightness;
        TIM4->CCR1 = level == UINT8_MAX ? LED_PWM_STEPS : level;
    }
    /* The four active-low pins share one PWM edge and one atomic GPIO write. */
    GPIOC->BSRR = TIM4->CNT < TIM4->CCR1 ? EXPANSION_LED_PINS << 16U : EXPANSION_LED_PINS;
}
