#!/usr/bin/env python3
import argparse
import subprocess
from pathlib import Path
from struct import pack, unpack

from unicorn import (Uc, UC_ARCH_ARM, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE,
                     UC_MODE_MCLASS, UC_MODE_THUMB, UC_PROT_ALL)
from unicorn.arm_const import (UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_SP)

FLASH = 0x08000000
FLASH_SIZE = 0x10000
SRAM = 0x20000000
SRAM_SIZE = 0x2000
APB = 0x40000000
APB_SIZE = 0x30000
GPIO = 0x50000000
GPIO_SIZE = 0x2000
SYSTEM = 0xe0000000
SYSTEM_SIZE = 0x20000

TIM1 = 0x40012c00
TIM3 = 0x40000400
RCC = 0x40021000
UART1 = 0x40013800
GPIOA = 0x50000000
GPIOB = 0x50000400
GPIOF = 0x50001400

PERIPHERAL_ID = 0x31544c50
MAILBOX_VERSION = 3
VERIFIED = 0x56455231
MAILBOX_ALL_OFF = 1
MAILBOX_SET_CHANNEL = 2
MAILBOX_START_UART = 3
MAILBOX_OK = 0
MAILBOX_INVALID = 1
MAILBOX_EXPIRED = 2
MAILBOX_LOCKED = 3

UART_ISR_TXE = 0x80
UART_ISR_TC = 0x40
UART_ISR_RXNE = 0x20
UART_ISR_FE = 0x02

RUNTIME_HEAD = 4
RUNTIME_TAIL = 6
RUNTIME_RX_BUFFER = 110
RUNTIME_RX_SIZE = 512
STATE_DUTY = 0
STATE_AVAILABLE = 44
STATE_PHASE = 60

SENTINEL = 0x20001700


def symbols(elf):
    output = subprocess.check_output(["arm-none-eabi-nm", "-n", str(elf)],
                                     text=True)
    result = {}
    for line in output.splitlines():
        fields = line.split()
        if len(fields) == 3:
            result[fields[2]] = int(fields[0], 16)
    return result


def crc16(data):
    crc = 0xffff
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xffff if crc & 0x8000 else (crc << 1) & 0xffff
    return crc


def encode(frame_type, sequence, command, payload=b""):
    header = bytes((0xa5, 0x5a, 1, frame_type, sequence, command,
                    len(payload) & 0xff, len(payload) >> 8))
    body = header + payload
    crc = crc16(body)
    return body + bytes((crc & 0xff, crc >> 8))


def take_frame(buffer):
    while len(buffer) >= 2 and buffer[:2] != b"\xa5\x5a":
        del buffer[0]
    if len(buffer) < 8:
        return None
    length = buffer[6] | (buffer[7] << 8)
    total = 10 + length
    if len(buffer) < total:
        return None
    raw = bytes(buffer[:total])
    del buffer[:total]
    assert crc16(raw[:8 + length]) == (raw[8 + length] | (raw[9 + length] << 8))
    assert raw[2] == 1
    return raw[3], raw[4], raw[5], raw[8:8 + length]


