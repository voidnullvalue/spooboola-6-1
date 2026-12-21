# Run from the project root. The base configuration uses reset_config none.
init
if {[read_memory 0 32 2] ne [read_memory 0x1ffd0000 32 2]} {
    error "Factory ROM alias is absent. Enter ROM boot before loading SRAM."
}
if {([lindex [read_memory 0x40021000 32 1] 0] & 0x1c00) != 0x1400 ||
    [lindex [read_memory 0x40021008 32 1] 0] != 0} {
    error "Unexpected ROM clock or prescalers"
}
halt 1500
set pc [dict get [get_reg {pc}] pc]
if {!($pc >= 0x1ffd0000 && $pc < 0x1ffd0580) && !($pc < 0x580)} {
    resume
    error "Halted PC is outside ROM"
}
set watchdog [read_memory 0x40003008 32 1]
sleep 240
wait_halt 500
if {[dict get [get_reg {pc}] pc] != $pc || [read_memory 0x40003008 32 1] ne $watchdog} {
    resume
    error "ROM halt or watchdog stability check failed"
}
set image diagnostic/diagnostic-sram.bin
if {[file size $image] > 0x1300} { error "SRAM payload overlaps reserved stack" }
load_image $image 0x20000100 bin
verify_image $image 0x20000100 bin
set vectors [read_memory 0x20000100 32 2]
set stack [lindex $vectors 0]
set entry [lindex $vectors 1]
if {$stack != 0x20001800 || ($entry & 1) == 0 || $entry < 0x200001c0 || $entry >= 0x20001400} {
    error "Unexpected SRAM vectors"
}
mww 0x20000000 0
set_reg [list control 0 msp $stack xpsr 0x01000000 primask 1]
resume [expr {$entry & ~1}]
sleep 50
set first [read_memory 0x20000000 32 11]
sleep 80
set second [read_memory 0x20000000 32 11]
if {[lindex $second 0] != 0x34414944 || [lindex $second 1] != 2 ||
    [lindex $second 2] == [lindex $first 2] || [lindex $second 10] != 0xffffffff} {
    error "SRAM mailbox failed to start safely"
}
echo "SRAM mailbox started: $first -> $second"
shutdown
