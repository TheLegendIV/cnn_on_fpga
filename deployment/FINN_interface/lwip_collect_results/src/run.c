/*
 * Test-split benchmark server for the FINN accelerator (lwip_collect_results).
 *
 * Not a live-streaming server (that is lwip_stream). It runs the whole test split from board DDR so the accelerator
 * is fed by an unlimited source and drained by an unlimited sink, with no network in the timed part:
 *
 *   LOAD    the client uploads every test image into DDR (g_in)
 *   RUN     the accelerator processes all images back-to-back, writing the class maps to DDR (g_out). The run is
 *           timed with the PL latency monitor (axi_late_mon, PL clock ticks: first input beat -> first / last
 *           output beat of the whole split) and can be repeated for accuracy
 *   LATENCY images alone through the empty pipeline, monitor re-armed per image -> per-image latency: the first
 *           `warmup` images are run but not recorded, the next `count` (different) images are recorded
 *   FETCH   the client downloads all class maps (for the Dice evaluation)
 *
 * Wire protocol ("IMGC" magic, see img_intf/utils/batch_img_header.py):
 *   C->S  u32 BE length prefix (ignored) + 16-byte header (magic "IMGC", payload_length, width, height; u32 BE)
 *   S->C  "ACK" + u32 BE output_bytes_per_frame                                      (7 bytes)
 *   C->S  0x03 + payload_length bytes                  LOAD   (no reply; up to COLLECT_MAX_IMAGES per session)
 *   C->S  0x05 + u8 dma_mode + u8 repeats              RUN    dma_mode 0: one idma/odma start with numReps = n
 *                                                             dma_mode 1: one idma/odma start per image
 *         S->C  "RUN" + u32 BE repeats + repeats x 3 u32 BE PL ticks (input_first, output_first, output_last)
 *   C->S  0x04 + u8 warmup + u16 BE count              LATENCY (warm-up images 0..warmup-1 unrecorded; images
 *                                                             warmup..warmup+count-1 recorded, count clamped to the load)
 *         S->C  "LAT" + u32 BE n + n x 3 u32 BE PL ticks      n = images recorded
 *   C->S  0x06                                         FETCH
 *         S->C  "OUT" + u32 BE n, then n x output_bytes_per_frame bytes (image order)
 *   C->S  0x07 + u8 mode + u8 warmup_s + u8 window_s   POWER  (board rails via the INA226 monitors, see power_mon.h)
 *                                                             mode 0: accelerator idle; mode 1: the loaded split runs
 *                                                             back-to-back (batch DMA) during warm-up and window
 *         S->C  "PWR" + u32 BE 18 (devices), then 7 header words (mode, passes, images, PL ticks sum hi / lo,
 *               sweeps, window_ms) and per device 9 words (channel<<8|addr, n, sum_vbus hi/lo, sum_vshunt hi/lo,
 *               sum_vbus*vshunt hi/lo, errors): raw INA226 register sums, converted on the host
 *   C->S  0x00                                         end of session
 *         S->C  "ACK"; the connection is then ready for a new header.
 * Commands are executed in the order received. Time is never taken from the CPU timer for the measurements (its
 * frequency is not trustworthy after PS clock changes); that timer only schedules the POWER window and detects hangs.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xparameters.h>
#include <stdbool.h>
#include "xil_cache.h"
#include "xil_io.h"
#include "xil_types.h"
#include "xstatus.h"
#include "power_mon.h"

/* AArch64 generic timer helpers (hang detection only) */
static inline uint64_t timer_get_count(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v));
    return v;
}
static inline uint64_t timer_get_freq_hz(void) {
    uint64_t f;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
    return f;
}
#include "lwip/err.h"
#include "lwip/tcp.h"
#include "lwip/pbuf.h"
#if defined (__arm__) || defined (__aarch64__)
#include "xil_printf.h"
#endif

#define LOG(...) do { xil_printf(__VA_ARGS__); } while (0)

#define MIN(a,b) ((a) < (b) ? (a) : (b))

#ifndef COLLECT_MAX_IMAGES
#define COLLECT_MAX_IMAGES (300U)   /* 2 x 300 x 256 KiB = 150 MiB of the low 2 GiB DDR */
#endif
#ifndef COLLECT_MAX_REPEATS
#define COLLECT_MAX_REPEATS (16U)
#endif
#ifndef TX_CHUNK_BYTES
#define TX_CHUNK_BYTES (16U * 1024U)
#endif

/* Hang detection (CPU timer, so only roughly in seconds). */
#define RUN_TIMEOUT_S   (60ULL)
#define FRAME_TIMEOUT_S (2ULL)

/* FINN accelerator I/O contract (S12_dense_512_bilinear): UINT8 512x512x1 in, UINT8 512x512x1 class map out. */
#define IMAGE_H (512U)
#define IMAGE_W (512U)
#define NETWORK_INPUT_BYTES  (IMAGE_H * IMAGE_W * 1U)
#define NETWORK_OUTPUT_BYTES (IMAGE_H * IMAGE_W * 1U)

#define HDR_PREFIX_BYTES     (4U)
#define BATCH_HDR_SIZE_BYTES (16U)
#define HDR_TOTAL_BYTES      (HDR_PREFIX_BYTES + BATCH_HDR_SIZE_BYTES)
#define BATCH_HDR_MAGIC      "IMGC"
#define BATCH_ACK_SIZE_BYTES (7U)