class Target:
    def __init__(self, elf, pf4_high=False, uart=False, persistent=False):
        self.elf = Path(elf)
        self.bin = self.elf.with_suffix(".bin")
        self.symbols = symbols(self.elf)
        self.image = self.bin.read_bytes()
        self.writes = []
        self.tx = bytearray()
        self.uart_pending = bytearray()
        self.uart_isr_extra = 0
        self.uart = uart
        self.cpu = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        for base, size in ((SRAM, SRAM_SIZE), (APB, APB_SIZE),
                           (GPIO, GPIO_SIZE), (SYSTEM, SYSTEM_SIZE)):
            self.cpu.mem_map(base, size, UC_PROT_ALL)
        if pf4_high:
            self.cpu.mem_write(GPIOF + 0x10, pack("<I", 1 << 4))
        if persistent:
            self.cpu.mem_map(FLASH, FLASH_SIZE, UC_PROT_ALL)
            self.write32(RCC, 0x500)  # RCH is enabled and ready after reset.
            self.cpu.mem_write(FLASH, self.image)
        else:
            self.cpu.mem_write(0x20000100, self.image)
        if uart:
            self.cpu.hook_add(UC_HOOK_MEM_READ, self.uart_read,
                              begin=UART1 + 0x1c, end=UART1 + 0x24)
        self.cpu.hook_add(UC_HOOK_MEM_WRITE, self.on_write,
                          begin=APB, end=GPIO + GPIO_SIZE - 1)
        stack, entry = unpack("<II", self.image[:8])
        self.cpu.reg_write(UC_ARM_REG_SP, stack)
        self.cpu.reg_write(UC_ARM_REG_PC, entry)
        self.run(1000)
        for _ in range(200):
            self.run(20000)
            if (self.read32(TIM3) & 1) and (self.read32(TIM1) & 1):
                self.run(20000)
                break
        else:
            raise AssertionError("firmware did not initialize")

    def run(self, count):
        pc = self.cpu.reg_read(UC_ARM_REG_PC)
        self.cpu.emu_start(pc | 1, 0, count=count)

    def uart_read(self, cpu, _access, addr, _size, _value, _user):
        if addr == UART1 + 0x1c:
            flags = UART_ISR_TXE | UART_ISR_TC | self.uart_isr_extra
            if self.uart_pending:
                flags |= UART_ISR_RXNE
            cpu.mem_write(addr, pack("<I", flags))
        elif addr == UART1 + 0x24:
            byte = self.uart_pending.pop(0) if self.uart_pending else 0
            cpu.mem_write(addr, pack("<I", byte))

    def on_write(self, _cpu, _access, addr, _size, value, _user):
        self.writes.append((addr, value))
        if self.uart and addr == UART1 + 0x28:
            self.tx.append(value & 0xff)

    def read32(self, addr):
        return unpack("<I", self.cpu.mem_read(addr, 4))[0]

    def write32(self, addr, value):
        self.cpu.mem_write(addr, pack("<I", value))

    def read16(self, addr):
        return unpack("<H", self.cpu.mem_read(addr, 2))[0]

    def write16(self, addr, value):
        self.cpu.mem_write(addr, pack("<H", value))

    @property
    def mailbox(self):
        return unpack("<11I", self.cpu.mem_read(self.symbols["mailbox"], 44))

    def command(self, sequence, command, channel=0, duty=0,
                verification=VERIFIED):
        base = self.symbols["mailbox"]
        self.cpu.mem_write(base + 20, pack("<4I", command, channel, duty,
                                          verification))
        self.write32(base + 12, sequence)
        for _ in range(100):
            self.run(2000)
            if self.mailbox[4] == sequence:
                return self.mailbox
        raise AssertionError("mailbox command was not acknowledged")

    def set_milliseconds(self, milliseconds):
        self.write32(self.symbols["runtime"], milliseconds)
        self.run(20000)

    def duty(self, channel):
        addr = self.symbols["state"] + STATE_DUTY + channel * 2
        return self.read16(addr)

    def available_mask(self):
        return self.read32(self.symbols["state"] + STATE_AVAILABLE)

    def inject_uart(self, data):
        runtime = self.symbols["runtime"]
        head = self.read16(runtime + RUNTIME_HEAD)
        tail = self.read16(runtime + RUNTIME_TAIL)
        for byte in data:
            next_head = (head + 1) & (RUNTIME_RX_SIZE - 1)
            assert next_head != tail, "emulated UART ring overflow"
            self.cpu.mem_write(runtime + RUNTIME_RX_BUFFER + head, bytes((byte,)))
            head = next_head
        self.write16(runtime + RUNTIME_HEAD, head)

    def uart_request(self, sequence, command, payload=b"", expect=True):
        self.inject_uart(encode(1, sequence, command, payload))
        self.run(100000)
        frame = take_frame(self.tx)
        if expect:
            assert frame is not None, f"no response to command {command}"
            frame_type, response_sequence, response_command, response_payload = frame
            assert frame_type == 2
            assert response_sequence == sequence
            assert response_command == command
            assert response_payload
            return response_payload
        assert frame is None
        return None

    def jump_no_return(self, address):
        self.write16(SENTINEL, 0xe7fe)
        self.cpu.reg_write(UC_ARM_REG_LR, SENTINEL | 1)
        self.cpu.emu_start(address | 1, 0, count=20000)


