#include <stdint.h>
#include "ciu32l030.h"

enum { OFF = 1, DIGITAL = 2, PWM = 3 };
enum { OK, INVALID, EXPIRED };
enum { NO_PIN = 0xffffffffu, VERIFIED = 0x56455231u, ID = 0x34414944u };
enum { WINDOW_MS = 500 };
#ifdef DIAGNOSTIC_SRAM
enum { CLOCK_HZ = 48000000, MAILBOX_VERSION = 2 };
#else
enum { CLOCK_HZ = 4000000, MAILBOX_VERSION = 1 };
#endif

struct mailbox {
    uint32_t id, version, heartbeat, sequence, acknowledgement;
    uint32_t command, pin, duty, verification, status, active_pin;
};

static volatile struct mailbox mailbox __attribute__((section(".mailbox"), used));

static GPIO_t *const ports[] = {GPIOA, GPIOB, GPIOF};
/* Only factory-characterized output modes. Keep ROM UART and BOOT0 reserved. */
static const uint16_t eligible[] = {0x97cf, 0x01f8, 0x0006};

static void set_mode(GPIO_t *port, uint32_t pin, uint32_t mode)
{
    uint32_t shift = pin * 2;
    port->MODE = (port->MODE & ~(3u << shift)) | (mode << shift);
}

static void stop_output(void)
{
    uint32_t selected = mailbox.active_pin;
    if (selected == NO_PIN)
        return;

    GPIO_t *port = ports[selected >> 4];
    uint32_t pin = selected & 15u;
    port->BR = 1u << pin;
    set_mode(port, pin, 1);
    if (selected < 4 && (RCC->APBEN2 & RCC_APBEN2_TIM1EN)) {
        TIM1->CCEN = 0;
        TIM1->CR1 = 0;
        TIM1->BDT = 0;
    }
    mailbox.active_pin = NO_PIN;
}

static uint32_t start_output(uint32_t command, uint32_t selected, uint32_t duty)
{
    uint32_t bank = selected >> 4;
    uint32_t pin = selected & 15u;
    uint32_t bit = 1u << pin;
    if (bank >= 3 || !(eligible[bank] & bit))
        return INVALID;
    if ((command == DIGITAL && duty != 100) ||
        (command == PWM && (selected >= 4 || duty == 0 || duty > 50)) ||
        (command != DIGITAL && command != PWM))
        return INVALID;

    GPIO_t *port = ports[bank];
    RCC->IOPEN |= 1u << (bank == 2 ? 5 : bank);
    (void)RCC->IOPEN;
    port->BR = bit;
    port->OTYPE &= ~bit;
    set_mode(port, pin, 1);
    if (command == PWM) {
        uint32_t channel = 3 - pin;
        RCC->APBEN2 |= RCC_APBEN2_TIM1EN;
        (void)RCC->APBEN2;
        TIM1->CCEN = 0;
        TIM1->CR1 = 0;
        TIM1->BDT = 0;
        TIM1->PSC = CLOCK_HZ / 1000000 - 1;
        TIM1->ARR = 99;
        TIM1->CCM1 = TIM_CCM1_OC1M_PWM1 | (TIM_CCM1_OC1M_PWM1 << 8);
        TIM1->CCM2 = TIM_CCM1_OC1M_PWM1 | (TIM_CCM1_OC1M_PWM1 << 8);
        TIM1->CC1 = channel == 0 ? duty : 0;
        TIM1->CC2 = channel == 1 ? duty : 0;
        TIM1->CC3 = channel == 2 ? duty : 0;
        TIM1->CC4 = channel == 3 ? duty : 0;
        TIM1->EVTG = TIM_EVTG_UG;
        uint32_t shift = pin * 4;
        port->AFL = (port->AFL & ~(15u << shift)) | (3u << shift);
        TIM1->CCEN = 1u << (channel * 4);
        TIM1->BDT = TIM_BDT_MOEN;
        set_mode(port, pin, 2);
        TIM1->CR1 = TIM_CR1_CEN;
    } else {
        port->BSR = bit;
    }
    mailbox.active_pin = selected;
    return OK;
}

__attribute__((noreturn)) static void fault(void)
{
#ifdef DIAGNOSTIC_SRAM
    if (mailbox.id == ID && mailbox.active_pin < 48)
        stop_output();
#else
    /* The independent watchdog resets to the hardware pin defaults. */
#endif
    for (;;) {}
}

extern const uintptr_t vectors[48];

__attribute__((noreturn)) void diagnostic_reset(void)
{
    __disable_irq();
#ifdef DIAGNOSTIC_SRAM
    SCB->VTOR = (uintptr_t)vectors;
#else
    SCB->VTOR = 0x08000000u;
#endif
    volatile uint32_t *words = (volatile uint32_t *)&mailbox;
    for (unsigned i = 0; i < sizeof(mailbox) / sizeof(*words); ++i)
        words[i] = 0;
    mailbox.active_pin = NO_PIN;
    mailbox.version = MAILBOX_VERSION;
    SysTick->LOAD = CLOCK_HZ / 1000 - 1;
    SysTick->VAL = 0;
    SysTick->CTRL = SysTick_CTRL_CLKSOURCE_Msk | SysTick_CTRL_ENABLE_Msk;

#ifndef DIAGNOSTIC_SRAM
    IWDG->CR = 0x5555;
    IWDG->CFG = IWDG_CFG_OVP_128;
    IWDG->CR = 0xaaaa;
    IWDG->CR = 0xcccc;
#endif
    mailbox.id = ID;

    uint32_t ticks = 0;
    uint32_t started = 0;
    for (;;) {
        if (SysTick->CTRL & SysTick_CTRL_COUNTFLAG_Msk) {
            mailbox.heartbeat = ++ticks;
            if (mailbox.active_pin != NO_PIN && ticks - started >= WINDOW_MS) {
                stop_output();
                mailbox.status = EXPIRED;
            }
#ifndef DIAGNOSTIC_SRAM
            IWDG->CR = 0xaaaa;
#endif
        }

        uint32_t sequence = mailbox.sequence;
        if (sequence == mailbox.acknowledgement)
            continue;

        uint32_t command = mailbox.command;
        uint32_t pin = mailbox.pin;
        uint32_t duty = mailbox.duty;
        uint32_t verification = mailbox.verification;
        stop_output();
        uint32_t status = INVALID;
        if (command == OFF)
            status = OK;
        else if (verification == VERIFIED)
            status = start_output(command, pin, duty);

        started = ticks;
        mailbox.status = status;
        __DMB();
        mailbox.acknowledgement = sequence;
    }
}

extern uint32_t __stack_top;
__attribute__((section(".vectors"), used))
const uintptr_t vectors[48] = {
    [0] = (uintptr_t)&__stack_top,
    [1] = (uintptr_t)diagnostic_reset,
    [2 ... 47] = (uintptr_t)fault,
};