#define MARKER_STOP    (0x00U)
#define MARKER_LOAD    (0x03U)
#define MARKER_LATENCY (0x04U)
#define MARKER_RUN     (0x05U)
#define MARKER_FETCH   (0x06U)
#define MARKER_POWER   (0x07U)   /* + u8 mode (0 idle, 1 inference loop) + u8 warm-up s + u8 window s -> "PWR" reply */

/* POWER: warm-up + window are clamped to this (the client's socket must outlive the blocked main loop). */
#define POWER_MAX_TOTAL_S (100U)
#define POWER_REPLY_HEADER_WORDS (7U)
#define POWER_REPLY_DEV_WORDS    (9U)

#define UNIT_ACK "ACK"
#define UNIT_ACK_SIZE_BYTES (3U)

/* idma0 / odma0 are FINN "IODMA" AXI-Lite (ap_ctrl_hs) cores:
 *   0x00 control: bit0=ap_start(write) bit1=ap_done(read, clear-on-read) bit2=ap_idle(read)
 *   0x10 dma_base: 32-bit pointer to the PS DDR buffer
 *   0x1C numReps: batch size; consecutive reps use consecutive buffers */
#define ACCEL_DMA_REG_CTRL    (0x00U)
#define ACCEL_DMA_REG_POINTER (0x10U)
#define ACCEL_DMA_REG_NUMREPS (0x1CU)
#define ACCEL_DMA_CTRL_AP_START (0x1U)
#define ACCEL_DMA_CTRL_AP_DONE  (0x2U)
#define ACCEL_DMA_CTRL_AP_IDLE  (0x4U)

#define IDMA0_BASEADDR XPAR_P0_INPUT_IODMA_HLS_0_0_S_AXI_CONTROL_BASEADDR
#define ODMA0_BASEADDR XPAR_P7_OUTPUT_IODMA_HLS_0_0_S_AXI_CONTROL_BASEADDR

/* PL latency monitor (axi_late_mon): free-running PL-clock counter latched at the first input beat (partition 0
 * input) and at the first / last output beat (partition 7 output); the last output beat is the
 * EXPECTED_OUTPUT_BEATS-th accepted beat. */
#define HW_LATENCY_BASEADDR XPAR_AXI_LATE_MON_V1_0_0_BASEADDR
#define HW_LATENCY_REG_CONTROL               (0x00U)
#define HW_LATENCY_REG_INPUT_FIRST_TICK      (0x08U)
#define HW_LATENCY_REG_OUTPUT_FIRST_TICK     (0x0CU)
#define HW_LATENCY_REG_OUTPUT_LAST_TICK      (0x10U)
#define HW_LATENCY_REG_EXPECTED_OUTPUT_BEATS (0x14U)
#define HW_LATENCY_CONTROL_CLEAR (0x1U)
#define HW_LATENCY_CONTROL_ARM   (0x2U)

typedef enum {
    WAIT_BATCH_HEADER,  /* prefix + IMGC header */
    SEND_HDR_ACK,       /* header parsed, "ACK"+size not yet queued for TX */
    WAIT_MARKER,        /* 1-byte command */
    WAIT_LOAD_PIXELS,   /* accumulating one image into g_in */
    WAIT_RUN_ARGS,      /* RUN received; accumulating dma_mode + repeats */
    RUN_PENDING,        /* execute RUN (blocking) from process_pending() */
    WAIT_LATENCY_ARGS,  /* LATENCY received; accumulating warm-up images + recorded images */
    LATENCY_PENDING,    /* execute LATENCY (blocking) from process_pending() */
    WAIT_POWER_ARGS,    /* POWER received; accumulating mode + warm-up + window */
    POWER_PENDING,      /* execute POWER (blocking, power-monitor sampling) from process_pending() */
    SEND_REPLY,         /* g_reply (and, for FETCH, g_out) is being queued for TX */
    SEND_STOP_ACK       /* STOP received; "ACK" not yet queued */
} conn_state_t;

typedef struct {
    conn_state_t state;

    uint32_t header_received;
    u8 header_buf[HDR_TOTAL_BYTES];
    uint32_t payload_bytes;         /* fixed per session, validated against NETWORK_INPUT_BYTES */

    uint32_t input_bytes_received;  /* progress inside the image being loaded */
    u8 run_args[2];
    uint32_t run_args_got;
    u8 power_args[3];
    uint32_t power_args_got;
    u8 latency_args[3];             /* u8 warm-up images, u16 BE recorded images */
    uint32_t latency_args_got;

    uint32_t reply_len;             /* bytes in g_reply */
    uint32_t reply_off;
    uint32_t fetch_len;             /* bytes of g_out still to follow the reply (FETCH) */
    uint32_t fetch_off;

    /* Unconsumed RX data, held while a command is executing / its reply is going out. */
    struct pbuf *rx_p;
    uint32_t rx_off;

    bool dead;                      /* protocol error: abort the connection */
} conn_ctx_t;

