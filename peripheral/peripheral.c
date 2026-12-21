#include <stddef.h>
#include <stdint.h>

#include "channels.h"
#include "ciu32l030.h"
#include "protocol.h"

#ifndef PERIPHERAL_ALLOW_UART
#define PERIPHERAL_ALLOW_UART 0
#endif

enum {
    PERIPHERAL_ID = 0x31544c50u,
    MAILBOX_VERSION = 3,
    FW_MAJOR = 0,
    FW_MINOR = 5,
    VERIFIED = 0x56455231u,
    CLOCK_HZ = 48000000,
    UART_BAUD = 115200,
    MAILBOX_TIMEOUT_MS = 500,
    UART_TIMEOUT_MS = 1500,
    UART_HANDOFF_MAX_MS = 5000,
    BOOT_SWD_WINDOW_MS = 2000,
    RX_BUFFER_SIZE = 512
};

enum mailbox_command {
    MAILBOX_ALL_OFF = 1,
    MAILBOX_SET_CHANNEL = 2,
    MAILBOX_START_UART = 3
};

enum mailbox_status {
    MAILBOX_OK = 0,
    MAILBOX_INVALID = 1,
    MAILBOX_EXPIRED = 2,
    MAILBOX_LOCKED = 3
};

struct mailbox {
    uint32_t id;
    uint32_t version;
    uint32_t heartbeat;
    uint32_t sequence;
    uint32_t acknowledgement;
    uint32_t command;
    uint32_t channel;
    uint32_t duty;
    uint32_t verification;
    uint32_t status;
    uint32_t active_mask;
};

struct runtime_state {
    volatile uint32_t milliseconds;
    volatile uint16_t rx_head;
    volatile uint16_t rx_tail;
    uint8_t uart_active;
    uint8_t uart_link;
    uint16_t frame_length;
    uint32_t last_mailbox_ms;
    uint32_t last_mailbox_command_ms;
    uint32_t last_uart_ms;
    uint32_t uart_frames;
    uint32_t uart_errors;
    uint32_t uart_overflows;
    uint8_t frame_buffer[PROTOCOL_MAX_FRAME];
    volatile uint8_t rx_buffer[RX_BUFFER_SIZE];
    uint32_t uart_handoff_ms;
};

static volatile struct mailbox mailbox
    __attribute__((section(".mailbox"), used));
static struct runtime_state runtime
    __attribute__((section(".state"), used));

static void systick_irq(void);
static void tim3_irq(void);
static void uart1_irq(void);
static void uart_stop_return_swd(uint32_t milliseconds);

static void channels_all_off_safe(void)
{
    channels_all_off();
}

__attribute__((noreturn)) static void fault(void)
{
    __disable_irq();
    channels_all_off_safe();
    for (;;) {
    }
}

extern const uintptr_t vectors[48];

static void systick_irq(void)
{
    runtime.milliseconds++;
}

static void tim3_irq(void)
{
    if (TIM3->SR & TIM_SR_UIF)
        TIM3->SR = 0;
    channels_tick();
}

static void uart1_irq(void)
{
    uint32_t isr = UART1->ISR;
    if (isr & UART_ISR_RXNE) {
        uint8_t byte = (uint8_t)UART1->RDR;
        uint16_t head = runtime.rx_head;
        uint16_t next = (uint16_t)((head + 1u) & (RX_BUFFER_SIZE - 1u));
        if (next != runtime.rx_tail) {
            runtime.rx_buffer[head] = byte;
            runtime.rx_head = next;
        } else {
            runtime.uart_overflows++;
        }
    }
    if (isr & (UART_ISR_FE | UART_ISR_ORE | UART_ISR_NOISE | UART_ISR_PE)) {
        UART1->ICR = UART_ICR_FECF | UART_ICR_ORECF |
                     UART_ICR_NOISECF | UART_ICR_PECF;
        runtime.uart_errors++;
    }
}

static int uart_pop(uint8_t *value)
{
    uint16_t tail = runtime.rx_tail;
    if (tail == runtime.rx_head)
        return 0;
    *value = runtime.rx_buffer[tail];
    runtime.rx_tail = (uint16_t)((tail + 1u) & (RX_BUFFER_SIZE - 1u));
    return 1;
}

static void drop_first_frame_byte(void)
{
    for (uint16_t i = 1; i < runtime.frame_length; ++i)
        runtime.frame_buffer[i - 1] = runtime.frame_buffer[i];
    runtime.frame_length--;
}

