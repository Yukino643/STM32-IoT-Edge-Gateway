#include <stdint.h>
#include "flash_layout.h"
#include "stm32f407xx.h"

#if defined(GATEWAY_BOOT_TRIAL) || defined(GATEWAY_BOOT_AB)
#include "crc32.h"
#include "trial_state.h"
#if defined(GATEWAY_BOOT_AB)
#include "ab_state.h"
#elif defined(GATEWAY_BOOT_REMOTE_TRIAL)
#define TRIAL_BASE OTA_SLOT_B_BASE
#define FALLBACK_BASE OTA_SLOT_A_BASE
#define RECORD_BASE OTA_REMOTE_TRIAL_META_BASE
#else
#define TRIAL_BASE OTA_SLOT_A_BASE
#define FALLBACK_BASE OTA_SLOT_B_BASE
#define RECORD_BASE OTA_TRIAL_META_BASE
#endif
#endif

#define BOOT_MSP     OTA_APP_SRAM_END

static void boot_fault(void) __attribute__((noreturn));
void boot_reset(void) __attribute__((noreturn));

__attribute__((used, section("BOOT_VECTORS"), aligned(512)))
const uintptr_t boot_vectors[16] = {
    BOOT_MSP,
    (uintptr_t)boot_reset,
    (uintptr_t)boot_fault,
    (uintptr_t)boot_fault,
    (uintptr_t)boot_fault,
    (uintptr_t)boot_fault,
    (uintptr_t)boot_fault,
    0, 0, 0, 0,
    (uintptr_t)boot_fault,
    (uintptr_t)boot_fault,
    0,
    (uintptr_t)boot_fault,
    (uintptr_t)boot_fault,
};

static void boot_fault(void)
{
    __disable_irq();
    for (;;) {
        __WFI();
    }
}

/* r0 and r1 carry the application MSP and Thumb reset vector. */
__attribute__((naked, noreturn))
static void start_application(uint32_t stack, uint32_t reset)
{
    __asm volatile(
        "msr msp, r0\n"
        "cpsie i\n"
        "bx r1\n");
}

static int vectors_valid(uint32_t base, uint32_t size)
{
    const volatile uint32_t *vectors = (const volatile uint32_t *)base;
    const uint32_t stack = vectors[0];
    const uint32_t reset = vectors[1];
    const uint32_t entry = reset & ~1UL;

    return stack > OTA_APP_SRAM_BASE && stack <= OTA_APP_SRAM_END && (stack & 7UL) == 0UL &&
           (reset & 1UL) != 0UL && entry >= base + OTA_SLOT_VECTOR_BYTES && entry < base + size;
}

#if defined(GATEWAY_BOOT_TRIAL) || defined(GATEWAY_BOOT_AB)
static int record_attempt(volatile ota_trial_record_t *record)
{
    const uint32_t errors = FLASH_SR_OPERR | FLASH_SR_WRPERR | FLASH_SR_PGAERR |
                            FLASH_SR_PGPERR | FLASH_SR_PGSERR;
    if ((FLASH->SR & FLASH_SR_BSY) != 0U) {
        return 0;
    }
    if ((FLASH->CR & FLASH_CR_LOCK) != 0U) {
        FLASH->KEYR = 0x45670123UL;
        FLASH->KEYR = 0xCDEF89ABUL;
    }
    if ((FLASH->CR & FLASH_CR_LOCK) != 0U) {
        return 0;
    }
    FLASH->SR = errors | FLASH_SR_EOP;
    /* x8 parallelism programs only the attempt byte, keeping confirmation erased. */
    FLASH->CR = FLASH_CR_PG;
    record->attempt = OTA_TRIAL_ATTEMPTED;
    __DSB();
    while ((FLASH->SR & FLASH_SR_BSY) != 0U) {
    }
    const uint32_t status = FLASH->SR;
    FLASH->SR = errors | FLASH_SR_EOP;
    FLASH->CR = FLASH_CR_LOCK;
    return (status & errors) == 0U &&
           ota_trial_flags(record->attempt, record->confirmation, record->reserved) ==
               OTA_TRIAL_ACTIVE_OR_FAILED;
}

static void start_trial_watchdog(void)
{
    /* Clear sticky reset flags so bench diagnostics can attribute the next reset. */
    RCC->CSR |= RCC_CSR_RMVF;
    IWDG->KR = 0xCCCCU;
    IWDG->KR = 0x5555U;
    IWDG->PR = IWDG_PR_PR_2 | IWDG_PR_PR_1; /* LSI divided by 256. */
    IWDG->RLR = 1023U;
    while ((IWDG->SR & (IWDG_SR_PVU | IWDG_SR_RVU)) != 0U) {
        /* The watchdog returns to the confirmed slot if setup stalls. */
    }
    IWDG->KR = 0xAAAAU;
}

