if {$argc != 3} {
    error {Expected the template XPR, new project directory, and FINN partition root}
}
lassign $argv template project_dir partitions
set name [file tail $project_dir]
open_project -read_only $template
save_project_as -exclude_run_results $name $project_dir

# The template records only the fixed board IP catalog entries.
set repos [get_property ip_repo_paths [current_project]]
for {set index 0} {$index < 8} {incr index} {
    set partition [file join $partitions GenericPartition_$index]
    set stitched [glob -nocomplain -type d $partition/vivado_stitch_proj_*/ip]
    if {[llength $stitched] != 1} {
        error "Expected one stitched IP directory under $partition, got [llength $stitched]"
    }
    lappend repos [lindex $stitched 0]
    lappend repos {*}[glob -nocomplain -type d $partition/code_gen_ipgen_*_hls_*/*/sol1/impl/ip]
}
set_property ip_repo_paths [lsort -unique $repos] [current_project]
update_ip_catalog -rebuild -scan_changes

set design [get_files */top.bd]
open_bd_design $design
set finn_ips [get_ips -quiet {top_GenericPartition_*}]
if {[llength $finn_ips] != 8} { error {Expected eight FINN IP instances in the board design} }
if {[catch {upgrade_ip $finn_ips} message]} { puts "IP upgrade: $message" }
validate_bd_design -force
save_bd_design
generate_target all $design -force
report_ip_status -file ip_status.rpt
close_project
