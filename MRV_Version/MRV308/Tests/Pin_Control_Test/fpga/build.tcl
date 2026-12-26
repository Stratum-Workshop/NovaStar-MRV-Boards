cd [file dirname [info script]]
source pinmap.tcl
foreach signal {HLAT5 HD3 HB3 HE3} {
    if {$gpio_ball($signal) eq ""} {
        error "PIN_MAP_REQUIRED: FPGA ball for $signal is unknown. Refusing automatic pin assignment."
    }
}
dv.setup SEALION SL2-12E-8F256C
design.analyze gpio_test.v
design.rtlsyn
design.tdomap
foreach signal {HLAT5 HD3 HB3 HE3} {
    phycst.pin.set $signal $gpio_ball($signal)
}
design.pack
design.place
design.route
nl.report -ratio -location
design.bitgen gpio_test.bit
xist_bit2svf gpio_test.bit gpio_test_vendor.svf
exit