__attribute__((aligned(64))) static u8 g_in[COLLECT_MAX_IMAGES][NETWORK_INPUT_BYTES];
__attribute__((aligned(64))) static u8 g_out[COLLECT_MAX_IMAGES][NETWORK_OUTPUT_BYTES];
__attribute__((aligned(64))) static u8 g_lat_out[NETWORK_OUTPUT_BYTES];   /* scratch for the lockstep pass */
static u32 g_n;                                                           /* images loaded */
static u32 g_lat_ticks[COLLECT_MAX_IMAGES][3];
static u32 g_run_ticks[COLLECT_MAX_REPEATS][3];
static u8 g_reply[3U + 4U + 12U * COLLECT_MAX_IMAGES];
_Static_assert(7U + 4U * (POWER_REPLY_HEADER_WORDS + POWER_REPLY_DEV_WORDS * PWR_N_DEV) <= sizeof(g_reply),
               "POWER reply does not fit g_reply");

static conn_ctx_t *g_ctx;
static struct tcp_pcb *g_pcb;

/* ------------------------------------------------------------------ */
/* Hardware access                                                     */
/* ------------------------------------------------------------------ */

static inline u32 accel_dma_read(UINTPTR base, u32 offset) { return Xil_In32(base + offset); }
static inline void accel_dma_write(UINTPTR base, u32 offset, u32 value) { Xil_Out32(base + offset, value); }

static inline int accel_dma_is_idle(UINTPTR base)
{
    return (accel_dma_read(base, ACCEL_DMA_REG_CTRL) & ACCEL_DMA_CTRL_AP_IDLE) != 0U;
}

/* Program the buffer pointer + batch size and launch. */
static inline void accel_dma_start(UINTPTR base, UINTPTR buf_addr, u32 num_reps)
{
    accel_dma_write(base, ACCEL_DMA_REG_POINTER, (u32)buf_addr);
    accel_dma_write(base, ACCEL_DMA_REG_NUMREPS, num_reps);
    accel_dma_write(base, ACCEL_DMA_REG_CTRL, ACCEL_DMA_CTRL_AP_START);
}

static void hw_latency_arm(u32 expected_output_beats)
{
    Xil_Out32((UINTPTR)HW_LATENCY_BASEADDR + HW_LATENCY_REG_CONTROL, HW_LATENCY_CONTROL_CLEAR);
    Xil_Out32((UINTPTR)HW_LATENCY_BASEADDR + HW_LATENCY_REG_EXPECTED_OUTPUT_BEATS, expected_output_beats);
    Xil_Out32((UINTPTR)HW_LATENCY_BASEADDR + HW_LATENCY_REG_CONTROL, HW_LATENCY_CONTROL_ARM);
}

static void hw_latency_read(u32 ticks[3])
{
    ticks[0] = Xil_In32((UINTPTR)HW_LATENCY_BASEADDR + HW_LATENCY_REG_INPUT_FIRST_TICK);
    ticks[1] = Xil_In32((UINTPTR)HW_LATENCY_BASEADDR + HW_LATENCY_REG_OUTPUT_FIRST_TICK);
    ticks[2] = Xil_In32((UINTPTR)HW_LATENCY_BASEADDR + HW_LATENCY_REG_OUTPUT_LAST_TICK);
}

static bool hang(uint64_t t0, uint64_t limit_s)
{
    return (timer_get_count() - t0) / timer_get_freq_hz() > limit_s;
}

/* Poll odma until ap_done (clear-on-read: read once per poll). */
static bool wait_odma_done(uint64_t limit_s)
{
    uint64_t t0 = timer_get_count();
    while (!(accel_dma_read((UINTPTR)ODMA0_BASEADDR, ACCEL_DMA_REG_CTRL) & ACCEL_DMA_CTRL_AP_DONE)) {
        if (hang(t0, limit_s)) {
            return false;
        }
    }
    return true;
}

static bool wait_idma_idle(uint64_t limit_s)
{
    uint64_t t0 = timer_get_count();
    while (!accel_dma_is_idle((UINTPTR)IDMA0_BASEADDR)) {
        if (hang(t0, limit_s)) {
            return false;
        }
    }
    return true;
}

/* Hardware idle, stale ap_done flags cleared (read once). */
static void hw_quiesce(void)
{
    (void)accel_dma_read((UINTPTR)IDMA0_BASEADDR, ACCEL_DMA_REG_CTRL);
    (void)accel_dma_read((UINTPTR)ODMA0_BASEADDR, ACCEL_DMA_REG_CTRL);
}

/* One pass over all g_n loaded images, g_in[i] -> g_out[i]; ticks = monitor values for the whole pass.
 * dma_mode 0: a single idma and a single odma start with numReps = g_n (the CPU is out of the loop).
 * dma_mode 1: one idma / odma start per image, launched back-to-back from this loop. */
