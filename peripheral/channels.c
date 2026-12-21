#include "channels.h"

#include "protocol.h"
#include "ciu32l030.h"

struct channel_state {
    uint16_t duty[CHANNEL_COUNT];
    uint32_t available_mask;
    uint32_t software_mask[3];
    uint8_t phase;
    uint8_t initialized;
};

static struct channel_state state __attribute__((section(".state"), used));

/* PA11 is the factory sound-reactive input.  It is a digital threshold gate,
 * so capture density and edges at the existing TIM3 cadence rather than
 * claiming to have a raw audio stream. */
struct audio_gate_state {
    volatile uint32_t samples;
    volatile uint32_t high_samples;
    volatile uint32_t rising_edges;
    volatile uint8_t level;
};
static struct audio_gate_state audio_gate __attribute__((section(".state"), used));

enum { FAN_CHANNEL = 6, FAN_PIN = 8 };


static GPIO_t *const ports[3] = {GPIOA, GPIOB, GPIOF};
static const uint8_t channel_bank[CHANNEL_COUNT] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 2, 2, 2, 0, 0
};
static const uint8_t channel_pin[CHANNEL_COUNT] = {
    0, 1, 2, 3, 6, 7, 8, 9, 10, 12, 15, 3, 4, 5, 6, 7, 8, 1, 2, 4, 4, 5
};

static void set_mode(GPIO_t *port, uint32_t pin, uint32_t mode)
{
    uint32_t shift = pin * 2;
    port->MODE = (port->MODE & ~(3u << shift)) | (mode << shift);
}

static void set_pull(GPIO_t *port, uint32_t pin, uint32_t pull)
{
    uint32_t shift = pin * 2;
    port->PUPD = (port->PUPD & ~(3u << shift)) | (pull << shift);
}

static void pin_output_low(GPIO_t *port, uint32_t pin)
{
    uint32_t bit = 1u << pin;
    set_mode(port, pin, 0);
    port->BR = bit;
    port->OTYPE &= ~bit;
    set_pull(port, pin, 0);
    set_mode(port, pin, 1);
}

static void configure_software_outputs(void)
{
    for (uint32_t ch = 4; ch < CHANNEL_COUNT; ++ch) {
        uint32_t bank = channel_bank[ch];
        uint32_t pin = channel_pin[ch];
        if (ch == 19 || ch == FAN_CHANNEL)
            continue;
        pin_output_low(ports[bank], pin);
        state.software_mask[bank] |= 1u << pin;
    }
}

static void configure_pf4(void)
{
    set_mode(GPIOF, 4, 0);
    GPIOF->OTYPE &= ~(1u << 4);
    set_pull(GPIOF, 4, 2);
    for (volatile uint32_t i = 0; i < 48000; ++i) {
    }
    if ((GPIOF->IDR & (1u << 4)) == 0) {
        state.available_mask |= 1u << 19;
        pin_output_low(GPIOF, 4);
        state.software_mask[2] |= 1u << 4;
    } else {
        set_pull(GPIOF, 4, 0);
    }
}

static void configure_tim1(void)
{
    RCC->APBEN2 |= RCC_APBEN2_TIM1EN;
    (void)RCC->APBEN2;
    TIM1->CR1 = 0;
    TIM1->CCEN = 0;
    TIM1->BDT = 0;
    TIM1->PSC = 0;
    TIM1->ARR = 999;
    TIM1->CC1 = 0;
    TIM1->CC2 = 0;
    TIM1->CC3 = 0;
    TIM1->CC4 = 0;
    TIM1->CCM1 = TIM_CCM1_OC1M_PWM1 | TIM_CCM1_OC2M_PWM1;
    TIM1->CCM2 = TIM_CCM2_OC3M_PWM1 | TIM_CCM2_OC4M_PWM1;

    GPIOA->BR = 0x0fu;
    GPIOA->OTYPE &= ~0x0fu;
    GPIOA->PUPD &= ~0xffu;
    GPIOA->AFL = (GPIOA->AFL & ~0xffffu) | 0x3333u;
    GPIOA->MODE = (GPIOA->MODE & ~0xffu) | 0xaau;

    TIM1->EVTG = TIM_EVTG_UG;
    TIM1->CCEN = 0x1111u;
    TIM1->BDT = TIM_BDT_MOEN;
    TIM1->CR1 = TIM_CR1_CEN;
}