#ifdef GATEWAY_BOOT_AB
static int image_valid(uint32_t base, const volatile ota_ab_record_t *record)
{
    const uint32_t size = record->trial.image_size;
    return vectors_valid(base, size) &&
           ota_crc32(0U, (const uint8_t *)base, size) == record->trial.image_crc;
}

static uint32_t select_trial_slot(void)
{
    const uint32_t slots[] = {OTA_SLOT_A_BASE, OTA_SLOT_B_BASE};
    uint32_t confirmed = 0U, confirmed_version = 0U;
    for (unsigned i = 0U; i < 2U; ++i) {
        const uint32_t base = slots[i];
        const volatile ota_ab_record_t *record = (const volatile ota_ab_record_t *)ota_ab_meta_base(base);
        if (ota_ab_state(record) == OTA_TRIAL_ACCEPTED && record->version > confirmed_version &&
            image_valid(base, record)) {
            confirmed = base;
            confirmed_version = record->version;
        }
    }
    if (confirmed == 0U) {
        boot_fault();
    }
    const uint32_t target = ota_ab_other_slot(confirmed);
    volatile ota_ab_record_t *candidate = (volatile ota_ab_record_t *)ota_ab_meta_base(target);
    if (ota_ab_state(candidate) == OTA_TRIAL_PENDING && candidate->version > confirmed_version &&
        image_valid(target, candidate) && (FLASH->OPTCR & FLASH_OPTCR_WDG_SW) != 0U &&
        record_attempt(&candidate->trial)) {
        start_trial_watchdog();
        return target;
    }
    return confirmed;
}
#else
static uint32_t select_trial_slot(void)
{
    volatile ota_trial_record_t *const record = (volatile ota_trial_record_t *)RECORD_BASE;
    const ota_trial_state_t state = ota_trial_state(record);
    if (state != OTA_TRIAL_PENDING && state != OTA_TRIAL_ACCEPTED) {
        return FALLBACK_BASE;
    }
    /* The bench bootloader only boots the exact candidate selected at build time. */
    const int candidate_valid = record->image_size == GATEWAY_TRIAL_IMAGE_SIZE &&
        record->image_crc == GATEWAY_TRIAL_IMAGE_CRC &&
        vectors_valid(TRIAL_BASE, GATEWAY_TRIAL_IMAGE_SIZE) &&
        ota_crc32(0U, (const uint8_t *)TRIAL_BASE, GATEWAY_TRIAL_IMAGE_SIZE) ==
            GATEWAY_TRIAL_IMAGE_CRC;
    const uint32_t selected = ota_trial_select(
        FALLBACK_BASE, TRIAL_BASE, state, candidate_valid, vectors_valid(FALLBACK_BASE, OTA_SLOT_BYTES));
    if (selected == TRIAL_BASE && state == OTA_TRIAL_PENDING) {
        if ((FLASH->OPTCR & FLASH_OPTCR_WDG_SW) == 0U || !record_attempt(record)) {
            return FALLBACK_BASE;
        }
        start_trial_watchdog();
    }
    return selected;
}
#endif
#elif defined(GATEWAY_BOOT_SLOT_B_TEST)
static uint32_t select_test_slot(void)
{
    if (!vectors_valid(OTA_SLOT_B_BASE, OTA_SLOT_BYTES)) {
        return OTA_SLOT_A_BASE;
    }
    return OTA_SLOT_B_BASE;
}
#endif

void boot_reset(void)
{
    /* The bootloader runs from hardware reset, before enabling any IRQ. */
    __disable_irq();
#if defined(GATEWAY_BOOT_TRIAL) || defined(GATEWAY_BOOT_AB)
    const uint32_t base = select_trial_slot();
#elif defined(GATEWAY_BOOT_SLOT_B_TEST)
    const uint32_t base = select_test_slot();
#else
    const uint32_t base = OTA_SLOT_A_BASE;
#endif
    const volatile uint32_t *vectors = (const volatile uint32_t *)base;
    const uint32_t stack = vectors[0];
    const uint32_t reset = vectors[1];
    if (!vectors_valid(base, OTA_SLOT_BYTES)) {
        boot_fault();
    }

    SCB->VTOR = base;
    __DSB();
    __ISB();
    start_application(stack, reset);
}