static bool run_split_once(u32 dma_mode, u32 ticks[3])
{
    const u32 n = g_n;
    bool ok = true;

    hw_quiesce();
    hw_latency_arm(n * NETWORK_OUTPUT_BYTES);

    if (dma_mode == 0U) {
        accel_dma_start((UINTPTR)ODMA0_BASEADDR, (UINTPTR)g_out, n);
        accel_dma_start((UINTPTR)IDMA0_BASEADDR, (UINTPTR)g_in, n);
        ok = wait_odma_done(RUN_TIMEOUT_S) && wait_idma_idle(FRAME_TIMEOUT_S);
    } else {
        u32 idma_started = 0, odma_launched = 0, odma_done = 0;
        bool odma_active = false;
        uint64_t last_progress = timer_get_count();

        while (odma_done < n) {
            bool progress = false;

            if (idma_started < n && accel_dma_is_idle((UINTPTR)IDMA0_BASEADDR)) {
                accel_dma_start((UINTPTR)IDMA0_BASEADDR, (UINTPTR)g_in[idma_started], 1U);
                idma_started++;
                progress = true;
            }
            if (!odma_active && odma_launched < n) {
                accel_dma_start((UINTPTR)ODMA0_BASEADDR, (UINTPTR)g_out[odma_launched], 1U);
                odma_launched++;
                odma_active = true;
                progress = true;
            }
            if (odma_active &&
                (accel_dma_read((UINTPTR)ODMA0_BASEADDR, ACCEL_DMA_REG_CTRL) & ACCEL_DMA_CTRL_AP_DONE)) {
                odma_active = false;
                odma_done++;
                progress = true;
            }
            if (progress) {
                last_progress = timer_get_count();
            } else if (hang(last_progress, FRAME_TIMEOUT_S)) {
                ok = false;
                break;
            }
        }
        ok = ok && wait_idma_idle(FRAME_TIMEOUT_S);
    }

    hw_latency_read(ticks);
    return ok;
}

/* ------------------------------------------------------------------ */
/* Commands                                                            */
/* ------------------------------------------------------------------ */

static void put_be32(u8 *p, u32 v)
{
    p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v;
}

static void reply_start(conn_ctx_t *ctx, const char *tag, u32 count, u32 words_after)
{
    memcpy(g_reply, tag, 3U);
    put_be32(g_reply + 3U, count);
    ctx->reply_len = 7U + 4U * words_after;
    ctx->reply_off = 0;
    ctx->fetch_len = 0;
    ctx->fetch_off = 0;
    ctx->state = SEND_REPLY;
}

/* RUN: `repeats` timed passes over the whole split; the outputs of the last pass stay in g_out. */
static void do_run(conn_ctx_t *ctx)
{
    const u32 dma_mode = ctx->run_args[0];
    u32 repeats = ctx->run_args[1];
    u32 done = 0;

    if (repeats > COLLECT_MAX_REPEATS) {
        repeats = COLLECT_MAX_REPEATS;
    }
    if (g_n > 0U) {
        Xil_DCacheFlushRange((UINTPTR)g_in, g_n * NETWORK_INPUT_BYTES);      /* DMA reads what the CPU wrote */
        for (; done < repeats; done++) {
            if (!run_split_once(dma_mode, g_run_ticks[done])) {
                LOG("ERROR: RUN pass %lu did not complete (hardware hang?)\r\n", (unsigned long)done);
                break;
            }
        }
        Xil_DCacheInvalidateRange((UINTPTR)g_out, g_n * NETWORK_OUTPUT_BYTES);   /* CPU reads what DMA wrote */
    }
    LOG("RUN: %lu image(s) x %lu pass(es), dma_mode %lu\r\n", (unsigned long)g_n, (unsigned long)done,
        (unsigned long)dma_mode);

    reply_start(ctx, "RUN", done, 3U * done);
    for (u32 r = 0; r < done; r++) {
        for (u32 k = 0; k < 3U; k++) {
            put_be32(g_reply + 7U + 12U * r + 4U * k, g_run_ticks[r][k]);
        }
    }
}

/* One image alone through the empty pipeline, monitor re-armed; ticks[] = input_first, output_first, output_last. */
static bool latency_one(u32 idx, u32 ticks[3])
{
    Xil_DCacheFlushRange((UINTPTR)g_in[idx], NETWORK_INPUT_BYTES);
    hw_quiesce();
    hw_latency_arm(NETWORK_OUTPUT_BYTES);
    accel_dma_start((UINTPTR)ODMA0_BASEADDR, (UINTPTR)g_lat_out, 1U);
    accel_dma_start((UINTPTR)IDMA0_BASEADDR, (UINTPTR)g_in[idx], 1U);
    if (!wait_odma_done(FRAME_TIMEOUT_S) || !wait_idma_idle(FRAME_TIMEOUT_S)) {
        LOG("ERROR: LATENCY image %lu did not complete\r\n", (unsigned long)idx);
        return false;
    }
    hw_latency_read(ticks);
    return true;
}

/* LATENCY warmup count: images 0..warmup-1 go through the pipeline alone first and are not recorded (caches, DDR page
 * state, pipeline FIFOs warm); the next `count` images (warmup..warmup+count-1, all different) are recorded. `count`
 * is clamped to the images loaded. Reply: the recorded images only. */
