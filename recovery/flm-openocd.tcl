# The generated request defines the verified FLM SRAM addresses.
proc flm_call {entry arg0 arg1 arg2} {
    global flm_trap flm_stack flm_static
    reg primask 1
    reg r0 $arg0
    reg r1 $arg1
    reg r2 $arg2
    reg r9 $flm_static
    reg sp $flm_stack
    reg lr [expr {$flm_trap | 1}]
    resume [expr {$entry & ~1}]
    wait_halt 4000
    set regs [get_reg {pc r0}]
    if {[dict get $regs pc] != $flm_trap} {
        error "FLM did not return to its SRAM breakpoint"
    }
    return [dict get $regs r0]
}

proc flm_ok {entry arg0 arg1 arg2} {
    set status [flm_call $entry $arg0 $arg1 $arg2]
    if {$status != 0} { error "FLM returned status $status from $entry" }
}

proc app_sector {address} {
    if {$address < 0x08000000 || $address > 0x0800fe00 || ($address & 0x1ff) != 0} {
        error "Address outside aligned application sectors"
    }
}

proc verify_configuration {} {
    verify_image expected-option-bytes.bin 0x1fff0000 bin
    verify_image expected-factory-calibration.bin 0x1fff0200 bin
}
init
if {[info exists rom_attach]} {
    if {[read_memory 0 32 2] ne [read_memory 0x1ffd0000 32 2]} {
        error "ROM vectors are not mapped at address zero"
    }
    halt 2000
    set saved_registers [get_reg {r0 r1 r2 r3 r4 r5 r6 r7 r8 r9 r10 r11 r12 msp psp lr pc xpsr primask control}]
    set entry [dict get $saved_registers pc]
    echo [format "Live ROM halt at PC %#x" $entry]
    if {!($entry >= 0x1ffd0000 && $entry < 0x1ffd0580) && !($entry < 0x580)} {
        resume
        error "CPU PC outside the factory ROM region"
    }
    set watchdog [read_memory 0x40003008 32 1]
    sleep 240
    wait_halt 500
    if {[dict get [get_reg {pc}] pc] != $entry || [read_memory 0x40003008 32 1] ne $watchdog} {
        error "ROM halt or watchdog stability check failed"
    }
    verify_image expected-prewrite.bin 0x08000000 bin
    verify_configuration
    dump_image saved-rom-sram.bin 0x20000000 0x1800
} else {
    phase3_reset_pin
    cortex_m vector_catch reset
    reset halt
    wait_halt 1000
    if {[dict get [get_reg {pc}] pc] != 0x080000d8 &&
        $operation eq "qualify"} { error "Factory reset entry not caught" }
    set entry [dict get [get_reg {pc}] pc]
    sleep 220
    wait_halt 500
    if {[dict get [get_reg {pc}] pc] != $entry} { error "Core escaped reset catch" }
}

load_image flm.bin $flm_trap bin
verify_image flm.bin $flm_trap bin
bp $flm_trap 2

if {$operation eq "qualify"} {
    set result [flm_call $flm_find 0x08000000 0 0]
    if {$result < $flm_trap || $result >= 0x20001800} {
        error "Read-only FLM descriptor lookup did not return an SRAM pointer"
    }
    echo [format "Read-only FLM descriptor: %#x" $result]
} elseif {$operation eq "program"} {
    if {![file exists ERASE_PROGRAM_AUTHORIZED]} { error "Missing explicit programming authorization" }
    set status [catch {
        foreach address $sectors {
            app_sector $address
            set filename [format "page-%08x.bin" $address]
            if {[file size $filename] != 512} { error "Page is not exactly 512 bytes" }
            load_image $filename $flm_buffer bin
            verify_image $filename $flm_buffer bin
            echo [format "Updating application sector %#x" $address]
            flm_ok $flm_init 0x08000000 4000000 1
            flm_ok $flm_erase $address 0 0
            flm_ok $flm_uninit 1 0 0
            flm_ok $flm_init 0x08000000 4000000 2
            flm_ok $flm_program $address 512 $flm_buffer
            flm_ok $flm_uninit 2 0 0
        }
    } detail]
    if {$status} {
        catch {flm_ok $flm_uninit 2 0 0} cleanup_detail
        error "Programming halted: $detail (cleanup: $cleanup_detail)"
    }
} else {
    error "Unknown FLM operation"
}
rbp $flm_trap
if {$operation eq "program"} {
    if {[file size expected-image.bin] != 65536} { error "Unexpected verification image size" }
    verify_image expected-image.bin 0x08000000 bin
}
if {[info exists rom_attach]} {
    verify_configuration
    dump_image readback.bin 0x08000000 0x10000
    dump_image option-bytes.bin 0x1fff0000 0x200
    dump_image factory-calibration.bin 0x1fff0200 0x80
    load_image saved-rom-sram.bin 0x20000000 bin
    verify_image saved-rom-sram.bin 0x20000000 bin
    set_reg $saved_registers
    resume
    poll
    targets
} elseif {$operation eq "qualify" || $operation eq "program"} {
    cortex_m vector_catch none
    reset run
    sleep 250
    poll
    targets
}
shutdown