static int uart_take_frame(struct protocol_frame *frame)
{
    for (;;) {
        int result = protocol_parse(runtime.frame_buffer,
                                    runtime.frame_length, frame);
        if (result > 0) {
            runtime.frame_length = 0;
            return 1;
        }
        if (result < 0) {
            runtime.uart_errors++;
            drop_first_frame_byte();
            continue;
        }
        uint8_t byte;
        if (!uart_pop(&byte))
            return 0;
        if (runtime.frame_length >= PROTOCOL_MAX_FRAME) {
            runtime.frame_length = 0;
            runtime.uart_errors++;
            continue;
        }
        runtime.frame_buffer[runtime.frame_length++] = byte;
    }
}

static void uart_write(const uint8_t *data, size_t length)
{
    for (size_t i = 0; i < length; ++i) {
        uint32_t timeout = 200000u;
        while (!(UART1->ISR & UART_ISR_TXE)) {
            if (--timeout == 0)
                return;
        }
        UART1->TDR = data[i];
    }
    uint32_t timeout = 200000u;
    while (!(UART1->ISR & UART_ISR_TC)) {
        if (--timeout == 0)
            return;
    }
}

static void uart_respond(const struct protocol_frame *request, uint8_t status,
                         const uint8_t *data, uint8_t length)
{
    uint8_t payload[1 + PROTOCOL_STATE_MAX_SIZE];
    uint8_t frame[PROTOCOL_MAX_FRAME];
    if (length > PROTOCOL_STATE_MAX_SIZE)
        return;
    payload[0] = status;
    for (uint8_t i = 0; i < length; ++i)
        payload[1 + i] = data[i];
    size_t size = protocol_encode(frame, sizeof(frame),
                                  PROTOCOL_FRAME_RESPONSE,
                                  request->sequence, request->command,
                                  payload, (uint16_t)length + 1u);
    if (size != 0)
        uart_write(frame, size);
}

static void uart_handle_request(const struct protocol_frame *request,
                                uint32_t milliseconds)
{
    uint8_t data[PROTOCOL_STATE_MAX_SIZE];
    uint8_t result = PROTOCOL_STATUS_OK;

    runtime.last_uart_ms = milliseconds;
    runtime.uart_link = 1;

    switch (request->command) {
    case PROTOCOL_COMMAND_PING:
        if (request->payload_length != 0) {
            result = PROTOCOL_STATUS_INVALID_LENGTH;
            break;
        }
        protocol_write_u16(data, (uint16_t)milliseconds);
        protocol_write_u16(data + 2, (uint16_t)(milliseconds >> 16));
        uart_respond(request, PROTOCOL_STATUS_OK, data, 4);
        return;

    case PROTOCOL_COMMAND_GET_INFO:
        if (request->payload_length != 0) {
            result = PROTOCOL_STATUS_INVALID_LENGTH;
            break;
        }
        data[0] = PROTOCOL_VERSION;
        data[1] = FW_MAJOR;
        data[2] = FW_MINOR;
        data[3] = CHANNEL_COUNT;
        uint32_t available = channels_available_mask();
        protocol_write_u16(data + 4, (uint16_t)available);
        protocol_write_u16(data + 6, (uint16_t)(available >> 16));
        protocol_write_u16(data + 8, (uint16_t)milliseconds);
        protocol_write_u16(data + 10, (uint16_t)(milliseconds >> 16));
        uart_respond(request, PROTOCOL_STATUS_OK, data, 12);
        return;

    case PROTOCOL_COMMAND_GET_CAPS:
        if (request->payload_length != 0) {
            result = PROTOCOL_STATUS_INVALID_LENGTH;
            break;
        }
        channels_caps(data);
        uart_respond(request, PROTOCOL_STATUS_OK, data, PROTOCOL_CAPS_MAX_SIZE);
        return;

    case PROTOCOL_COMMAND_GET_STATE:
        if (request->payload_length != 0) {
            result = PROTOCOL_STATUS_INVALID_LENGTH;
            break;
        }
        channels_state(data);
        uart_respond(request, PROTOCOL_STATUS_OK, data, PROTOCOL_STATE_MAX_SIZE);
        return;

    case PROTOCOL_COMMAND_GET_AUDIO:
        if (request->payload_length != 0) {
            result = PROTOCOL_STATUS_INVALID_LENGTH;
            break;
        }
        channels_audio_state(data);
        uart_respond(request, PROTOCOL_STATUS_OK, data, 8);
        return;

    case PROTOCOL_COMMAND_SET_CHANNEL:
        if (request->payload_length != 3) {
            result = PROTOCOL_STATUS_INVALID_LENGTH;
            break;
        }
        result = channels_set(request->payload[0],
                              protocol_read_u16(request->payload + 1));
        break;

    case PROTOCOL_COMMAND_SET_CHANNELS:
        result = channels_set_many(request->payload,
                                   request->payload_length);
        break;

    case PROTOCOL_COMMAND_ALL_OFF:
        if (request->payload_length != 0) {
            result = PROTOCOL_STATUS_INVALID_LENGTH;
            break;
        }
        channels_all_off();
        result = PROTOCOL_STATUS_OK;
        break;

    case PROTOCOL_COMMAND_RETURN_SWD:
        if (request->payload_length != 0) {
            result = PROTOCOL_STATUS_INVALID_LENGTH;
            break;
        }
        result = PROTOCOL_STATUS_OK;
        break;

    default:
        result = PROTOCOL_STATUS_UNKNOWN_COMMAND;
        break;
    }

    uint8_t leave_uart = request->command == PROTOCOL_COMMAND_RETURN_SWD &&
                         result == PROTOCOL_STATUS_OK;
    uart_respond(request, result, NULL, 0);
    if (leave_uart)
        uart_stop_return_swd(milliseconds);
}

