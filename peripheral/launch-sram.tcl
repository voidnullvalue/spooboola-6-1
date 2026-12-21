# Run from the project root. The base configuration uses reset_config none.
init
proc fail_after_resume {message} {
    catch {resume}
    error $message
}
if {[read_memory 0 32 2] ne [read_memory 0x1ffd0000 32 2]} {
    error "Factory ROM alias is absent. Enter ROM boot before loading SRAM."
}
if {([lindex [read_memory 0x40021000 32 1] 0] & 0x1c00) != 0x1400 ||
    [lindex [read_memory 0x40021008 32 1] 0] != 0} {
    error "Unexpected ROM clock or prescalers"
}

halt 1500
set pc [dict get [get_reg {pc}] pc]
if {$pc >= 0x20000000 && $pc < 0x20001800} {
    set old [read_memory 0x20000000 32 11]
    set id [lindex $old 0]
    set version [lindex $old 1]
    set active [lindex $old 10]
    if {($id == 0x34414944 && $version == 2 && $active == 0xffffffff) ||
        ($id == 0x31544c50 && $version == 3 && $active == 0 &&
         [lindex [read_memory 0x40013800 32 1] 0] == 0)} {
        echo "Qualified existing SRAM image is all-off with SWD available"
    } else {
        fail_after_resume "Existing SRAM image must be qualified, all-off, and in SWD mode"
    }
} elseif {!($pc >= 0x1ffd0000 && $pc < 0x1ffd0580) && !($pc < 0x580)} {
    fail_after_resume "Halted PC is outside ROM or qualified SRAM diagnostic"
}

set watchdog [read_memory 0x40003008 32 1]
sleep 240
wait_halt 500
if {[dict get [get_reg {pc}] pc] != $pc || [read_memory 0x40003008 32 1] ne $watchdog} {
    fail_after_resume "ROM halt or watchdog stability check failed"
}

if {![info exists image]} {
    set image peripheral/peripheral-sram.bin
}
if {[file size $image] > 0x1300} {
    fail_after_resume "SRAM payload overlaps reserved stack"
}
load_image $image 0x20000100 bin
verify_image $image 0x20000100 bin
set vectors [read_memory 0x20000100 32 2]
set stack [lindex $vectors 0]
set entry [lindex $vectors 1]
if {$stack != 0x20001800 || ($entry & 1) == 0 ||
    $entry < 0x200001c0 || $entry >= 0x20001400} {
    fail_after_resume "Unexpected SRAM vectors"
}

for {set i 0} {$i < 11} {incr i} {
    mww [expr {0x20000000 + $i * 4}] 0
}
set_reg [list control 0 msp $stack xpsr 0x01000000 primask 1]
resume [expr {$entry & ~1}]
sleep 50
set first [read_memory 0x20000000 32 11]
sleep 80
set second [read_memory 0x20000000 32 11]
if {[lindex $second 0] != 0x31544c50 || [lindex $second 1] != 3 ||
    [lindex $second 2] == [lindex $first 2] ||
    [lindex $second 9] != 0 || [lindex $second 10] != 0 ||
    [lindex [read_memory 0x40013800 32 1] 0] != 0} {
    fail_after_resume "SRAM peripheral mailbox failed to start safely"
}
echo "SRAM peripheral started: $first -> $second"
shutdown
