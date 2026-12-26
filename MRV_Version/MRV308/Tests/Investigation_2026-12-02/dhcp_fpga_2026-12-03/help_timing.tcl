foreach c {ta.report design.place design.route} {
 puts "COMMAND=$c"
 catch {help $c} r
 puts $r
}
exit
