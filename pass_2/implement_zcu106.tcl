# Vivado 2022.2 batch implementation for the Ours-S INT8 board shell.
if {$argc != 3} {
    error {Usage: implement_zcu106.tcl <project.xpr> <export-directory> <jobs>}
}
lassign $argv project out jobs
if {[file exists $out]} {
    error "Export directory already exists: $out"
}

open_project $project
if {[get_property PART [current_project]] ne "xczu7ev-ffvc1156-2-e"} {
    error {The project does not target the expected ZCU106 FPGA part.}
}
set impl [get_runs impl_1]
if {![string match {*write_bitstream Complete!*} [get_property STATUS $impl]]} {
    launch_runs $impl -to_step write_bitstream -jobs $jobs
    wait_on_run $impl
}
set status [get_property STATUS $impl]
if {![string match {*write_bitstream Complete!*} $status]} {
    error "Vivado did not finish writing the bitstream: $status"
}

open_run $impl
file mkdir $out
report_timing_summary -file [file join $out timing_summary.rpt]
report_utilization -file [file join $out utilization.rpt]
report_route_status -file [file join $out route_status.rpt]
foreach delay {max min} {
    set paths [get_timing_paths -delay_type $delay -max_paths 1]
    if {[llength $paths] != 1 || [get_property SLACK [lindex $paths 0]] < 0} {
        error "Check $delay delay timing in [file join $out timing_summary.rpt]"
    }
}
set bit [file join [get_property DIRECTORY $impl] top_wrapper.bit]
file copy $bit [file join $out design.bit]
write_hw_platform -fixed -include_bit -file [file join $out design.xsa]
close_project