static void configure_tim3(void)
{
    RCC->APBEN1 |= RCC_APBEN1_TIM3EN;
    (void)RCC->APBEN1;
    TIM3->CR1 = 0;
    TIM3->PSC = 5;
    TIM3->ARR = 150;
    TIM3->EVTG = TIM_EVTG_UG;
    TIM3->SR = 0;
    TIM3->DIER = TIM_DIER_UIE;
    NVIC_ClearPendingIRQ(TIM3_IRQn);
    NVIC_EnableIRQ(TIM3_IRQn);
    TIM3->CR1 = TIM_CR1_CEN;
}

static void configure_audio_gate(void)
{
    /* The factory initializes PA11 as GPIO input with no internal pull. */
    set_mode(GPIOA, 11, 0);
    set_pull(GPIOA, 11, 0);
}

void channels_init(void)
{
    for (uint32_t ch = 0; ch < CHANNEL_COUNT; ++ch)
        state.duty[ch] = 0;
    state.phase = 0;
    state.initialized = 0;
    state.software_mask[0] = 0;
    state.software_mask[1] = 0;
    state.software_mask[2] = 0;
    state.available_mask = ((1u << CHANNEL_COUNT) - 1u) &
                           ~((1u << FAN_CHANNEL) | (1u << 19));
    audio_gate.samples = 0;
    audio_gate.high_samples = 0;
    audio_gate.rising_edges = 0;
    audio_gate.level = 0;

    RCC->IOPEN |= RCC_IOPEN_GPIOAEN | RCC_IOPEN_GPIOBEN | RCC_IOPEN_GPIOFEN;
    (void)RCC->IOPEN;

    // CH 7 (PA8) is the confirmed cooling fan. Preload the high latch
    // and keep it out of the software PWM and light control masks.
#ifndef PERIPHERAL_LIVE_SRAM
    set_mode(GPIOA, FAN_PIN, 0);
    GPIOA->BSR = 1u << FAN_PIN;
    GPIOA->OTYPE &= ~(1u << FAN_PIN);
    set_pull(GPIOA, FAN_PIN, 0);
    set_mode(GPIOA, FAN_PIN, 1);
#endif
    configure_audio_gate();
    configure_software_outputs();
    configure_pf4();
    configure_tim1();
    configure_tim3();
    state.initialized = 1;
    channels_all_off();
}

void channels_all_off(void)
{
    if (!state.initialized)
        return;
    for (uint32_t ch = 0; ch < CHANNEL_COUNT; ++ch)
        state.duty[ch] = 0;
    state.duty[FAN_CHANNEL] = CHANNEL_DUTY_MAX;
    TIM1->CC1 = 0;
    TIM1->CC2 = 0;
    TIM1->CC3 = 0;
    TIM1->CC4 = 0;
    GPIOA->BR = state.software_mask[0];
    GPIOB->BR = state.software_mask[1];
    GPIOF->BR = state.software_mask[2];
}

static void set_tim1_duty(uint32_t channel, uint16_t duty)
{
    switch (channel) {
    case 0:
        TIM1->CC4 = duty;
        break;
    case 1:
        TIM1->CC3 = duty;
        break;
    case 2:
        TIM1->CC2 = duty;
        break;
    default:
        TIM1->CC1 = duty;
        break;
    }
}

uint8_t channels_set(uint32_t channel, uint16_t duty)
{
    if (channel >= CHANNEL_COUNT || duty > CHANNEL_DUTY_MAX)
        return PROTOCOL_STATUS_INVALID;
    if (!(state.available_mask & (1u << channel)))
        return PROTOCOL_STATUS_LOCKED;
    state.duty[channel] = duty;
    if (channel < 4)
        set_tim1_duty(channel, duty);
    return PROTOCOL_STATUS_OK;
}