static void uart_stop_return_swd(uint32_t milliseconds)
{
    NVIC_DisableIRQ(UART1_IRQn);
    NVIC_ClearPendingIRQ(UART1_IRQn);
    UART1->CR1 = 0;
    UART1->ICR = UART_ICR_PECF | UART_ICR_FECF | UART_ICR_NOISECF |
                 UART_ICR_ORECF | UART_ICR_TCCF | UART_ICR_CTSCF |
                 UART_ICR_CMCF | UART_ICR_LPWKCF;

    GPIOA->AFH &= ~((0x0fu << 20) | (0x0fu << 24));
    uint32_t mode = GPIOA->MODE;
    mode &= ~(3u << 26);
    mode &= ~(3u << 28);
    mode |= (2u << 26) | (2u << 28);
    GPIOA->MODE = mode;
    GPIOA->OTYPE &= ~((1u << 13) | (1u << 14));
    GPIOA->PUPD = (GPIOA->PUPD & ~(3u << 26) & ~(3u << 28)) |
                  (1u << 26) | (2u << 28);

    runtime.uart_active = 0;
    runtime.uart_link = 0;
    runtime.rx_head = 0;
    runtime.rx_tail = 0;
    runtime.frame_length = 0;
    runtime.last_uart_ms = milliseconds;

    channels_all_off();
    mailbox.active_mask = 0;
    mailbox.status = MAILBOX_OK;
}

static void uart_service(uint32_t milliseconds)
{
    for (unsigned budget = 0; budget < 8 && runtime.uart_active; ++budget) {
        struct protocol_frame frame;
        if (!uart_take_frame(&frame))
            break;
        runtime.uart_frames++;
        if (frame.type == PROTOCOL_FRAME_REQUEST)
            uart_handle_request(&frame, milliseconds);
    }
}

static void uart_check_timeout(uint32_t milliseconds)
{
    if (!runtime.uart_active)
        return;
    if ((uint32_t)(milliseconds - runtime.last_uart_ms) < UART_TIMEOUT_MS)
        return;
    if (runtime.uart_link || channels_active_mask() != 0)
        channels_all_off();
    runtime.uart_link = 0;
}