def expected_gpio_modes(pf4_available=True):
    a = 0
    for pin in (4, 5, 6, 7, 8, 9, 10, 12, 15):
        a |= 1 << (pin * 2)
    for pin in (0, 1, 2, 3):
        a |= 2 << (pin * 2)
    b = 0
    for pin in range(3, 9):
        b |= 1 << (pin * 2)
    f = (1 << (1 * 2)) | (1 << (2 * 2))
    if pf4_available:
        f |= 1 << (4 * 2)
    return a, b, f


def test_basic(elf):
    target = Target(elf)
    assert target.mailbox[:2] == (PERIPHERAL_ID, MAILBOX_VERSION)
    assert target.mailbox[9] == MAILBOX_OK
    assert target.mailbox[10] == 0
    assert target.read32(GPIOA) == expected_gpio_modes()[0]
    assert target.read32(GPIOB) == expected_gpio_modes()[1]
    assert target.read32(GPIOF) == expected_gpio_modes()[2]
    assert target.read32(GPIOA + 0x20) & 0xffff == 0x3333
    assert target.read32(GPIOA + 0x24) & 0x0ffffff == 0
    assert target.read32(TIM1 + 0x28) == 0
    assert target.read32(TIM1 + 0x2c) == 999
    assert target.read32(TIM1 + 0x20) == 0x1111
    assert target.read32(TIM1 + 0x44) == 0x8000
    assert target.read32(TIM1 + 0) & 1
    assert target.read32(TIM3 + 0x28) == 5
    assert target.read32(TIM3 + 0x2c) == 150
    assert target.read32(TIM3 + 0x0c) == 1
    assert target.read32(TIM3 + 0) & 1
    assert target.read32(UART1) == 0
    assert target.available_mask() == 0x3fffbf
    assert target.duty(6) == 1000
    assert any(addr == GPIOA + 0x18 and value & (1 << 8)
               for addr, value in target.writes)
    assert target.command(10, MAILBOX_SET_CHANNEL, 6, 0)[9] == MAILBOX_LOCKED

    status = target.command(1, MAILBOX_SET_CHANNEL, 0, 500, 0)
    assert status[9] == MAILBOX_INVALID and status[10] == 0
    assert target.read32(TIM1 + 0x40) == 0

    status = target.command(2, MAILBOX_SET_CHANNEL, 0, 500)
    assert status[9] == MAILBOX_OK and status[10] == 1
    assert target.read32(TIM1 + 0x40) == 500
    assert target.duty(0) == 500

    target.set_milliseconds(501)
    status = target.mailbox
    assert status[2] == 501
    assert status[9] == MAILBOX_EXPIRED and status[10] == 0
    assert target.read32(TIM1 + 0x40) == 0
    assert target.duty(0) == 0

    status = target.command(3, MAILBOX_ALL_OFF)
    assert status[9] == MAILBOX_OK and status[10] == 0

    status = target.command(4, MAILBOX_SET_CHANNEL, 19, 1000)
    assert status[9] == MAILBOX_OK and status[10] == 1 << 19
    assert target.duty(19) == 1000
    assert target.read32(GPIOF) & (3 << 8) == 1 << 8

    all_writes = []
    marker = len(target.writes)
    target.jump_no_return(target.symbols["tim3_irq"])
    assert target.read32(GPIOF + 0x18) & (1 << 4)
    assert any(addr == GPIOF + 0x18 and value & (1 << 4)
               for addr, value in target.writes[marker:])
    all_writes.extend(target.writes)

    target = Target(elf)
    assert target.command(5, MAILBOX_SET_CHANNEL, 4, 1000)[9] == MAILBOX_OK
    target.jump_no_return(target.symbols["channels_tick"])
    assert any(addr == GPIOA + 0x18 and value & (1 << 6)
               for addr, value in target.writes)
    all_writes.extend(target.writes)

    target = Target(elf)
    assert target.command(6, MAILBOX_SET_CHANNEL, 4, 0)[9] == MAILBOX_OK
    target.jump_no_return(target.symbols["channels_tick"])
    assert any(addr == GPIOA + 0x28 and value & (1 << 6)
               for addr, value in target.writes)
    all_writes.extend(target.writes)

    target = Target(elf)
    status = target.command(7, MAILBOX_SET_CHANNEL, 22, 100)
    assert status[9] == MAILBOX_INVALID and status[10] == 0
    status = target.command(8, MAILBOX_SET_CHANNEL, 1, 1001)
    assert status[9] == MAILBOX_INVALID and status[10] == 0

    status = target.command(9, MAILBOX_START_UART)
    assert status[9] == MAILBOX_LOCKED
    assert target.read32(UART1) == 0
    assert target.read32(GPIOA + 0x24) & 0x0ffffff == 0
    assert target.read32(GPIOA) & (0xf << 26) == 0
    all_writes.extend(target.writes)

    for addr, value in all_writes:
        if addr == GPIOA + 0x28:
            assert value & (1 << 8) == 0
        if addr in (GPIOA + 0x18, GPIOA + 0x28):
            assert value & ((1 << 11) | (1 << 13) | (1 << 14)) == 0
    print("SRAM image boot, mailbox, PWM, timeout, and pin safety passed")


