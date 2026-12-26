#include "buzzer.h"

#define BUZZER_PIN GPIO_PIN_9
#define BUZZER_PWM_HZ 2700U
#define BUZZER_PWM_DUTY_PERCENT 15U

static buzzer_mode_t buzzer_mode;
static uint32_t pwm_on_ticks;

HAL_StatusTypeDef buzzer_init(buzzer_mode_t mode)
{
    if (mode != BUZZER_ACTIVE_GPIO && mode != BUZZER_PASSIVE_PWM) {
        return HAL_ERROR;
    }

    __HAL_RCC_GPIOC_CLK_ENABLE();
    HAL_GPIO_WritePin(GPIOC, BUZZER_PIN, GPIO_PIN_RESET);
    GPIO_InitTypeDef gpio = {
        .Pin = BUZZER_PIN,
        .Mode = GPIO_MODE_OUTPUT_PP,
        .Speed = GPIO_SPEED_FREQ_LOW,
    };

    if (mode == BUZZER_PASSIVE_PWM) {
        uint32_t timer_hz = HAL_RCC_GetPCLK1Freq();
        /* F407 APB1 timers run at twice PCLK1 when the bus is prescaled. */
        if ((RCC->CFGR & RCC_CFGR_PPRE1_2) != 0U) {
            timer_hz *= 2U;
        }
        const uint32_t period = (timer_hz + BUZZER_PWM_HZ / 2U) / BUZZER_PWM_HZ;
        pwm_on_ticks = period * BUZZER_PWM_DUTY_PERCENT / 100U;

        __HAL_RCC_TIM3_CLK_ENABLE();
        __HAL_RCC_TIM3_FORCE_RESET();
        __HAL_RCC_TIM3_RELEASE_RESET();
        TIM3->PSC = 0U;
        TIM3->ARR = period - 1U;
        TIM3->CCR4 = 0U;
        /* PWM mode 1, active high. Latch duty changes at the period boundary. */
        TIM3->CCMR2 = TIM_CCMR2_OC4M_2 | TIM_CCMR2_OC4M_1 | TIM_CCMR2_OC4PE;
        TIM3->EGR = TIM_EGR_UG;
        TIM3->CCER = TIM_CCER_CC4E;
        TIM3->CR1 = TIM_CR1_CEN;
        gpio.Mode = GPIO_MODE_AF_PP;
        gpio.Alternate = GPIO_AF2_TIM3;
    }

    HAL_GPIO_Init(GPIOC, &gpio);
    buzzer_mode = mode;
    return HAL_OK;
}

void buzzer_set(bool enabled)
{
    if (buzzer_mode == BUZZER_PASSIVE_PWM) {
        TIM3->CCR4 = enabled ? pwm_on_ticks : 0U;
    } else {
        HAL_GPIO_WritePin(GPIOC, BUZZER_PIN, enabled ? GPIO_PIN_SET : GPIO_PIN_RESET);
    }
}