static void do_latency(conn_ctx_t *ctx)
{
    const u32 warmup = MIN((u32)ctx->latency_args[0], g_n);
    const u32 req = ((u32)ctx->latency_args[1] << 8) | (u32)ctx->latency_args[2];
    const u32 count = MIN(req, g_n - warmup);
    u32 done = 0;
    u32 scratch[3];
    bool ok = true;

    for (u32 i = 0; i < warmup && ok; i++) {
        ok = latency_one(i, scratch);
    }
    for (; ok && done < count; done++) {
        ok = latency_one(warmup + done, g_lat_ticks[done]);
        if (!ok) {
            break;
        }
    }
    LOG("LATENCY: %lu warm-up image(s), %lu of %lu requested image(s) recorded (%lu loaded)\r\n",
        (unsigned long)warmup, (unsigned long)done, (unsigned long)req, (unsigned long)g_n);

    reply_start(ctx, "LAT", done, 3U * done);
    for (u32 i = 0; i < done; i++) {
        for (u32 k = 0; k < 3U; k++) {
            put_be32(g_reply + 7U + 12U * i + 4U * k, g_lat_ticks[i][k]);
        }
    }
}

static void do_fetch(conn_ctx_t *ctx)
{
    reply_start(ctx, "OUT", g_n, 0U);
    ctx->fetch_len = g_n * NETWORK_OUTPUT_BYTES;
    LOG("FETCH: sending %lu class map(s)\r\n", (unsigned long)g_n);
}

/* ------------------------------------------------------------------ */
/* POWER: rail power sampling, idle or while the accelerator runs      */
/* ------------------------------------------------------------------ */

static void put_be64(u8 *p, uint64_t v)
{
    put_be32(p, (u32)(v >> 32));
    put_be32(p + 4U, (u32)v);
}

/* Non-blocking batch pass over the loaded split (same DMA setup as run_split_once with dma_mode 0). */
static void power_pass_start(void)
{
    hw_quiesce();
    hw_latency_arm(g_n * NETWORK_OUTPUT_BYTES);
    accel_dma_start((UINTPTR)ODMA0_BASEADDR, (UINTPTR)g_out, g_n);
    accel_dma_start((UINTPTR)IDMA0_BASEADDR, (UINTPTR)g_in, g_n);
}

/* ap_done is clear-on-read: call once per poll. */
static bool power_pass_done(void)
{
    return (accel_dma_read((UINTPTR)ODMA0_BASEADDR, ACCEL_DMA_REG_CTRL) & ACCEL_DMA_CTRL_AP_DONE) != 0U;
}

/* POWER mode warm_s window_s: the board rails (INA226 over PS I2C0) are sampled for window_s seconds after warm_s
 * seconds of warm-up. Mode 0 = accelerator idle. Mode 1 = the loaded split runs back-to-back (batch DMA) the whole
 * time; the CPU interleaves one I2C device read per poll of the DMA, so the accelerator is restarted within ~0.4 ms
 * of finishing a pass. Only passes that start AND end inside the window count towards the throughput; their PL
 * ticks (monitor: first input beat -> last output beat) are summed so the throughput does not depend on the CPU timer.
 * The CPU timer only schedules the window. The raw INA226 sums go to the host, which converts them (rail table). */
static void do_power(conn_ctx_t *ctx)
{
    const u32 mode = ctx->power_args[0];
    const u32 warm_s = MIN((u32)ctx->power_args[1], POWER_MAX_TOTAL_S);
    const u32 win_s = MIN((u32)ctx->power_args[2], POWER_MAX_TOTAL_S - warm_s);
    const bool load = (mode == 1U) && (g_n > 0U);
    const uint64_t freq = timer_get_freq_hz();
    u32 passes = 0, window_ms = 0;
    uint64_t ticks_sum = 0;
    const int found = pwr_init();

    if (found < 0) {
        LOG("ERROR: POWER: the power monitors are not reachable (PS I2C0 / mux 0x75)\r\n");
        pwr_reset();
    } else {
        uint64_t t0, t_win, t_pass = 0;
        bool sampling = (warm_s == 0U), pass_active = false, pass_counts = false;
        u32 ticks[3];

        if (mode == 1U && g_n == 0U) {
            LOG("ERROR: POWER mode 1 needs loaded images; sampling idle instead\r\n");
        }
        if (load) {
            Xil_DCacheFlushRange((UINTPTR)g_in, g_n * NETWORK_INPUT_BYTES);
        }
        pwr_reset();
        t0 = timer_get_count();
        t_win = t0;
        for (;;) {
            const uint64_t now = timer_get_count();

            if (!sampling && (now - t0) >= (uint64_t)warm_s * freq) {
                sampling = true;
                t_win = now;
                pwr_reset();
            }
            if (sampling && (now - t_win) >= (uint64_t)win_s * freq) {
                break;
            }
            if (load) {
                if (!pass_active) {
                    power_pass_start();
                    pass_active = true;
                    pass_counts = sampling;
                    t_pass = now;
                } else if (power_pass_done()) {
                    pass_active = false;
                    if (!wait_idma_idle(FRAME_TIMEOUT_S)) {
                        LOG("ERROR: POWER: idma did not go idle\r\n");
                        break;
                    }
                    hw_latency_read(ticks);
                    if (pass_counts && sampling && ticks[2] != ticks[0]) {
                        passes++;
                        ticks_sum += (u32)(ticks[2] - ticks[0]);      /* modulo 2^32 */
                    }
                } else if (hang(t_pass, RUN_TIMEOUT_S)) {
                    LOG("ERROR: POWER: a pass did not complete (hardware hang?)\r\n");
                    break;
                }
            }
            if (sampling) {
                (void)pwr_step();
            }
        }
        window_ms = (u32)((timer_get_count() - t_win) * 1000ULL / freq);
        if (load && pass_active) {                  /* leave the hardware quiescent for the next command */
            (void)wait_odma_done(RUN_TIMEOUT_S);
            (void)wait_idma_idle(FRAME_TIMEOUT_S);
        }
        if (load) {
            Xil_DCacheInvalidateRange((UINTPTR)g_out, g_n * NETWORK_OUTPUT_BYTES);   /* FETCH reads g_out */
        }
        LOG("POWER mode %lu: %lu ms window, %lu sweep(s), %d of %u monitors answered, %lu pass(es)\r\n",
            (unsigned long)mode, (unsigned long)window_ms, (unsigned long)pwr_sweeps(), found,
            (unsigned)PWR_N_DEV, (unsigned long)passes);
    }

    reply_start(ctx, "PWR", PWR_N_DEV, POWER_REPLY_HEADER_WORDS + POWER_REPLY_DEV_WORDS * PWR_N_DEV);
    {
        u8 *w = g_reply + 7U;

        put_be32(w + 0U, mode);
        put_be32(w + 4U, passes);
        put_be32(w + 8U, passes * g_n);
        put_be64(w + 12U, ticks_sum);
        put_be32(w + 20U, pwr_sweeps());
        put_be32(w + 24U, window_ms);
        w += 4U * POWER_REPLY_HEADER_WORDS;
        for (u32 i = 0; i < PWR_N_DEV; i++, w += 4U * POWER_REPLY_DEV_WORDS) {
            const pwr_acc_t *a = pwr_acc(i);

            put_be32(w + 0U, ((u32)pwr_devs[i].channel << 8) | pwr_devs[i].addr);
            put_be32(w + 4U, a->n);
            put_be64(w + 8U, a->sum_vbus);
            put_be64(w + 16U, (uint64_t)a->sum_vshunt);
            put_be64(w + 24U, (uint64_t)a->sum_prod);
            put_be32(w + 32U, a->errors);
        }
    }
}