def test_pf4_locked(elf):
    target = Target(elf, pf4_high=True)
    assert target.available_mask() == 0x37ffbf
    assert target.read32(GPIOF) == (1 << 2) | (1 << 4)
    assert target.read32(GPIOF + 0x0c) & (3 << 8) == 0
    status = target.command(1, MAILBOX_SET_CHANNEL, 19, 100)
    assert status[9] == MAILBOX_LOCKED and status[10] == 0
    assert target.duty(19) == 0
    target.jump_no_return(target.symbols["channels_tick"])
    for addr, value in target.writes:
        if addr in (GPIOF + 0x18, GPIOF + 0x28):
            assert value & (1 << 4) == 0
    print("PF4 strap lock behavior passed")


def test_uart(elf):
    fan_only = (0,) * 6 + (1000,) + (0,) * 15
    target = Target(elf, uart=True)
    status = target.command(1, MAILBOX_START_UART, duty=100)
    assert status[9] == MAILBOX_OK and status[10] == 0
    target.set_milliseconds(99)
    target.run(20000)
    assert target.read32(UART1) == 0
    target.set_milliseconds(100)
    target.run(20000)
    assert target.read32(UART1 + 0x0c) == 417
    assert target.read32(UART1) & 0x2d == 0x2d
    assert target.read32(GPIOA) & (0xf << 26) == (2 << 26) | (2 << 28)
    assert target.read32(GPIOA + 0x24) & 0x0ff00000 == 0x01100000
    assert target.read32(GPIOA + 0x0c) & (3 << 26) == 1 << 26
    assert target.read32(GPIOA + 0x0c) & (3 << 28) == 0

    payload = target.uart_request(0x11, 1)
    assert payload[0] == 0 and len(payload) == 5
    uptime = payload[1] | (payload[2] << 8) | (payload[3] << 16) | (payload[4] << 24)
    assert uptime == 100

    payload = target.uart_request(0x12, 2)
    assert payload[0] == 0 and len(payload) == 13
    assert payload[1:5] == bytes((1, 0, 4, 22))
    assert payload[5:9] == pack("<I", 0x3fffbf)
    assert payload[9:13] == pack("<I", 100)

    payload = target.uart_request(0x13, 3)
    assert payload[0] == 0 and len(payload) == 27
    assert payload[1:5] == pack("<I", 0x3fffbf)
    assert payload[5:] == bytes(
        (0x00, 0x01, 0x02, 0x03, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0c, 0x0f,
         0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x21, 0x22, 0x24, 0x04, 0x05))

    payload = target.uart_request(0x14, 4)
    assert payload[0] == 0 and len(payload) == 49
    assert payload[1:45] == pack("<22H", *fan_only)
    assert payload[45:49] == pack("<I", 0x3fffbf)

    assert target.uart_request(0x14, 5, bytes((6, 0, 0))) == b"\x05"
    assert target.uart_request(0x14, 6, pack("<IH", 1 << 6, 0)) == b"\x05"
    assert target.duty(6) == 1000

    payload = target.uart_request(0x15, 5, bytes((0,)) + pack("<H", 250))
    assert payload == b"\x00"
    assert target.read32(TIM1 + 0x40) == 250

    update = pack("<I", (1 << 4) | (1 << 11) | (1 << 19)) + \
        pack("<HHH", 500, 1000, 1)
    payload = target.uart_request(0x16, 6, update)
    assert payload == b"\x00"
    assert target.duty(4) == 500
    assert target.duty(11) == 1000
    assert target.duty(19) == 1

    for sequence, ch in ((0x25, 20), (0x26, 21)):
        assert target.uart_request(sequence, 5, pack("<BH", ch, 60)) == b"\x00"
        assert target.duty(ch) == 60
        assert target.uart_request(sequence, 5, pack("<BH", ch, 0)) == b"\x00"
        assert target.duty(ch) == 0
    payload = target.uart_request(0x17, 4)
    assert payload[0] == 0
    duties = unpack("<22H", payload[1:45])
    assert duties[0] == 250 and duties[4] == 500
    assert duties[11] == 1000 and duties[19] == 1

    payload = target.uart_request(0x18, 6, pack("<I", 1 << 19) + b"\x01\x00")
    assert payload == b"\x00"
    assert target.duty(19) == 1

    payload = target.uart_request(0x19, 6, pack("<I", 1 << 19) + pack("<H", 1001))
    assert payload == b"\x01"
    assert target.duty(19) == 1

    payload = target.uart_request(0x1a, 5,
                                  bytes((0,)) + pack("<H", 250) + b"\x00")
    assert payload == b"\x03"

    payload = target.uart_request(0x1b, 0x7f)
    assert payload == b"\x02"

    before = len(target.tx)
    corrupt = bytearray(encode(1, 0x1c, 1))
    corrupt[-1] ^= 0xff
    target.inject_uart(corrupt)
    target.run(100000)
    assert len(target.tx) == before

    payload = target.uart_request(0x1d, 7)
    assert payload == b"\x00"
    duties = unpack("<22H", target.cpu.mem_read(
        target.symbols["state"] + STATE_DUTY, 44))
    assert duties == fan_only

    emitter_channels = (16, 17, 18)
    emitter_mask = sum(1 << channel for channel in emitter_channels)
    update = pack("<I4H", emitter_mask | 1, 500, 100, 200, 300)
    assert target.uart_request(0x1e, 6, update) == b"\x00"
    assert target.duty(0) == 500
    assert [target.duty(ch) for ch in emitter_channels] == [100, 200, 300]
    emitter_pins = ((GPIOB, 8), (GPIOF, 1), (GPIOF, 2))
    high_steps = [0, 0, 0]
    context = target.cpu.context_save()
    for _ in range(50):
        start = len(target.writes)
        target.jump_no_return(target.symbols["channels_tick"])
        writes = target.writes[start:]
        for i, (bank, pin) in enumerate(emitter_pins):
            high_steps[i] += any(addr == bank + 0x18 and value & (1 << pin)
                                 for addr, value in writes)
    target.cpu.context_restore(context)
    assert high_steps == [5, 10, 15]
    target.set_milliseconds(1601)
    target.run(100000)
    assert target.duty(0) == 0
    assert [target.duty(ch) for ch in emitter_channels] == [0, 0, 0]
    start = len(target.writes)
    context = target.cpu.context_save()
    target.jump_no_return(target.symbols["channels_tick"])
    target.cpu.context_restore(context)
    writes = target.writes[start:]
    for bank, pin in emitter_pins:
        assert any(addr == bank + 0x28 and value & (1 << pin)
                   for addr, value in writes)
        assert not any(addr == bank + 0x18 and value & (1 << pin)
                       for addr, value in writes)
    assert target.read32(TIM1 + 0x40) == 0

    payload = target.uart_request(0x1f, 4)
    assert payload[0] == 0 and payload[1:45] == pack("<22H", *fan_only)

    payload = target.uart_request(0x20, 8, b"\x00")
    assert payload == b"\x03"
    assert target.read32(UART1) & 1

    target.uart_request(0x1e, 5, bytes((0,)) + pack("<H", 500))
    assert target.duty(0) == 500
    payload = target.uart_request(0x21, 8)
    assert payload == b"\x00"
    assert target.read32(UART1) == 0
    assert target.read32(GPIOA + 0x24) & ((0xf << 20) | (0xf << 24)) == 0
    assert target.read32(GPIOA) & (0xf << 26) == (2 << 26) | (2 << 28)
    assert target.read32(GPIOA + 4) & ((1 << 13) | (1 << 14)) == 0
    assert target.read32(GPIOA + 0x0c) & (0xf << 26) == (1 << 26) | (2 << 28)
    assert target.cpu.mem_read(target.symbols["runtime"] + 8, 1) == b"\x00"
    assert target.duty(0) == 0

    assert target.duty(6) == 1000
    target.set_milliseconds(2000)
    target.run(20000)
    assert target.mailbox[2] == 2000
    assert target.mailbox[9] == MAILBOX_OK and target.mailbox[10] == 0
    print("UART protocol, state, timeout, and SWD return behavior passed")


