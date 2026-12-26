cd [file dirname [file normalize [info script]]]
foreach step {{dv.setup SEALION SL2-12E-8F256C} {design.analyze [glob rtl/*.v]} {design.rtlsyn} {sdc.read timing.sdc} {design.tdomap} {upc.read pins.upc} {design.pack} {design.place -effort high} {design.route -effort extra} {nl.report} {ta.report} {design.bitgen mrv308_ip.bit} {xist_bit2svf mrv308_ip.bit mrv308_ip_vendor.svf}} {
 puts "BUILD_STEP_BEGIN=$step"
 set code [catch {uplevel #0 $step} msg opts]
 puts "BUILD_STEP_RESULT=$code MESSAGE=$msg"
 if {$code} {puts "BUILD_FAILURE=$opts";exit}
}
puts "BUILD_ALL_STEPS_COMPLETED"
exit
