set renderer none
set sound_driver null
set throttle off
proc hx {a n} { set r {}; for {set i 0} {$i<$n} {incr i} { lappend r [format %02X [debug read memory [expr {$a+$i}]]] }; return $r }
proc dump {} {
  set f [open $::env(OUT) w]
  puts $f [hx 0xC000 32]
  puts $f "PC [format %04X [reg PC]]"
  close $f
}
after time 8 { dump; exit }