def test_uart_isr(elf):
    target = Target(elf, uart=True)
    assert target.command(1, MAILBOX_START_UART)[9] == MAILBOX_OK
    data = bytes((0xa5, 0x5a, 1, 2, 0x21, 1, 0, 0, 0, 0))
    for byte in data:
        target.uart_pending.append(byte)
        target.jump_no_return(target.symbols["uart1_irq"])
    runtime = target.symbols["runtime"]
    assert target.read16(runtime + RUNTIME_HEAD) == len(data)
    assert target.read16(runtime + RUNTIME_TAIL) == 0
    assert bytes(target.cpu.mem_read(
        runtime + RUNTIME_RX_BUFFER, len(data))) == data
    assert target.read32(runtime + 28) == 0

    target.uart_isr_extra = UART_ISR_FE
    target.jump_no_return(target.symbols["uart1_irq"])
    assert target.read32(runtime + 28) == 1
    assert any(addr == UART1 + 0x20 for addr, _ in target.writes)
    print("UART RX interrupt ring and error handling passed")


def test_flash_boot(elf):
    target = Target(elf, uart=True, persistent=True)
    assert target.read32(0xe000ed08) == FLASH
    assert target.read32(0x40022000) & 3 == 1
    assert target.read32(RCC) & 0x1c00 == 0x1400
    assert target.read32(RCC + 8) & 0x771b == 0
    assert target.read32(UART1) == 0
    assert target.duty(6) == 1000 and target.mailbox[10] == 0
    assert [target.duty(ch) for ch in (16, 17, 18)] == [0, 0, 0]
    target.set_milliseconds(1999)
    target.run(20000)
    assert target.read32(UART1) == 0
    target.set_milliseconds(2000)
    target.run(20000)
    assert target.read32(UART1) & 0x2d == 0x2d
    assert target.read32(UART1 + 0x0c) == 417
    assert (0x40003000, 0xcccc) in target.writes
    assert target.uart_request(1, 8) == b"\x00"
    assert target.read32(UART1) == 0 and target.duty(6) == 1000
    print("Flash reset, clock setup, SWD window, UART startup and watchdog passed")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("elf", type=Path)
    parser.add_argument("--uart-elf", type=Path)
    parser.add_argument("--flash-elf", type=Path)
    args = parser.parse_args()
    test_basic(args.elf)
    test_pf4_locked(args.elf)
    if args.uart_elf:
        test_uart(args.uart_elf)
        test_uart_isr(args.uart_elf)
    if args.flash_elf:
        test_flash_boot(args.flash_elf)


if __name__ == "__main__":
    main()
