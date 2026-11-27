lwIP Echo Server
----------------

The lwIP Echo server application starts an echo server at port 7. Any data sent to
this port is simply echoed back.

By default, the program assigns the following settings to the board:
IP Address: 192.168.1.10
Netmask   : 255.255.255.0
Gateway   : 192.168.1.1
MAC address:  00:0a:35:00:01:02
These settings can be changed in the file main.c.

The main echo server logic is present in the file echo.c.

platform.c implements certain processor and platform dependent functions.
The file platform_config.h is generated based on the hardware design. It makes two
assumptions: The timer has its interrupt line connected to the interrupt controller,
and all the ethernet peripherals (xps_ethernetlite or xps_ll_temac) accessible from 
the processor can be used with lwIP.

Running the Echo Server example
-------------------------------

To connect and test the echo server, download and run the program on the board, 
and then issue the following command from your host machine:

$ telnet 192.168.1.10 7
Trying 192.168.1.10...
Connected to 192.168.1.10.
Escape character is '^]'.
hello world
hello world
all messages will be echo'ed back
all messages will be echo'ed back
^]
telnet> quit
Connection closed. 
$


lwIPv6 Echo Server
----------------

The lwIPv6 Echo server application starts an echo server at port 7. Any data sent to
this port is simply echoed back.

By default, the program assigns the following settings to the board:
IPv6 address: FE80:0:0:0:20A:35FF:FE00:102
MAC address:  00:0a:35:00:01:02
These settings can be changed in the file main.c.

The main echo server logic is present in the file echo.c.

platform.c implements certain processor and platform dependent functions.
The file platform_config.h is generated based on the hardware design. It makes two
assumptions: The timer has its interrupt line connected to the interrupt controller,
and all the ethernet peripherals (xps_ethernetlite or xps_ll_temac) accessible from
the processor can be used with lwIP.

Running the Echo Server example
-------------------------------

To connect and test the echo server, download and run the program on the board,
and then issue the following command from your host machine:

$ telnet -6 FE80:0:0:0:20A:35FF:FE00:102%eth1 7
Trying fe80::20a:35ff:fe00:102%eth1...
Connected to FE80:0:0:0:20A:35FF:FE00:102%eth1.
Escape character is '^]'.
hello world
hello world
all messages will be echo'ed back
all messages will be echo'ed back
^]
telnet> quit
Connection closed.
$
    
References
----------

More details regarding the echo server can be obtained from Xilinx XAPP 1026:
http://www.xilinx.com/support/documentation/application_notes/xapp1026.pdf

FINN hardware latency monitor
----------------------------

The current run.c implements the IMG3 image server, rather than the original
text echo example above. With MONITOR_HW_LATENCY=1 (default), it requires the
latency-monitor bitstream and XPAR_AXI_LATE_MON_V1_0_0_BASEADDR from the BSP
(0xA0020000). This is separate from the input IODMA at 0xA0000000.

Before each image, run.c writes CLEAR to CONTROL (0x00), programs
EXPECTED_OUTPUT_BEATS (0x14), then writes ARM to CONTROL before launching
output DMA followed by input DMA. Partition 7's output AXI stream is 8 bits,
so a 512x512 class map requires 262144 accepted beats, not 65536 DDR words.

After output DMA completes, the server reads INPUT_FIRST_TICK (0x08),
OUTPUT_FIRST_TICK (0x0C), and OUTPUT_LAST_TICK (0x10). UART logs contain the
raw timestamps, input-to-first-output ticks, and input-to-final-output ticks.
Ticks are PL clock cycles, not the AArch64 timer ticks used by MONITOR_DMA.
At nominal 100 MHz, divide ticks by 100 for microseconds. Unsigned timestamp
differences handle a single 32-bit counter wrap; intervals must be shorter
than 2^32 cycles. The existing software duration excludes monitor reporting.

Build with -DMONITOR_HW_LATENCY_DEBUG=1 to read and print STATUS (0x04) and
check all three capture flags after DMA completion. STATUS is not read by
default. Use this debug mode for the first board test to verify completion
and the expected beat count. Build with -DMONITOR_HW_LATENCY=0 for an older
bitstream without the monitor; loopback mode never accesses the monitor.
