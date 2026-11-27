#
# This file was created by Xilinx Vitis tool.
#


#
# tools
#

RM = rm -f
RMDIR = rm -rf



#
# variables
#

SDCARD_GEN = sdcard_gen
GENERATE_BIF = ::scw::generate_bif

XPFM_PATH = C:/DEV/repos/LightM-UNet/deployment/FINN_interface/zcu106_s12/export/zcu106_s12/zcu106_s12.xpfm
SYS_CONFIG = zcu106_s12
DOMAINS = standalone_domain
BIF_PATH = C:/DEV/repos/LightM-UNet/deployment/FINN_interface/lwip_stream_system/Debug/system.bif

BITSTREAM_PATH = C:/DEV/repos/LightM-UNet/deployment/FINN_interface/lwip_stream/_ide/bitstream/s12_512_bilin_mixed68.bit
SD_FILES = --elf C:/DEV/repos/LightM-UNet/deployment/FINN_interface/lwip_stream/Debug/lwip_stream.elf,psu_cortexa53_0

#
# primary build targets
#

package:
	-@echo Generating bif file for the system project
	generate_system_bif.bat 53769 ${XPFM_PATH} ${DOMAINS} ${BIF_PATH}
	${SDCARD_GEN} --xpfm ${XPFM_PATH} --sys_config ${SYS_CONFIG} --bif ${BIF_PATH} --bitstream ${BITSTREAM_PATH} ${SD_FILES}

clean:
	$(RMDIR) ./_sds
	${RMDIR} package
	${RM} system.bif

.PHONY: all package clean

all: package


