init
phase3_reset_pin
cortex_m vector_catch reset
reset halt
wait_halt 1000
set reset_pc [dict get [get_reg {pc}] pc]
echo "Factory reset PC: $reset_pc"
if {$reset_pc != 0x080000d8} { error "Core did not stop at factory reset entry" }
sleep 220
wait_halt 500
if {[dict get [get_reg {pc}] pc] != $reset_pc} { error "Core escaped reset catch" }
load_image recovery/sram-test.bin 0x20000000 bin
verify_image recovery/sram-test.bin 0x20000000 bin
mww 0x20000024 0
reg primask 1
reg pc 0x20000000
for {set index 0} {$index < 7} {incr index} { step }
set test_pc [dict get [get_reg {pc}] pc]
set sentinel [lindex [read_memory 0x20000024 32 1] 0]
echo [format "SRAM test PC: %#x; result: %#x" $test_pc $sentinel]
if {$test_pc != 0x2000000e || $sentinel != 0x51435150} { error "SRAM test failed" }
cortex_m vector_catch none
reset run
sleep 250
poll
targets
shutdown