static void uart_start(uint32_t milliseconds)
{
    RCC->APBEN2 |= RCC_APBEN2_UART1EN;
    (void)RCC->APBEN2;

    UART1->CR1 = 0;
    UART1->CR2 = 0;
    UART1->CR3 = 0;
    UART1->PRESC = 0;
    UART1->BRR = (CLOCK_HZ + UART_BAUD / 2u) / UART_BAUD;
    UART1->ICR = UART_ICR_PECF | UART_ICR_FECF | UART_ICR_NOISECF |
                 UART_ICR_ORECF | UART_ICR_TCCF | UART_ICR_CTSCF |
                 UART_ICR_CMCF | UART_ICR_LPWKCF;
    UART1->CR1 = UART_CR1_UE | UART_CR1_TE | UART_CR1_RE |
                 UART_CR1_RXNEIE;

    GPIOA->AFH = (GPIOA->AFH & ~(0x0fu << 20) & ~(0x0fu << 24)) |
                 (1u << 20) | (1u << 24);
    uint32_t mode = GPIOA->MODE;
    mode &= ~(3u << 26);
    mode &= ~(3u << 28);
    mode |= (2u << 26) | (2u << 28);
    GPIOA->MODE = mode;
    GPIOA->PUPD = (GPIOA->PUPD & ~(3u << 26) & ~(3u << 28)) |
                  (1u << 26);

    runtime.rx_head = 0;
    runtime.rx_tail = 0;
    runtime.frame_length = 0;
    runtime.uart_active = 1;
    runtime.uart_link = 0;
    runtime.last_uart_ms = milliseconds;
    NVIC_ClearPendingIRQ(UART1_IRQn);
    NVIC_EnableIRQ(UART1_IRQn);
}

static uint8_t mailbox_channel_status(uint8_t result)
{
    if (result == PROTOCOL_STATUS_OK)
        return MAILBOX_OK;
    if (result == PROTOCOL_STATUS_LOCKED)
        return MAILBOX_LOCKED;
    return MAILBOX_INVALID;
}

static void mailbox_handle(uint32_t milliseconds)
{
    uint32_t sequence = mailbox.sequence;
    if (runtime.uart_handoff_ms != 0) {
        if ((uint32_t)(milliseconds - runtime.last_mailbox_command_ms) >=
            runtime.uart_handoff_ms) {
            runtime.uart_handoff_ms = 0;
            uart_start(milliseconds);
        }
        return;
    }
    if (sequence == mailbox.acknowledgement)
        return;

    __DMB();
    uint32_t command = mailbox.command;
    uint32_t channel = mailbox.channel;
    uint32_t duty = mailbox.duty;
    uint32_t verification = mailbox.verification;

    channels_all_off();
    uint32_t status = MAILBOX_INVALID;
    if (verification == VERIFIED) {
        if (command == MAILBOX_ALL_OFF) {
            status = MAILBOX_OK;
        } else if (command == MAILBOX_SET_CHANNEL) {
            if (channel < CHANNEL_COUNT && duty <= CHANNEL_DUTY_MAX)
                status = mailbox_channel_status(
                    channels_set(channel, (uint16_t)duty));
        } else if (command == MAILBOX_START_UART) {
            if (!PERIPHERAL_ALLOW_UART) {
                status = MAILBOX_LOCKED;
            } else if (!runtime.uart_active && duty <= UART_HANDOFF_MAX_MS) {
                channels_all_off();
                mailbox.active_mask = 0;
                mailbox.status = MAILBOX_OK;
                __DMB();
                mailbox.acknowledgement = sequence;
                __DMB();
                runtime.last_mailbox_ms = milliseconds;
                runtime.last_mailbox_command_ms = milliseconds;
                // A delayed handoff lets the debug probe release SWCLK.
                runtime.uart_handoff_ms = duty;
                if (duty == 0)
                    uart_start(milliseconds);
                return;
            }
        }
    }

    runtime.last_mailbox_ms = milliseconds;
    runtime.last_mailbox_command_ms = milliseconds;
    mailbox.active_mask = status == MAILBOX_OK ?
        channels_active_mask() : 0;
    mailbox.status = status;
    __DMB();
    mailbox.acknowledgement = sequence;
}

static void mailbox_check_timeout(uint32_t milliseconds)
{
    if (channels_active_mask() == 0)
        return;
    if ((uint32_t)(milliseconds - runtime.last_mailbox_command_ms) <
        MAILBOX_TIMEOUT_MS)
        return;
    channels_all_off();
    mailbox.active_mask = 0;
    mailbox.status = MAILBOX_EXPIRED;
}

static void runtime_init(void)
{
    runtime.milliseconds = 0;
    runtime.rx_head = 0;
    runtime.rx_tail = 0;
    runtime.uart_active = 0;
    runtime.uart_link = 0;
    runtime.frame_length = 0;
    runtime.last_mailbox_ms = 0;
    runtime.last_mailbox_command_ms = 0;
    runtime.last_uart_ms = 0;
    runtime.uart_frames = 0;
    runtime.uart_errors = 0;
    runtime.uart_overflows = 0;
    runtime.uart_handoff_ms = 0;
}

