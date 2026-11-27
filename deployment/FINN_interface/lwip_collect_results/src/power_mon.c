/* ZCU106 INA226 power monitors over PS I2C0 (polled). See power_mon.h. */

#include <string.h>
#include "xparameters.h"
#include "xiicps.h"
#include "xil_printf.h"
#include "xstatus.h"
#include "power_mon.h"

#define PWR_I2C_DEVICE_ID   XPAR_XIICPS_0_DEVICE_ID     /* PS I2C0 (the INA226 / mux bus of the ZCU106) */
#define PWR_I2C_SCLK_HZ     (400000U)
#define PWR_MUX_ADDR        (0x75U)                     /* PCA9544 u60 */
#define PWR_MUX_ENABLE      (0x04U)                     /* control register: bit 2 = enable, bits 1:0 = channel */
#define PWR_BUSY_SPIN       (200000U)
#define PWR_MAX_CONSEC_ERR  (8U)

#define INA226_REG_CONFIG   (0x00U)
#define INA226_REG_SHUNT    (0x01U)
#define INA226_REG_BUS      (0x02U)
#define INA226_CONFIG_DEFAULT (0x4127U)

const pwr_dev_t pwr_devs[PWR_N_DEV] = {
    /* PS_PMBUS: u76 u77 u78 u87 u85 u86 u93 u88 u15 u92 */
    {0, 0x40}, {0, 0x41}, {0, 0x42}, {0, 0x43}, {0, 0x44}, {0, 0x45}, {0, 0x46}, {0, 0x47}, {0, 0x4a}, {0, 0x4b},
    /* PL_PMBUS: u79 u81 u80 u84 u16 u65 u74 u75 */
    {1, 0x40}, {1, 0x41}, {1, 0x42}, {1, 0x43}, {1, 0x44}, {1, 0x45}, {1, 0x46}, {1, 0x47},
};

static XIicPs g_iic;
static bool g_iic_ready;
static int g_channel = -1;                  /* mux channel currently enabled, -1 = none */
static pwr_acc_t g_acc[PWR_N_DEV];
static bool g_present[PWR_N_DEV];
static u32 g_consec_err[PWR_N_DEV];
static u32 g_cursor;
static u32 g_sweeps;

static void bus_wait_idle(void)
{
    u32 spin = 0;
    while (XIicPs_BusIsBusy(&g_iic) && spin++ < PWR_BUSY_SPIN) {
    }
}

/* XIicPs_Abort restores the config register's reset value, divider (= SCL rate) included. */
static void bus_recover(void)
{
    XIicPs_Abort(&g_iic);
    (void)XIicPs_SetSClk(&g_iic, PWR_I2C_SCLK_HZ);
    g_channel = -1;
}

static bool i2c_send(u8 *buf, s32 len, u8 addr)
{
    s32 st = XIicPs_MasterSendPolled(&g_iic, buf, len, addr);
    bus_wait_idle();
    if (st != XST_SUCCESS) {
        bus_recover();
        return false;
    }
    return true;
}

static bool i2c_recv(u8 *buf, s32 len, u8 addr)
{
    s32 st = XIicPs_MasterRecvPolled(&g_iic, buf, len, addr);
    bus_wait_idle();
    if (st != XST_SUCCESS) {
        bus_recover();
        return false;
    }
    return true;
}

static bool select_channel(u8 channel)
{
    u8 ctrl;
    if (g_channel == (int)channel) {
        return true;
    }
    ctrl = (u8)(PWR_MUX_ENABLE | (channel & 0x3U));
    if (!i2c_send(&ctrl, 1, PWR_MUX_ADDR)) {
        return false;
    }
    g_channel = (int)channel;
    return true;
}

static void mux_off(void)
{
    u8 ctrl = 0U;
    (void)i2c_send(&ctrl, 1, PWR_MUX_ADDR);
    g_channel = -1;
}

static bool ina_read(u8 addr, u8 reg, u16 *value)
{
    u8 rx[2];
    if (!i2c_send(&reg, 1, addr) || !i2c_recv(rx, 2, addr)) {
        return false;
    }
    *value = (u16)(((u16)rx[0] << 8) | rx[1]);
    return true;
}

static bool ina_write_config(u8 addr, u16 value)
{
    u8 tx[3] = {INA226_REG_CONFIG, (u8)(value >> 8), (u8)value};
    return i2c_send(tx, 3, addr);
}

int pwr_init(void)
{
    int found = 0;

    if (!g_iic_ready) {
        XIicPs_Config *cfg = XIicPs_LookupConfig(PWR_I2C_DEVICE_ID);
        if (cfg == NULL || XIicPs_CfgInitialize(&g_iic, cfg, cfg->BaseAddress) != XST_SUCCESS ||
            XIicPs_SetSClk(&g_iic, PWR_I2C_SCLK_HZ) != XST_SUCCESS) {
            xil_printf("POWER: PS I2C0 init failed\r\n");
            return -1;
        }
        g_iic_ready = true;
    }
    g_channel = -1;

    for (u32 i = 0; i < PWR_N_DEV; i++) {
        g_present[i] = false;
        if (!select_channel(pwr_devs[i].channel)) {
            xil_printf("POWER: I2C mux 0x75 channel %u does not answer (mux in reset?)\r\n", (unsigned)pwr_devs[i].channel);
            mux_off();
            return -1;
        }
        if (ina_write_config(pwr_devs[i].addr, INA226_CONFIG_DEFAULT)) {
            g_present[i] = true;
            found++;
        }
    }
    mux_off();
    pwr_reset();
    return found;
}

void pwr_reset(void)
{
    memset(g_acc, 0, sizeof(g_acc));
    memset(g_consec_err, 0, sizeof(g_consec_err));
    g_cursor = 0;
    g_sweeps = 0;
}

bool pwr_step(void)
{
    const u32 i = g_cursor;
    const pwr_dev_t *d = &pwr_devs[i];
    pwr_acc_t *a = &g_acc[i];

    if (g_present[i]) {
        u16 shunt = 0, bus = 0;
        if (select_channel(d->channel) && ina_read(d->addr, INA226_REG_SHUNT, &shunt) &&
            ina_read(d->addr, INA226_REG_BUS, &bus)) {
            const int64_t vs = (int16_t)shunt;
            const uint64_t vb = (uint64_t)(bus & 0x7FFFU);
            a->n++;
            a->sum_vbus += vb;
            a->sum_vshunt += vs;
            a->sum_prod += (int64_t)vb * vs;
            g_consec_err[i] = 0;
        } else {
            a->errors++;
            if (++g_consec_err[i] >= PWR_MAX_CONSEC_ERR) {
                g_present[i] = false;
            }
        }
    }
    g_cursor = (i + 1U) % PWR_N_DEV;
    if (g_cursor == 0U) {
        g_sweeps++;
        return true;
    }
    return false;
}

u32 pwr_sweeps(void) { return g_sweeps; }
const pwr_acc_t *pwr_acc(u32 index) { return &g_acc[index]; }
bool pwr_present(u32 index) { return g_present[index]; }
