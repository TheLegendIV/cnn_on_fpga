/*
 * ZCU106 power monitors (TI INA226, 18 rails) read over PS I2C0 in polled mode.
 *
 * Bus: PS I2C0 (XPAR_XIICPS_0) -> PCA9544 mux u60 @ 0x75:
 *        channel 0 = PS_PMBUS (10 INA226: 0x40-0x47, 0x4a, 0x4b)
 *        channel 1 = PL_PMBUS ( 8 INA226: 0x40-0x47)
 * (zynqmp-zcu106-revA.dts). Shunt resistors and rail names live on the host (img_intf/utils/zcu106_power.py): the
 * firmware only accumulates the RAW register values, so no floating point and no calibration register are needed:
 *     bus voltage   = raw_bus   * 1.25 mV
 *     shunt voltage = raw_shunt * 2.5 uV (signed),  current = shunt voltage / R,  power = bus voltage * current
 * For every device it sums raw_bus, raw_shunt and raw_bus * raw_shunt, so the host gets the mean voltage, the mean
 * current and the mean power (the mean of the product, not the product of the means).
 */
#ifndef POWER_MON_H
#define POWER_MON_H

#include <stdbool.h>
#include <stdint.h>
#include "xil_types.h"

#define PWR_N_DEV (18U)

typedef struct {
    u8 channel;     /* PCA9544 channel (0 = PS_PMBUS, 1 = PL_PMBUS) */
    u8 addr;        /* INA226 7-bit address */
} pwr_dev_t;

extern const pwr_dev_t pwr_devs[PWR_N_DEV];

typedef struct {
    u32 n;              /* samples accumulated */
    u32 errors;         /* failed I2C transfers (the device is switched off for the rest of the window after 8 in a row) */
    uint64_t sum_vbus;  /* sum of the raw bus voltage register (1.25 mV / LSB) */
    int64_t sum_vshunt; /* sum of the raw shunt voltage register (signed, 2.5 uV / LSB) */
    int64_t sum_prod;   /* sum of raw_bus * raw_shunt */
} pwr_acc_t;

/* Initialise PS I2C0 (400 kHz, polled) and probe every device (writes the INA226 configuration register with its
 * power-on default: 16-bit shunt + bus, continuous, no averaging, 1.1 ms conversions). Returns the number of
 * responding devices, or -1 when the controller or the mux is not usable. May be called again before every window. */
int pwr_init(void);

/* Clear the accumulators and the sweep counter (devices that did not respond in pwr_init stay switched off). */
void pwr_reset(void);

/* Read ONE device (shunt + bus register) and accumulate; devices are visited round-robin, mux channel changes
 * included. Takes about 0.4 ms, so it can be interleaved with polling the accelerator. Returns true when this call
 * finished a sweep over all devices. */
bool pwr_step(void);

u32 pwr_sweeps(void);
const pwr_acc_t *pwr_acc(u32 index);
bool pwr_present(u32 index);

#endif /* POWER_MON_H */
