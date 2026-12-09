proc build_platform {xsa workspace} {
    file mkdir $workspace
    setws $workspace
    set name audit_zcu106
    platform create -name $name -hw $xsa -proc psu_cortexa53_0 -os standalone -arch 64-bit -fsbl-target psu_cortexa53_0 -out $workspace
    platform write
    platform generate -domains
    puts "AUDIT_FSBL_STAGE_COMPLETE $workspace"

    platform active $name
    domain active standalone_domain
    bsp reload
    bsp setlib -name lwip211 -ver 1.8
    bsp setlib -name xiltimer -ver 1.1
    bsp config no_sys_no_timers false
    bsp config tcp_snd_buf 65535
    bsp config tcp_wnd 65535
    bsp config memp_n_tcp_seg 512
    bsp write
    platform generate
    puts "AUDIT_FIRMWARE_PLATFORM_READY $workspace"
}
if {$argc != 2} {
    puts stderr {Expected staged XSA and new scratch workspace.}
    exit 2
}
if {[catch {build_platform {*}$argv} message options]} {
    puts stderr [dict get $options -errorinfo]
    exit 1
}
exit 0