/* ------------------------------------------------------------------ */
/* TX                                                                  */
/* ------------------------------------------------------------------ */

static void reply_pump(struct tcp_pcb *tpcb, conn_ctx_t *ctx)
{
    bool wrote = false;

    while (ctx->reply_off < ctx->reply_len) {
        uint32_t len = MIN(ctx->reply_len - ctx->reply_off, (uint32_t)tcp_sndbuf(tpcb));
        if (len == 0U || tcp_write(tpcb, g_reply + ctx->reply_off, len, TCP_WRITE_FLAG_COPY) != ERR_OK) {
            goto out;
        }
        ctx->reply_off += len;
        wrote = true;
    }
    while (ctx->fetch_off < ctx->fetch_len) {
        uint32_t len = MIN(ctx->fetch_len - ctx->fetch_off, MIN((uint32_t)TX_CHUNK_BYTES, (uint32_t)tcp_sndbuf(tpcb)));
        if (len == 0U ||
            tcp_write(tpcb, (const u8 *)g_out + ctx->fetch_off, len, TCP_WRITE_FLAG_COPY) != ERR_OK) {
            goto out;
        }
        ctx->fetch_off += len;
        wrote = true;
    }
    ctx->state = WAIT_MARKER;      /* everything is queued */
out:
    if (wrote) {
        tcp_output(tpcb);
    }
}

static bool send_hdr_ack(struct tcp_pcb *tpcb, conn_ctx_t *ctx)
{
    u8 ack_buf[BATCH_ACK_SIZE_BYTES];
    (void)ctx;

    if (tcp_sndbuf(tpcb) < BATCH_ACK_SIZE_BYTES) {
        return false;
    }
    memcpy(ack_buf, UNIT_ACK, UNIT_ACK_SIZE_BYTES);
    put_be32(ack_buf + UNIT_ACK_SIZE_BYTES, NETWORK_OUTPUT_BYTES);
    if (tcp_write(tpcb, ack_buf, sizeof(ack_buf), TCP_WRITE_FLAG_COPY) != ERR_OK) {
        return false;
    }
    tcp_output(tpcb);
    return true;
}

/* ------------------------------------------------------------------ */
/* RX: parse the TCP byte stream                                       */
/* ------------------------------------------------------------------ */

static u32 get_be32(const u8 *p)
{
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
}

/* Consume as much of [data, data+len) as the state machine can take now. Fewer bytes than len means the parser is
 * blocked behind a pending command / reply, or ctx->dead was set. */
