cd {E:/Projects/Tests/ControlBoardRemake/MRV308/MRV308_Rebuild/build/diagnostics/ebr_smoke}
if {[catch {dv.setup SEALION SL2-12E-8F256C} msg]} {puts "FAIL $msg";exit}
if {[catch {rtl.set -infer_rom off} msg]} {puts "FAIL $msg";exit}
if {[catch {design.analyze {mrv308_rebuild_top.v spi_regs_slave.v E:/Projects/Tests/ControlBoardRemake/MRV308/Investigation_2026-12-02/dhcp_fpga_2026-12-03/rtl/clock_pll.v}} msg]} {puts "FAIL $msg";exit}
if {[catch {design.rtlsyn -top mrv308_rebuild_top} msg]} {puts "FAIL $msg";exit}
if {[catch {sdc.read clock.sdc} msg]} {puts "FAIL $msg";exit}
if {[catch {design.tdomap} msg]} {puts "FAIL $msg";exit}
if {[catch {upc.read pins.upc} msg]} {puts "FAIL $msg";exit}
if {[catch {design.pack} msg]} {puts "FAIL $msg";exit}
if {[catch {design.place} msg]} {puts "FAIL $msg";exit}
if {[catch {design.route} msg]} {puts "FAIL $msg";exit}
if {[catch {nl.write smoke_netlist.v} msg]} {puts "FAIL $msg";exit}
if {[catch {design.bitgen mrv308_rebuild.bit} msg]} {puts "FAIL $msg";exit}
puts "SMOKE_BUILD_COMPLETE"
exit
