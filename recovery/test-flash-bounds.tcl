# Exercise the same bounds procedure without sourcing executable target commands.
set input [open [file join [file dirname [info script]] flm-openocd.tcl]]
set source_code [read $input]
close $input
set end [string first "\ninit\n" $source_code]
if {$end < 0} { error "Cannot identify command boundary" }
eval [string range $source_code 0 $end]
for {set address 0x08000000} {$address < 0x08010000} {incr address 512} {
    app_sector $address
}
foreach address {0 0x07fffe00 0x08000001 0x0800fe01 0x08010000 0x1fff0000 0x1fff0200 0x20000000} {
    if {![catch {app_sector $address}]} { error "Accepted out-of-range or unaligned address $address" }
}
puts "All 128 application sectors accepted; unaligned and non-application addresses rejected"
