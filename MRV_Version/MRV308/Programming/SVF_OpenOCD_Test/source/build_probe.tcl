cd E:/workspace/hqfpga_probe
dv.setup SEALION SL2-12E-8F256C
design.analyze probe.v
design.rtlsyn
design.tdomap
design.pack
design.place
design.route
nl.report
design.bitgen probe.bit
xist_bit2svf probe.bit probe_vendor.svf
exit