static u32 rx_parse(conn_ctx_t *ctx, struct tcp_pcb *tpcb, const u8 *data, u32 len)
{
    const u32 start_len = len;
    (void)tpcb;

    while (len > 0) {
        switch (ctx->state) {

        case WAIT_BATCH_HEADER: {
            u32 n = MIN(len, HDR_TOTAL_BYTES - ctx->header_received);
            memcpy(ctx->header_buf + ctx->header_received, data, n);
            ctx->header_received += n;
            data += n; len -= n;

            if (ctx->header_received == HDR_TOTAL_BYTES) {
                const u8 *h = ctx->header_buf + HDR_PREFIX_BYTES;
                if (memcmp(h, BATCH_HDR_MAGIC, 4) != 0) {
                    LOG("ERROR: not an IMGC collect header (bad magic)\r\n");
                    ctx->dead = true;
                    return start_len - len;
                }
                ctx->payload_bytes = get_be32(h + 4);
                if (ctx->payload_bytes != NETWORK_INPUT_BYTES) {
                    LOG("ERROR: payload_length=%lu, server requires %lu bytes\r\n",
                        (unsigned long)ctx->payload_bytes, (unsigned long)NETWORK_INPUT_BYTES);
                    ctx->dead = true;
                    return start_len - len;
                }
                g_n = 0;
                ctx->input_bytes_received = 0;
                LOG("Collect session: %lux%lu images\r\n", (unsigned long)IMAGE_W, (unsigned long)IMAGE_H);
                ctx->state = SEND_HDR_ACK;
            }
            break;
        }

        case WAIT_MARKER: {
            u8 marker = data[0];
            data += 1; len -= 1;
            if (marker == MARKER_LOAD) {
                if (g_n >= COLLECT_MAX_IMAGES) {
                    LOG("ERROR: image store full (%lu images)\r\n", (unsigned long)COLLECT_MAX_IMAGES);
                    ctx->dead = true;
                    return start_len - len;
                }
                ctx->input_bytes_received = 0;
                ctx->state = WAIT_LOAD_PIXELS;
            } else if (marker == MARKER_RUN) {
                ctx->run_args_got = 0;
                ctx->state = WAIT_RUN_ARGS;
            } else if (marker == MARKER_LATENCY) {
                ctx->latency_args_got = 0;
                ctx->state = WAIT_LATENCY_ARGS;
            } else if (marker == MARKER_FETCH) {
                do_fetch(ctx);
            } else if (marker == MARKER_POWER) {
                ctx->power_args_got = 0;
                ctx->state = WAIT_POWER_ARGS;
            } else if (marker == MARKER_STOP) {
                ctx->state = SEND_STOP_ACK;
            } else {
                LOG("ERROR: unknown command byte 0x%02x, aborting connection\r\n", (unsigned)marker);
                ctx->dead = true;
                return start_len - len;
            }
            break;
        }

        case WAIT_LOAD_PIXELS: {
            u32 to_copy = MIN(len, NETWORK_INPUT_BYTES - ctx->input_bytes_received);
            memcpy(g_in[g_n] + ctx->input_bytes_received, data, to_copy);
            ctx->input_bytes_received += to_copy;
            data += to_copy; len -= to_copy;

            if (ctx->input_bytes_received >= NETWORK_INPUT_BYTES) {
                g_n++;
                ctx->input_bytes_received = 0;
                ctx->state = WAIT_MARKER;
            }
            break;
        }

        case WAIT_RUN_ARGS: {
            u32 n = MIN(len, 2U - ctx->run_args_got);
            memcpy(ctx->run_args + ctx->run_args_got, data, n);
            ctx->run_args_got += n;
            data += n; len -= n;
            if (ctx->run_args_got == 2U) {
                ctx->state = RUN_PENDING;
            }
            break;
        }

        case WAIT_LATENCY_ARGS: {
            u32 n = MIN(len, 3U - ctx->latency_args_got);
            memcpy(ctx->latency_args + ctx->latency_args_got, data, n);
            ctx->latency_args_got += n;
            data += n; len -= n;
            if (ctx->latency_args_got == 3U) {
                ctx->state = LATENCY_PENDING;
            }
            break;
        }

        case WAIT_POWER_ARGS: {
            u32 n = MIN(len, 3U - ctx->power_args_got);
            memcpy(ctx->power_args + ctx->power_args_got, data, n);
            ctx->power_args_got += n;
            data += n; len -= n;
            if (ctx->power_args_got == 3U) {
                ctx->state = POWER_PENDING;
            }
            break;
        }

        default:
            /* A command is executing or its reply is going out: nothing more is parsed until it is done. */
            return start_len - len;
        }
    }
    return start_len - len;
}

