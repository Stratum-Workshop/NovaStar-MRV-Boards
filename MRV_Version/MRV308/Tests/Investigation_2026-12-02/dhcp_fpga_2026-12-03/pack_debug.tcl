cd [file dirname [file normalize [info script]]]
foreach step {{dv.setup SEALION SL2-12E-8F256C} {design.analyze [glob rtl/*.v]} {design.rtlsyn} {sdc.read timing.sdc} {design.tdomap} {upc.read pins.upc} {design.pack}} {
 puts "DEBUG_BEGIN=$step"
 set code [catch {uplevel #0 $step} msg opts]
 puts "DEBUG_RESULT=$code MESSAGE=$msg"
 if {$code} {puts "DEBUG_OPTIONS=$opts";break}
}
exit
