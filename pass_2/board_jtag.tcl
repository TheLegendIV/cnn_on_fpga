proc select_one {filter} {
    set matches [targets -target-properties -filter $filter]
    if {[llength $matches] != 1} {
        error "Expected one XSCT target for {$filter}, found [llength $matches]"
    }
    targets [dict get [lindex $matches 0] target_id]
}

proc run {server args} {
    connect -url $server
    if {[llength $args] == 0} {
        puts [jtag targets]
        puts [targets]
        puts BRINGUP_OK
        return
    }
    lassign $args serial bit xsa fsbl app
    foreach artifact [list $bit $xsa $fsbl $app] {
        if {![file isfile $artifact]} {
            error "Missing board artifact: $artifact"
        }
    }
    # Scope every target selection to the specified XCZU7 and cable.
    set filter [format {jtag_cable_serial == "%s" && jtag_device_name == "xczu7"} $serial]
    set physical "$filter && level == 0"
    set apu "$filter && name =~ \"APU*\""
    set a53 "$filter && name =~ \"*A53*#0\""
    select_one $apu
    rst -system
    after 3000
    select_one $physical
    fpga -file $bit

    select_one $apu
    loadhw -hw $xsa -mem-ranges [list {0x80000000 0xbfffffff} {0x400000000 0x5ffffffff} {0x1000000000 0x7fffffffff}] -regs
    configparams force-mem-access 1
    set code [catch {
        select_one $a53
        rst -processor
        dow $fsbl
        set breakpoint [bpadd -addr &XFsbl_Exit]
        set bootCode [catch {con -block -timeout 60} bootMessage bootOptions]
        bpremove $breakpoint
        if {$bootCode} { return -options $bootOptions $bootMessage }
        rst -processor
        dow $app
    } message options]
    configparams force-mem-access 0
    if {$code} { return -options $options $message }
    con
    puts BRINGUP_OK
}

if {$argc ni {1 6}} {
    puts stderr {Usage: board_jtag.tcl <server-url> [<cable-serial> <bit> <xsa> <fsbl> <app>]}
    exit 2
}
if {[catch {run {*}$argv} message options]} {
    puts stderr [dict get $options -errorinfo]
    exit 1
}
exit 0