static void mailbox_init(void)
{
    volatile uint32_t *words = (volatile uint32_t *)&mailbox;
    for (unsigned i = 0; i < sizeof(mailbox) / sizeof(*words); ++i)
        words[i] = 0;
    mailbox.version = MAILBOX_VERSION;
    mailbox.status = MAILBOX_OK;
    __DMB();
    mailbox.id = PERIPHERAL_ID;
}

#ifdef PERIPHERAL_PERSISTENT
static void clock_init(void)
{
    FLASH->ACR = (FLASH->ACR & ~FLASH_ACR_LATENCY) | FLASH_ACR_LATENCY_1CLK;
    while ((FLASH->ACR & FLASH_ACR_LATENCY) != FLASH_ACR_LATENCY_1CLK) {
    }
    RCC->CFG = (RCC->CFG & ~RCC_CFG_HPRE) | RCC_CFG_HPRE_128;
    RCC->CSR1 = (RCC->CSR1 & ~RCC_CSR1_RCHFREQ) |
                RCC_CSR1_RCHFREQ_RCH48 | RCC_CSR1_RCHON;
    while (!(RCC->CSR1 & RCC_CSR1_RCHRDY)) {
    }
    RCC->CFG &= ~(RCC_CFG_SYSW | RCC_CFG_HPRE | RCC_CFG_PPRE);
    while ((RCC->CFG & RCC_CFG_SYSWS) != RCC_CFG_SYSWS_RCH) {
    }
}

static void watchdog_enable(void)
{
    IWDG->CR = 0x5555;
    IWDG->CFG = IWDG_CFG_OVP_128;
    IWDG->CR = 0xaaaa;
    IWDG->CR = 0xcccc;
}
#endif

__attribute__((noreturn)) void peripheral_reset(void)
{
    __disable_irq();
#ifdef PERIPHERAL_LIVE_SRAM
    IWDG->CR = 0xaaaa;
#endif
#ifdef PERIPHERAL_PERSISTENT
    SCB->VTOR = (uintptr_t)vectors;
    clock_init();
#else
    SCB->VTOR = (uintptr_t)vectors;
#endif
    runtime_init();
    mailbox_init();
    channels_init();

    SysTick->LOAD = CLOCK_HZ / 1000u - 1u;
    SysTick->VAL = 0;
    SysTick->CTRL = SysTick_CTRL_CLKSOURCE_Msk |
                    SysTick_CTRL_TICKINT_Msk |
                    SysTick_CTRL_ENABLE_Msk;
    __enable_irq();

#ifdef PERIPHERAL_PERSISTENT
    uint32_t boot_start = runtime.milliseconds;
    while ((uint32_t)(runtime.milliseconds - boot_start) <
           BOOT_SWD_WINDOW_MS) {
        uint32_t milliseconds = runtime.milliseconds;
        mailbox.heartbeat = milliseconds;
        if (!runtime.uart_active) {
            mailbox_handle(milliseconds);
            mailbox_check_timeout(milliseconds);
        }
    }
    channels_all_off();
    if (!runtime.uart_active && PERIPHERAL_ALLOW_UART)
        uart_start(runtime.milliseconds);
    watchdog_enable();
#endif

    for (;;) {
        uint32_t milliseconds = runtime.milliseconds;
        mailbox.heartbeat = milliseconds;
        if (runtime.uart_active) {
            uart_service(milliseconds);
            uart_check_timeout(milliseconds);
        } else {
            mailbox_handle(milliseconds);
            mailbox_check_timeout(milliseconds);
        }
#if defined(PERIPHERAL_PERSISTENT) || defined(PERIPHERAL_LIVE_SRAM)
        IWDG->CR = 0xaaaa;
#endif
    }
}

extern uint32_t __stack_top;
__attribute__((section(".vectors"), used))
const uintptr_t vectors[48] = {
    [0] = (uintptr_t)&__stack_top,
    [1] = (uintptr_t)peripheral_reset,
    [2 ... 14] = (uintptr_t)fault,
    [15] = (uintptr_t)systick_irq,
    [16 ... 30] = (uintptr_t)fault,
    [31] = (uintptr_t)tim3_irq,
    [32 ... 40] = (uintptr_t)fault,
    [41] = (uintptr_t)uart1_irq,
    [42 ... 47] = (uintptr_t)fault,
};