uint8_t channels_set_many(const uint8_t *payload, uint16_t length)
{
    if (length < 4)
        return PROTOCOL_STATUS_INVALID_LENGTH;
    uint32_t mask = (uint32_t)protocol_read_u16(payload) |
                    ((uint32_t)protocol_read_u16(payload + 2) << 16);
    if (mask & ~((1u << CHANNEL_COUNT) - 1u))
        return PROTOCOL_STATUS_INVALID;

    uint32_t selected = 0;
    for (uint32_t ch = 0; ch < CHANNEL_COUNT; ++ch)
        if (mask & (1u << ch))
            ++selected;
    if ((uint32_t)length != 4u + selected * 2u)
        return PROTOCOL_STATUS_INVALID_LENGTH;
    if (mask & ~state.available_mask)
        return PROTOCOL_STATUS_LOCKED;

    const uint8_t *duties = payload + 4;
    for (uint32_t ch = 0; ch < CHANNEL_COUNT; ++ch) {
        if (!(mask & (1u << ch)))
            continue;
        if (protocol_read_u16(duties) > CHANNEL_DUTY_MAX)
            return PROTOCOL_STATUS_INVALID;
        duties += 2;
    }

    duties = payload + 4;
    for (uint32_t ch = 0; ch < CHANNEL_COUNT; ++ch) {
        if (!(mask & (1u << ch)))
            continue;
        uint16_t duty = protocol_read_u16(duties);
        state.duty[ch] = duty;
        if (ch < 4)
            set_tim1_duty(ch, duty);
        duties += 2;
    }
    return PROTOCOL_STATUS_OK;
}

void channels_tick(void)
{
    if (!state.initialized)
        return;

    uint8_t previous = audio_gate.level;
    uint8_t level = (GPIOA->IDR & (1u << 11)) != 0;
    if (audio_gate.samples != UINT32_MAX)
        audio_gate.samples++;
    if (level && audio_gate.high_samples != UINT32_MAX)
        audio_gate.high_samples++;
    if (level && !previous && audio_gate.rising_edges != UINT32_MAX)
        audio_gate.rising_edges++;
    audio_gate.level = level;

    uint32_t high[3] = {0, 0, 0};
    for (uint32_t ch = 4; ch < CHANNEL_COUNT; ++ch) {
        if (!(state.available_mask & (1u << ch)))
            continue;
        uint32_t steps = ((uint32_t)state.duty[ch] + 10u) * 3277u >> 16;
        if (state.phase < steps)
            high[channel_bank[ch]] |= 1u << channel_pin[ch];
    }

    state.phase++;
    if (state.phase >= 50)
        state.phase = 0;
    GPIOA->BSR = high[0];
    GPIOA->BR = state.software_mask[0] & ~high[0];
    GPIOB->BSR = high[1];
    GPIOB->BR = state.software_mask[1] & ~high[1];
    GPIOF->BSR = high[2];
    GPIOF->BR = state.software_mask[2] & ~high[2];
}

uint32_t channels_available_mask(void)
{
    return state.available_mask;
}

uint32_t channels_active_mask(void)
{
    uint32_t active = 0;
    for (uint32_t ch = 0; ch < CHANNEL_COUNT; ++ch)
        if (state.duty[ch] != 0)
            active |= 1u << ch;
    return active & state.available_mask;
}

void channels_state(uint8_t *output)
{
    for (uint32_t ch = 0; ch < CHANNEL_COUNT; ++ch) {
        protocol_write_u16(output, state.duty[ch]);
        output += 2;
    }
    protocol_write_u16(output, (uint16_t)state.available_mask);
    protocol_write_u16(output + 2, (uint16_t)(state.available_mask >> 16));
}

void channels_caps(uint8_t *output)
{
    protocol_write_u16(output, (uint16_t)state.available_mask);
    protocol_write_u16(output + 2, (uint16_t)(state.available_mask >> 16));
    output += 4;
    for (uint32_t ch = 0; ch < CHANNEL_COUNT; ++ch)
        output[ch] = (uint8_t)((channel_bank[ch] << 4) | channel_pin[ch]);
}

void channels_audio_state(uint8_t *output)
{
    /* One counter edge may fall into the next window; avoiding an IRQ mask
     * preserves output-PWM cadence and is harmless at a 20 Hz telemetry rate. */
    uint32_t samples = audio_gate.samples;
    uint32_t high_samples = audio_gate.high_samples;
    uint32_t rising_edges = audio_gate.rising_edges;
    audio_gate.samples = 0;
    audio_gate.high_samples = 0;
    audio_gate.rising_edges = 0;
    output[0] = audio_gate.level;
    output[1] = 0;
    protocol_write_u16(output + 2, samples > UINT16_MAX ? UINT16_MAX : (uint16_t)samples);
    protocol_write_u16(output + 4, high_samples > UINT16_MAX ? UINT16_MAX : (uint16_t)high_samples);
    protocol_write_u16(output + 6, rising_edges > UINT16_MAX ? UINT16_MAX : (uint16_t)rising_edges);
}
