# 
# Usage: To re-create this platform project launch xsct with below options.
# xsct C:\DEV\repos\LightM-UNet\deployment\FINN_interface\zcu106_s12\platform.tcl
# 
# OR launch xsct and run below command.
# source C:\DEV\repos\LightM-UNet\deployment\FINN_interface\zcu106_s12\platform.tcl
# 
# To create the platform in a different location, modify the -out option of "platform create" command.
# -out option specifies the output directory of the platform project.

platform create -name {zcu106_s12}\
-hw {C:\DEV\repos\LightM-UNet\deployment\top_wrapper.xsa}\
-proc {psu_cortexa53_0} -os {standalone} -arch {64-bit} -fsbl-target {psu_cortexa53_0} -out {C:/DEV/repos/LightM-UNet/deployment/FINN_interface}

platform write
platform generate -domains 
platform active {zcu106_s12}
bsp reload
bsp setlib -name lwip211 -ver 1.8
bsp removelib -name lwip211
bsp setlib -name lwip211 -ver 1.8
bsp setlib -name xiltimer -ver 1.1
bsp write
bsp reload
catch {bsp regenerate}
platform generate
platform clean
platform generate
bsp reload
bsp config tcp_snd_buf "8192"
bsp reload
bsp reload
bsp reload
bsp reload
platform generate
platform clean
platform clean
platform generate
platform active {zcu106_s12}
domain active {zynqmp_fsbl}
bsp reload
platform config -updatehw {C:/DEV/repos/LightM-UNet/deployment/top_wrapper.xsa}
platform generate
platform config -updatehw {C:/DEV/repos/LightM-UNet/deployment/top_wrapper_echo.xsa}
platform generate
platform clean
platform generate
platform config -updatehw {C:/DEV/repos/LightM-UNet/deployment/top_wrapper.xsa}
platform clean
platform generate
platform active {zcu106_s12}
platform config -updatehw {C:/DEV/repos/LightM-UNet/deployment/top_wrapper_ila.xsa}
platform generate -domains 
platform active {zcu106_s12}
platform config -updatehw {C:/DEV/repos/LightM-UNet/deployment/top_wrapper.xsa}
platform generate -domains 
platform active {zcu106_s12}
platform config -updatehw {C:/DEV/repos/LightM-UNet/deployment/top_wrapper.xsa}
platform generate
platform active {zcu106_s12}
platform config -updatehw {C:/DEV/repos/LightM-UNet/deployment/top_wrapper.xsa}
platform generate
platform active {zcu106_s12}
platform config -updatehw {C:/DEV/repos/LightM-UNet/deployment/top_wrapper_bilin.xsa}
platform generate
platform config -updatehw {C:/DEV/repos/LightM-UNet/deployment/top_wrapper_bilin.xsa}
platform generate -domains 
platform config -updatehw {C:/DEV/repos/LightM-UNet/deployment/top_wrapper_bilin.xsa}
platform generate -domains 
platform config -updatehw {C:/DEV/repos/LightM-UNet/deployment/top_wrapper_512.xsa}
platform generate
platform active {zcu106_s12}
platform config -updatehw {C:/DEV/repos/LightM-UNet/deployment/xsa/s12_512_bilin_mixed68.xsa}
platform generate
platform config -updatehw {C:/DEV/repos/LightM-UNet/deployment/xsa/s12_bilin_mixed_lat_mon.xsa}
platform generate -domains 
platform generate -domains standalone_domain 
platform clean
platform generate
platform config -updatehw {C:/DEV/repos/LightM-UNet/deployment/xsa/s12_512_bilin_mixe68_lat_mon_175mhz.xsa}
platform generate
platform clean
platform clean
platform generate
platform config -updatehw {C:/DEV/repos/LightM-UNet/deployment/xsa/s12_512_bilin_int8_v1.xsa}
platform generate
platform generate -domains 
platform active {zcu106_s12}
platform config -updatehw {C:/DEV/repos/LightM-UNet/deployment/xsa/s12_512_bilin_int8_v2.xsa}
platform generate -domains 
platform config -updatehw {C:/DEV/repos/LightM-UNet/deployment/xsa/s12_512_bilin_int8_v3.xsa}
platform generate -domains 
platform config -updatehw {C:/DEV/repos/LightM-UNet/deployment/xsa/s12_512_bilin_int8_v2.xsa}
platform generate
platform generate
platform generate -domains 