/* Feed held pbuf data to the parser; release pbufs (and acknowledge their bytes to TCP) only as they are consumed. */
static void rx_pump(struct tcp_pcb *tpcb, conn_ctx_t *ctx)
{
    while (ctx->rx_p) {
        struct pbuf *p = ctx->rx_p;
        u32 avail = (u32)p->len - ctx->rx_off;
        u32 used = rx_parse(ctx, tpcb, (const u8 *)p->payload + ctx->rx_off, avail);

        if (ctx->dead) {
            return;
        }
        if (used) {
            tcp_recved(tpcb, (u16_t)used);
            ctx->rx_off += used;
        }
        if (ctx->rx_off < p->len) {
            return;                         /* blocked: resume later */
        }
        {
            struct pbuf *next = p->next;
            if (next) {
                pbuf_ref(next);
            }
            pbuf_free(p);
            ctx->rx_p = next;
            ctx->rx_off = 0;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Connection lifecycle                                                */
/* ------------------------------------------------------------------ */

static void conn_teardown(struct tcp_pcb *tpcb, conn_ctx_t *ctx, int abort)
{
    if (ctx == g_ctx) {
        g_ctx = NULL;
        g_pcb = NULL;
    }
    if (ctx->rx_p) {
        pbuf_free(ctx->rx_p);
        ctx->rx_p = NULL;
    }
    if (tpcb) {
        tcp_arg(tpcb, NULL);
        tcp_recv(tpcb, NULL);
        tcp_sent(tpcb, NULL);
        tcp_err(tpcb, NULL);
        if (abort || tcp_close(tpcb) != ERR_OK) {
            tcp_abort(tpcb);
        }
    }
    free(ctx);
}

static err_t recv_callback(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err)
{
    conn_ctx_t *ctx = (conn_ctx_t *)arg;

    if (!p) {                       /* remote closed */
        conn_teardown(tpcb, ctx, 0);
        return ERR_OK;
    }
    if (err != ERR_OK) {
        pbuf_free(p);
        return err;
    }
    if (ctx->rx_p) {
        pbuf_cat(ctx->rx_p, p);
    } else {
        ctx->rx_p = p;
        ctx->rx_off = 0;
    }

    rx_pump(tpcb, ctx);
    if (ctx->dead) {
        conn_teardown(tpcb, ctx, 1);
        return ERR_ABRT;
    }
    return ERR_OK;
}

static err_t sent_callback(void *arg, struct tcp_pcb *tpcb, u16_t bytes_acked)
{
    conn_ctx_t *ctx = (conn_ctx_t *)arg;
    (void)bytes_acked;
    if (ctx->state == SEND_REPLY) {
        reply_pump(tpcb, ctx);
    }
    return ERR_OK;
}

static void err_callback(void *arg, err_t err)
{
    (void)err;      /* the pcb is already freed by lwIP when this fires */
    conn_teardown(NULL, (conn_ctx_t *)arg, 1);
}

/* Called every main-loop iteration, outside any lwIP callback. */
void process_pending(void)
{
    conn_ctx_t *ctx = g_ctx;
    struct tcp_pcb *tpcb = g_pcb;

    if (!ctx || !tpcb) {
        return;
    }

    if (ctx->state == SEND_HDR_ACK && send_hdr_ack(tpcb, ctx)) {
        ctx->state = WAIT_MARKER;
    }
    if (ctx->state == RUN_PENDING) {
        do_run(ctx);
    }
    if (ctx->state == LATENCY_PENDING) {
        do_latency(ctx);
    }
    if (ctx->state == POWER_PENDING) {
        do_power(ctx);
    }
    if (ctx->state == SEND_REPLY) {
        reply_pump(tpcb, ctx);
    }
    if (ctx->state == SEND_STOP_ACK &&
        tcp_sndbuf(tpcb) >= UNIT_ACK_SIZE_BYTES &&
        tcp_write(tpcb, UNIT_ACK, UNIT_ACK_SIZE_BYTES, TCP_WRITE_FLAG_COPY) == ERR_OK) {
        tcp_output(tpcb);
        LOG("Session done\r\n");
        ctx->state = WAIT_BATCH_HEADER;
        ctx->header_received = 0;
        memset(ctx->header_buf, 0, sizeof(ctx->header_buf));
    }

    /* Resume parsing: a command finished or a new session header is waiting behind a stop. */
    if (ctx->rx_p) {
        rx_pump(tpcb, ctx);
        if (ctx->dead) {
            conn_teardown(tpcb, ctx, 1);
        }
    }
}

err_t accept_callback(void *arg, struct tcp_pcb *newpcb, err_t err)
{
    conn_ctx_t *ctx;
    (void)arg; (void)err;

    if (g_ctx) {
        LOG("Refusing connection: previous session still active\r\n");
        tcp_abort(newpcb);
        return ERR_ABRT;
    }
    ctx = (conn_ctx_t *)malloc(sizeof(conn_ctx_t));
    if (!ctx) {
        tcp_abort(newpcb);
        return ERR_ABRT;
    }
    memset(ctx, 0, sizeof(conn_ctx_t));
    ctx->state = WAIT_BATCH_HEADER;

    tcp_arg(newpcb, ctx);
    tcp_recv(newpcb, recv_callback);
    tcp_sent(newpcb, sent_callback);
    tcp_err(newpcb, err_callback);
    tcp_nagle_disable(newpcb);

    g_ctx = ctx;
    g_pcb = newpcb;
    return ERR_OK;
}

void print_app_header()
{
    LOG("\n\r\n\r-----lwIP TCP test-split benchmark server (lwip_collect_results) ------\n\r");
    LOG("Up to %u images in DDR; commands LOAD / RUN / LATENCY / POWER / FETCH\n\r", (unsigned)COLLECT_MAX_IMAGES);
}

int start_application()
{
    struct tcp_pcb *pcb;
    err_t err;
    unsigned port = 7;

    pcb = tcp_new_ip_type(IPADDR_TYPE_ANY);
    if (!pcb) {
        LOG("Error creating PCB. Out of Memory\n\r");
        return -1;
    }
    err = tcp_bind(pcb, IP_ANY_TYPE, port);
    if (err != ERR_OK) {
        LOG("Unable to bind to port %d: err = %d\n\r", port, err);
        return -2;
    }
    tcp_arg(pcb, NULL);
    pcb = tcp_listen(pcb);
    if (!pcb) {
        LOG("Out of memory while tcp_listen\n\r");
        return -3;
    }
    tcp_accept(pcb, accept_callback);
    LOG("TCP test-split benchmark server started @ port %d\n\r", port);
    return 0;
}
