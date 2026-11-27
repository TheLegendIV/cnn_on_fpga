/*
 * Copyright (C) 2009 - 2019 Xilinx, Inc.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without modification,
 * are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice,
 *    this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 * 3. The name of the author may not be used to endorse or promote products
 *    derived from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR IMPLIED
 * WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT
 * SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT
 * OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING
 * IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY
 * OF SUCH DAMAGE.
 *
 */

/*
 * Pipelined streaming server for the FINN accelerator (lwip_stream).
 *
 * Differences to the lockstep server in lwip_test/src/run.c:
 *
 *   - The client streams frames back-to-back without waiting for results.
 *   - Frames live in a ring of RING_SLOTS in-place buffers. A slot is
 *       FREE -> (lwIP RX fills it) -> READY -> (idma reads it)
 *            -> (odma overwrites it with the class map) -> DONE
 *            -> (lwIP TX copies it into the TCP send queue) -> FREE
 *   - idma takes the next READY slot as soon as it is idle; odma runs one
 *     frame at a time in the same order. Nothing in the main loop ever spins
 *     waiting for the accelerator (process_pending() polls once per pass).
 *   - When the ring is full the server stops consuming the TCP stream
 *     (tcp_recved() is withheld), so the client stalls through the normal TCP
 *     window instead of the server dropping data.
 *
 * Wire protocol ("IMGS" magic, see img_intf/utils/batch_img_header.py):
 *   C->S  u32 BE length prefix (ignored) + 16-byte header
 *         (magic "IMGS", payload_length, width, height; all u32 BE)
 *   S->C  "ACK" + u32 BE output_bytes_per_frame            (7 bytes)
 *   C->S  repeated, no waiting: marker 0x01 + payload_length raw bytes
 *   S->C  per frame, in order, no prefix/ack: output_bytes_per_frame bytes
 *   C->S  marker 0x00 (stop)
 *   S->C  "ACK" once every outstanding result has been queued for sending;
 *         the connection is then ready for a new header.
 *   S->C  optional trailer right behind that ACK: "HWL" + 3 x u32 BE PL-clock ticks (input_first, output_first,
 *         output_last) of the session's first frame from the axi_late_mon block = single-frame inference latency.
 * The client must read results while it is still sending (full duplex).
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

/* AArch64 generic timer helpers (no BSP header needed) */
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

static int g_log_level = 3;

/* Logging levels:
 *   L1: all (including per RX/TX chunk chatter)
 *   L2: overview messages + state transitions
 *   L3: overview diagnostics only (throughput stats, errors)
 *
 * QUIET_STREAMING silences the UART while frames are being streamed (after the IMGS header was accepted, until the
 * stop ACK went out), because printing over the UART takes time away from the main loop:
 *   0: log as configured by the log level
 *   1: no log output during streaming except LOG_ERR (default)
 *   2: no output at all during streaming, errors included
 * Messages outside a stream (boot, connection accept/refuse, header, ...) are unaffected. */
#ifndef QUIET_STREAMING
#define QUIET_STREAMING 1
#endif
static inline bool stream_active(void);
#define LOG_AT(level, ...) do { if ((level) >= g_log_level && !(QUIET_STREAMING >= 1 && stream_active())) xil_printf(__VA_ARGS__); } while (0)
#define LOG_L1(...) LOG_AT(1, __VA_ARGS__)
#define LOG_L2(...) LOG_AT(2, __VA_ARGS__)
#define LOG_L3(...) LOG_AT(3, __VA_ARGS__)
#define LOG_ERR(...) do { if (!(QUIET_STREAMING >= 2 && stream_active())) xil_printf(__VA_ARGS__); } while (0)

#define DEBUG_PRINT(...) LOG_L2(__VA_ARGS__)

#define MIN(a,b) ((a) < (b) ? (a) : (b))
#define MAX(a,b) ((a) > (b) ? (a) : (b))

/*
 * Runtime behavior / transfer sizing
 *
 * - TX: how many payload bytes we try to enqueue per tcp_write (further
 *   clamped by tcp_sndbuf() at runtime).
 * - RING_SLOTS: number of in-flight frames (RX buffer + idma + odma + TX).
 *
 * Override at build time via e.g. -DTX_CHUNK_BYTES=16384 -DRING_SLOTS=10
 */
#ifndef TX_CHUNK_BYTES
#define TX_CHUNK_BYTES (16U * 1024U)
#endif

#ifndef RING_SLOTS
#define RING_SLOTS (10U)
#endif

/* Throughput statistics: print one summary line per STATS_EVERY frames. */
#ifndef MONITOR_DMA
#define MONITOR_DMA 1
#endif
#ifndef STATS_EVERY
#define STATS_EVERY (32U)
#endif

/* Log an error if one odma transfer has not completed after this long. */
#ifndef ACCEL_TIMEOUT_US
#define ACCEL_TIMEOUT_US (2000000ULL)
#endif

/* FINN accelerator I/O contract (S12_dense_512_bilinear_mixed68): idt=UINT8
 * 512x512x1 in; odt=UINT8 512x512x1 class map out (the accelerator's own
 * LabelSelect_hls does the argmax on-chip). One whole frame is a single
 * idma0/odma0 transfer. */
#define IMAGE_H (512U)
#define IMAGE_W (512U)

#define NETWORK_INPUT_BYTES  (IMAGE_H * IMAGE_W * 1U)     /* 262144 */
#define NETWORK_OUTPUT_BYTES (IMAGE_H * IMAGE_W * 1U)     /* 262144 */

/* In-place processing: odma overwrites the slot idma read from, so a slot
 * must hold max(in, out) bytes and the two sizes must match. */
#define SLOT_BYTES ((NETWORK_INPUT_BYTES > NETWORK_OUTPUT_BYTES) ? NETWORK_INPUT_BYTES : NETWORK_OUTPUT_BYTES)
#if (NETWORK_INPUT_BYTES != NETWORK_OUTPUT_BYTES)
#error "In-place ring requires NETWORK_INPUT_BYTES == NETWORK_OUTPUT_BYTES"
#endif

/* Set to 1 for smoke/echo testing with no bitstream loaded (the IODMA cores
 * are absent, so XPAR_*_IODMA_* are not defined): a frame is "processed" by
 * leaving it untouched in its slot, i.e. the output equals the input. */
#ifndef ACCEL_LOOPBACK
#define ACCEL_LOOPBACK 0
#endif

/* Header: 4-byte length prefix (ignored) + 16-byte IMGS header. */
#define HDR_PREFIX_BYTES     (4U)
#define BATCH_HDR_SIZE_BYTES (16U)
#define HDR_TOTAL_BYTES      (HDR_PREFIX_BYTES + BATCH_HDR_SIZE_BYTES)
#define BATCH_HDR_MAGIC      "IMGS"

/* Header ACK: "ACK" + expected output bytes per frame (u32 BE). */
#define BATCH_ACK_SIZE_BYTES (7U)

#define IMG_MARKER_STOP  (0x00U)
#define IMG_MARKER_IMAGE (0x01U)

#define UNIT_ACK "ACK"
#define UNIT_ACK_SIZE_BYTES (3U)

/* idma0 / odma0 are FINN "IODMA" AXI-Lite (ap_ctrl_hs) cores:
 *   0x00 control: bit0=ap_start(write) bit1=ap_done(read, clear-on-read)
 *                 bit2=ap_idle(read)
 *   0x10 dma_base: 32-bit pointer to the PS DDR buffer
 *   0x1C numReps: batch size (always 1 here)
 * ap_done is cleared by reading the control register, so it is read exactly
 * once per poll and never combined with a separate idle read.
 */
#define ACCEL_DMA_REG_CTRL    (0x00U)
#define ACCEL_DMA_REG_POINTER (0x10U)
#define ACCEL_DMA_REG_NUMREPS (0x1CU)
#define ACCEL_DMA_CTRL_AP_START (0x1U)
#define ACCEL_DMA_CTRL_AP_DONE  (0x2U)
#define ACCEL_DMA_CTRL_AP_IDLE  (0x4U)

#if !ACCEL_LOOPBACK
#define IDMA0_BASEADDR XPAR_P0_INPUT_IODMA_HLS_0_0_S_AXI_CONTROL_BASEADDR
#define ODMA0_BASEADDR XPAR_P7_OUTPUT_IODMA_HLS_0_0_S_AXI_CONTROL_BASEADDR
#endif

/* PL latency monitor (axi_late_mon): PL-clock ticks (free-running counter) latched at the first input beat
 * (partition 0 input) and at the first / last output beat (partition 7 output) of one frame. It is armed at the
 * start of every session, so it measures the FIRST frame of the session, which runs through an empty pipeline
 * (= true single-frame inference latency). The ticks are appended to the stop ACK (see the protocol note above). */
#ifndef MONITOR_HW_LATENCY
#define MONITOR_HW_LATENCY 1
#endif
#if MONITOR_HW_LATENCY && !ACCEL_LOOPBACK
#define HW_LATENCY_BASEADDR XPAR_AXI_LATE_MON_V1_0_0_BASEADDR
#define HW_LATENCY_REG_CONTROL               (0x00U)
#define HW_LATENCY_REG_INPUT_FIRST_TICK      (0x08U)
#define HW_LATENCY_REG_OUTPUT_FIRST_TICK     (0x0CU)
#define HW_LATENCY_REG_OUTPUT_LAST_TICK      (0x10U)
#define HW_LATENCY_REG_EXPECTED_OUTPUT_BEATS (0x14U)
#define HW_LATENCY_CONTROL_CLEAR (0x1U)
#define HW_LATENCY_CONTROL_ARM   (0x2U)
#endif

typedef enum {
    WAIT_BATCH_HEADER,  /* prefix + IMGS header */
    SEND_HDR_ACK,       /* header parsed, "ACK"+size not yet queued for TX */
    WAIT_MARKER,        /* 1-byte marker (image / stop) */
    WAIT_PIXELS,        /* accumulating one frame into its ring slot */
    WAIT_STOP_DRAIN     /* stop received; waiting for all results to be sent */
} conn_state_t;

typedef struct {
    conn_state_t state;

    uint32_t header_received;
    u8 header_buf[HDR_TOTAL_BYTES];

    /* Fixed for the whole session (validated against the NETWORK_* sizes). */
    uint32_t expected_input_bytes;
    uint32_t expected_output_bytes;

    uint32_t input_bytes_received;  /* progress inside the slot being filled */
    uint32_t tx_offset;             /* progress inside the result being sent */

    /* Unconsumed RX data. rx_p is the head of a pbuf chain, rx_off the offset
     * into rx_p->payload. Held across calls while the ring is full so that
     * tcp_recved() (and therefore the TCP window) throttles the client. */
    struct pbuf *rx_p;
    uint32_t rx_off;

    bool dead;                      /* protocol error: abort the connection */
} conn_ctx_t;

/* Ring state. All counters are free-running frame counts; slot = count % N.
 *   tx_done <= odma_done <= odma_launched <= idma_started <= rx_done
 * A frame is in the ring from rx_done++ until tx_done++, so the ring is full
 * when rx_done - tx_done == RING_SLOTS. Kept outside conn_ctx_t because
 * in-flight hardware transfers can outlive a dropped connection. */
typedef struct {
    u32 rx_done;         /* frames fully received (READY or later) */
    u32 idma_started;    /* frames whose idma transfer has been launched */
    u32 odma_launched;   /* frames whose odma transfer has been launched */
    u32 odma_done;       /* frames whose class map is in DDR (cache invalid) */
    u32 tx_done;         /* frames whose result was fully queued to TCP */
    bool idma_running;
    uint64_t odma_t0;                       /* launch time of current odma */
    uint64_t t_launch[RING_SLOTS];          /* idma launch time per slot */
    /* statistics */
    uint64_t stat_t0;
    u32 stat_frames;
    u32 stat_rx_stalls;
    u32 stat_max_occ;
} ring_t;

__attribute__((aligned(64))) static u8 g_slots[RING_SLOTS][SLOT_BYTES];
static ring_t g_ring;

static u32 g_tx_chunk_bytes = (u32)TX_CHUNK_BYTES;

/* PL ticks of the session's first frame (input_first, output_first, output_last); sent behind the stop ACK as
 * "HWL" + 3 x u32 BE when valid. Clients that close after the ACK ignore it. */
#define HW_TRAILER_TAG "HWL"
#define HW_TRAILER_BYTES (3U + 3U * 4U)
static u32 g_hwl_ticks[3];
static bool g_hwl_valid;

/* Single active connection, read by process_pending() from the main loop. */
static conn_ctx_t *g_ctx;
static struct tcp_pcb *g_pcb;

/* A stream is running: header accepted (state past the handshake), stop ACK not sent yet. */
static inline bool stream_active(void)
{
    return g_ctx != NULL && g_ctx->state != WAIT_BATCH_HEADER && g_ctx->state != SEND_HDR_ACK;
}

static inline u8 *slot_buf(u32 frame_idx)
{
    return g_slots[frame_idx % RING_SLOTS];
}

#if !ACCEL_LOOPBACK
static inline u32 accel_dma_read(UINTPTR base, u32 offset)
{
    return Xil_In32(base + offset);
}

static inline void accel_dma_write(UINTPTR base, u32 offset, u32 value)
{
    Xil_Out32(base + offset, value);
}

static inline int accel_dma_is_idle(UINTPTR base)
{
    return (accel_dma_read(base, ACCEL_DMA_REG_CTRL) & ACCEL_DMA_CTRL_AP_IDLE) != 0U;
}

/* Program the buffer pointer + batch size (numReps=1) and launch. */
static inline void accel_dma_start(UINTPTR base, UINTPTR buf_addr)
{
    accel_dma_write(base, ACCEL_DMA_REG_POINTER, (u32)buf_addr);
    accel_dma_write(base, ACCEL_DMA_REG_NUMREPS, 1U);
    accel_dma_write(base, ACCEL_DMA_REG_CTRL, ACCEL_DMA_CTRL_AP_START);
}

#if MONITOR_HW_LATENCY
static void hw_latency_arm(void)
{
    Xil_Out32((UINTPTR)HW_LATENCY_BASEADDR + HW_LATENCY_REG_CONTROL, HW_LATENCY_CONTROL_CLEAR);
    Xil_Out32((UINTPTR)HW_LATENCY_BASEADDR + HW_LATENCY_REG_EXPECTED_OUTPUT_BEATS, (u32)NETWORK_OUTPUT_BYTES);
    Xil_Out32((UINTPTR)HW_LATENCY_BASEADDR + HW_LATENCY_REG_CONTROL, HW_LATENCY_CONTROL_ARM);
}

static void hw_latency_capture(void)
{
    g_hwl_ticks[0] = Xil_In32((UINTPTR)HW_LATENCY_BASEADDR + HW_LATENCY_REG_INPUT_FIRST_TICK);
    g_hwl_ticks[1] = Xil_In32((UINTPTR)HW_LATENCY_BASEADDR + HW_LATENCY_REG_OUTPUT_FIRST_TICK);
    g_hwl_ticks[2] = Xil_In32((UINTPTR)HW_LATENCY_BASEADDR + HW_LATENCY_REG_OUTPUT_LAST_TICK);
    g_hwl_valid = true;
}
#endif /* MONITOR_HW_LATENCY */
#endif /* !ACCEL_LOOPBACK */

void set_verbosity(int v)
{
    if (v <= 0) {
        g_log_level = 3;
    } else if (v == 1) {
        g_log_level = 1;
    } else if (v == 2 || v == 3) {
        g_log_level = v;
    } else {
        g_log_level = 1;
    }
}

void set_chunk_sizes(u32 tx_chunk_bytes, u32 rx_chunk_max_bytes)
{
    (void)rx_chunk_max_bytes; /* kept for API compatibility; RX is not chunked */
    if (tx_chunk_bytes != 0U) {
        g_tx_chunk_bytes = tx_chunk_bytes;
    }
}

typedef struct {
    u32 payload_length;
    u32 width;
    u32 height;
} batch_hdr_t;

static int parse_batch_header(const u8 *buf, u32 len, batch_hdr_t *out)
{
    u32 be_val;
    if (!buf || !out || len < BATCH_HDR_SIZE_BYTES) {
        return 0;
    }
    if (memcmp(buf, BATCH_HDR_MAGIC, 4) != 0) {
        return 0;
    }
    memcpy(&be_val, buf + 4, 4);  out->payload_length = ntohl(be_val);
    memcpy(&be_val, buf + 8, 4);  out->width           = ntohl(be_val);
    memcpy(&be_val, buf + 12, 4); out->height          = ntohl(be_val);
    return 1;
}

void print_app_header()
{
#if (LWIP_IPV6==0)
	LOG_L2("\n\r\n\r-----lwIP TCP streaming server ------\n\r");
#else
    LOG_L2("\n\r\n\r-----lwIPv6 TCP streaming server ------\n\r");
#endif
    LOG_L2("Frames are streamed through a %u-slot ring and the FINN accelerator (idma0/odma0)\n\r",
           (unsigned)RING_SLOTS);
}

/* ------------------------------------------------------------------ */
/* Ring helpers                                                        */
/* ------------------------------------------------------------------ */

static inline bool ring_has_free_slot(void)
{
    return (g_ring.rx_done - g_ring.tx_done) < RING_SLOTS;
}

/* Hardware still owns (or is about to touch) at least one slot. */
static inline bool ring_hw_busy(void)
{
    return g_ring.idma_running || (g_ring.odma_done != g_ring.idma_started);
}

/* Start of a session: zero the counters. Hardware is idle here (accept
 * refuses connections while it is busy). Reading each control register once
 * clears any stale clear-on-read ap_done left by an earlier aborted run. */
static void ring_reset(void)
{
    memset(&g_ring, 0, sizeof(g_ring));
    g_hwl_valid = false;
#if !ACCEL_LOOPBACK
    (void)accel_dma_read((UINTPTR)IDMA0_BASEADDR, ACCEL_DMA_REG_CTRL);
    (void)accel_dma_read((UINTPTR)ODMA0_BASEADDR, ACCEL_DMA_REG_CTRL);
#if MONITOR_HW_LATENCY
    hw_latency_arm();
#endif
#endif
}

/* Connection lost: drop frames that never reached the hardware, let the
 * in-flight ones finish (hw_step keeps running without a connection). */
static void ring_abandon(void)
{
    g_ring.rx_done = g_ring.idma_started;
}

static void note_frame_done(u32 slot_idx)
{
#if MONITOR_DMA
    ring_t *r = &g_ring;
    uint64_t now = timer_get_count();

    r->stat_frames++;
    if (r->stat_frames >= STATS_EVERY) {
        uint64_t freq = timer_get_freq_hz();
        uint64_t window_us = (now - r->stat_t0) * 1000000ULL / freq;
        uint64_t latency_us = (now - r->t_launch[slot_idx]) * 1000000ULL / freq;
        unsigned long per_frame_us = (unsigned long)(window_us / r->stat_frames);
        unsigned long fps_x10 = per_frame_us ? (unsigned long)(10000000UL / per_frame_us) : 0UL;

        LOG_L3("STREAM: %lu frames, %lu us/frame (%lu.%lu fps), latency %lu us, "
               "ring max occupancy %lu/%lu, rx stalls %lu\r\n",
               (unsigned long)r->stat_frames, per_frame_us, fps_x10 / 10UL, fps_x10 % 10UL,
               (unsigned long)latency_us, (unsigned long)r->stat_max_occ,
               (unsigned long)RING_SLOTS, (unsigned long)r->stat_rx_stalls);

        r->stat_t0 = now;
        r->stat_frames = 0;
        r->stat_max_occ = 0;
        r->stat_rx_stalls = 0;
    }
#else
    (void)slot_idx;
#endif
}

/* ------------------------------------------------------------------ */
/* Accelerator stage: non-blocking, one poll per main-loop pass        */
/* ------------------------------------------------------------------ */

static void hw_step(void)
{
    ring_t *r = &g_ring;

#if ACCEL_LOOPBACK
    if (r->idma_started < r->rx_done) {
        u32 s = r->idma_started % RING_SLOTS;
        r->t_launch[s] = timer_get_count();
        if (r->stat_t0 == 0) r->stat_t0 = r->t_launch[s];
        r->idma_started++;
        r->odma_launched++;
        r->odma_done++;
        note_frame_done(s);
    }
#else
    /* 1. odma completion. ap_done is clear-on-read: read once, test once. */
    if (r->odma_launched != r->odma_done) {
        u32 ctrl = accel_dma_read((UINTPTR)ODMA0_BASEADDR, ACCEL_DMA_REG_CTRL);
        if (ctrl & ACCEL_DMA_CTRL_AP_DONE) {
            u32 s = r->odma_done % RING_SLOTS;
            Xil_DCacheInvalidateRange((UINTPTR)g_slots[s], NETWORK_OUTPUT_BYTES);
            r->odma_done++;
#if MONITOR_HW_LATENCY
            if (r->odma_done == 1U) {
                hw_latency_capture();
            }
#endif
            note_frame_done(s);
        } else if ((timer_get_count() - r->odma_t0) * 1000000ULL / timer_get_freq_hz()
                   > ACCEL_TIMEOUT_US) {
            LOG_ERR("ERROR: odma timeout (frame %lu, ctrl=0x%08lx, idma ctrl=0x%08lx)\r\n",
                    (unsigned long)r->odma_done, (unsigned long)ctrl,
                    (unsigned long)accel_dma_read((UINTPTR)IDMA0_BASEADDR, ACCEL_DMA_REG_CTRL));
            r->odma_t0 = timer_get_count(); /* re-arm: log again after another timeout */
        }
    }

    /* 2. idma completion (idle again). */
    if (r->idma_running && accel_dma_is_idle((UINTPTR)IDMA0_BASEADDR)) {
        r->idma_running = false;
    }

    /* 3. Launch. idma takes the next READY slot as soon as it is idle; odma
     * runs one frame at a time, in frame order, and is armed together with
     * (and before) the idma of the same frame as in the reference driver. */
    bool launch_idma = !r->idma_running && (r->idma_started < r->rx_done);
    u32 odma_target = r->idma_started + (launch_idma ? 1U : 0U);

    if (launch_idma) {
        /* Push the frame the CPU just wrote out of the data cache. */
        Xil_DCacheFlushRange((UINTPTR)slot_buf(r->idma_started), NETWORK_INPUT_BYTES);
    }

    if (r->odma_launched == r->odma_done && r->odma_launched < odma_target) {
        /* In place: odma overwrites the slot idma reads. Safe because output
         * pixel p cannot be produced before input pixel p was consumed. */
        accel_dma_start((UINTPTR)ODMA0_BASEADDR, (UINTPTR)slot_buf(r->odma_launched));
        r->odma_t0 = timer_get_count();
        r->odma_launched++;
    }

    if (launch_idma) {
        u32 s = r->idma_started % RING_SLOTS;
        accel_dma_start((UINTPTR)IDMA0_BASEADDR, (UINTPTR)g_slots[s]);
        r->t_launch[s] = timer_get_count();
        if (r->stat_t0 == 0) r->stat_t0 = r->t_launch[s];
        r->idma_started++;
        r->idma_running = true;
    }
#endif /* ACCEL_LOOPBACK */
}

/* ------------------------------------------------------------------ */
/* RX: parse the TCP byte stream into ring slots                       */
/* ------------------------------------------------------------------ */

static bool send_hdr_ack(struct tcp_pcb *tpcb, conn_ctx_t *ctx)
{
    u8 ack_buf[BATCH_ACK_SIZE_BYTES];
    u32 be_out_bytes = htonl(ctx->expected_output_bytes);

    if (tcp_sndbuf(tpcb) < BATCH_ACK_SIZE_BYTES) {
        return false;
    }
    memcpy(ack_buf, UNIT_ACK, UNIT_ACK_SIZE_BYTES);
    memcpy(ack_buf + UNIT_ACK_SIZE_BYTES, &be_out_bytes, 4);
    if (tcp_write(tpcb, ack_buf, sizeof(ack_buf), TCP_WRITE_FLAG_COPY) != ERR_OK) {
        return false;
    }
    tcp_output(tpcb);
    DEBUG_PRINT("ACK+output_size sent to PC (header)\r\n");
    return true;
}

/* Consume as much of [data, data+len) as the state machine can take right
 * now. Returns the number of bytes consumed; fewer than len means the parser
 * is blocked (ring full, waiting for stop drain / header ACK) or ctx->dead
 * was set. */
static u32 rx_parse(conn_ctx_t *ctx, struct tcp_pcb *tpcb, const u8 *data, u32 len)
{
    const u32 start_len = len;
    ring_t *r = &g_ring;

    while (len > 0) {
        switch (ctx->state) {

        case WAIT_BATCH_HEADER: {
            u32 n = MIN(len, HDR_TOTAL_BYTES - ctx->header_received);
            memcpy(ctx->header_buf + ctx->header_received, data, n);
            ctx->header_received += n;
            data += n; len -= n;

            if (ctx->header_received == HDR_TOTAL_BYTES) {
                batch_hdr_t hdr;
                if (!parse_batch_header(ctx->header_buf + HDR_PREFIX_BYTES,
                                        BATCH_HDR_SIZE_BYTES, &hdr)) {
                    LOG_ERR("ERROR: not an IMGS stream header (bad magic/size)\r\n");
                    ctx->dead = true;
                    return start_len - len;
                }
                if (hdr.payload_length != NETWORK_INPUT_BYTES) {
                    LOG_ERR("ERROR: payload_length=%u, server requires exactly %u bytes (%ux%u image)\r\n",
                            (unsigned)hdr.payload_length, (unsigned)NETWORK_INPUT_BYTES,
                            (unsigned)IMAGE_W, (unsigned)IMAGE_H);
                    ctx->dead = true;
                    return start_len - len;
                }
                ctx->expected_input_bytes = NETWORK_INPUT_BYTES;
                ctx->expected_output_bytes = NETWORK_OUTPUT_BYTES;
                ctx->input_bytes_received = 0;
                ctx->tx_offset = 0;
                ring_reset();
                LOG_L3("Received IMGS header: %luB in / %luB out per frame (w=%lu h=%lu)\r\n",
                       (unsigned long)ctx->expected_input_bytes,
                       (unsigned long)ctx->expected_output_bytes,
                       (unsigned long)hdr.width, (unsigned long)hdr.height);
                ctx->state = SEND_HDR_ACK;
            }
            break;
        }

        case SEND_HDR_ACK:
            if (!send_hdr_ack(tpcb, ctx)) {
                return start_len - len;   /* retried from process_pending */
            }
            ctx->state = WAIT_MARKER;
            break;

        case WAIT_MARKER: {
            u8 marker = data[0];
            if (marker == IMG_MARKER_STOP) {
                data += 1; len -= 1;
                LOG_L2("STOP received; draining %lu frame(s)\r\n",
                       (unsigned long)(r->rx_done - r->tx_done));
                ctx->state = WAIT_STOP_DRAIN;
            } else if (marker == IMG_MARKER_IMAGE) {
                if (!ring_has_free_slot()) {
                    /* Backpressure: leave the marker (and everything behind
                     * it) unconsumed and unacknowledged to TCP. */
                    r->stat_rx_stalls++;
                    return start_len - len;
                }
                data += 1; len -= 1;
                ctx->input_bytes_received = 0;
                ctx->state = WAIT_PIXELS;
            } else {
                LOG_ERR("ERROR: unknown marker byte 0x%02x, aborting connection\r\n", (unsigned)marker);
                ctx->dead = true;
                return start_len - len;
            }
            break;
        }

        case WAIT_PIXELS: {
            u32 to_copy = MIN(len, ctx->expected_input_bytes - ctx->input_bytes_received);
            memcpy(slot_buf(r->rx_done) + ctx->input_bytes_received, data, to_copy);
            ctx->input_bytes_received += to_copy;
            data += to_copy; len -= to_copy;

            if (ctx->input_bytes_received >= ctx->expected_input_bytes) {
                r->rx_done++;               /* slot becomes READY */
                {
                    u32 occ = r->rx_done - r->tx_done;
                    if (occ > r->stat_max_occ) r->stat_max_occ = occ;
                }
                ctx->input_bytes_received = 0;
                ctx->state = WAIT_MARKER;
            }
            break;
        }

        case WAIT_STOP_DRAIN:
        default:
            /* Nothing may follow a stop until the ACK went out. */
            return start_len - len;
        }
    }
    return start_len - len;
}

/* Feed held pbuf data to the parser; release pbufs (and acknowledge their
 * bytes to TCP) only as they are actually consumed. */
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

        /* p fully consumed: drop it, keep the rest of the chain alive. */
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
/* TX: send finished class maps in frame order                         */
/* ------------------------------------------------------------------ */

static void tx_pump(struct tcp_pcb *tpcb, conn_ctx_t *ctx)
{
    ring_t *r = &g_ring;
    bool wrote = false;

    while (r->tx_done != r->odma_done) {
        uint32_t remaining = ctx->expected_output_bytes - ctx->tx_offset;
        uint32_t len = MIN(remaining, MIN((uint32_t)g_tx_chunk_bytes, (uint32_t)tcp_sndbuf(tpcb)));
        if (len == 0U) {
            break;
        }
        if (tcp_write(tpcb, slot_buf(r->tx_done) + ctx->tx_offset, len, TCP_WRITE_FLAG_COPY) != ERR_OK) {
            break;                          /* ERR_MEM: retry next pass */
        }
        wrote = true;
        ctx->tx_offset += len;
        if (ctx->tx_offset >= ctx->expected_output_bytes) {
            /* Data was copied into the TCP queue: the slot is FREE again. */
            ctx->tx_offset = 0;
            r->tx_done++;
        }
    }
    if (wrote) {
        tcp_output(tpcb);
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
        ring_abandon();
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

    /* Queue behind any data still held back by backpressure. */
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
    tx_pump(tpcb, ctx);
    return ERR_OK;
}

static void err_callback(void *arg, err_t err)
{
    /* The pcb is already freed by lwIP when this fires. */
    (void)err;
    conn_teardown(NULL, (conn_ctx_t *)arg, 1);
}

/* Called every main-loop iteration, outside any lwIP callback. */
void process_pending(void)
{
    conn_ctx_t *ctx;
    struct tcp_pcb *tpcb;

    hw_step();

    ctx = g_ctx;
    tpcb = g_pcb;
    if (!ctx || !tpcb) {
        return;
    }

    tx_pump(tpcb, ctx);

    /* Header ACK that did not fit into the send queue earlier. */
    if (ctx->state == SEND_HDR_ACK && send_hdr_ack(tpcb, ctx)) {
        ctx->state = WAIT_MARKER;
    }

    /* Stop: all results out -> "ACK", then accept a new header. */
    if (ctx->state == WAIT_STOP_DRAIN && g_ring.tx_done == g_ring.rx_done) {
        u8 ack_buf[UNIT_ACK_SIZE_BYTES + HW_TRAILER_BYTES];
        u32 ack_len = UNIT_ACK_SIZE_BYTES;

        memcpy(ack_buf, UNIT_ACK, UNIT_ACK_SIZE_BYTES);
        if (g_hwl_valid) {              /* optional trailer */
            memcpy(ack_buf + ack_len, HW_TRAILER_TAG, 3U);
            for (u32 i = 0; i < 3U; i++) {
                u32 be = htonl(g_hwl_ticks[i]);
                memcpy(ack_buf + ack_len + 3U + 4U * i, &be, 4U);
            }
            ack_len += HW_TRAILER_BYTES;
        }
        if (tcp_sndbuf(tpcb) >= ack_len &&
            tcp_write(tpcb, ack_buf, ack_len, TCP_WRITE_FLAG_COPY) == ERR_OK) {
            tcp_output(tpcb);
            LOG_L3("Session done (%lu frame(s))\r\n", (unsigned long)g_ring.tx_done);
            ctx->state = WAIT_BATCH_HEADER;
            ctx->header_received = 0;
            memset(ctx->header_buf, 0, sizeof(ctx->header_buf));
            ctx->expected_input_bytes = 0;
            ctx->expected_output_bytes = 0;
            ctx->input_bytes_received = 0;
            ctx->tx_offset = 0;
        }
    }

    /* Resume parsing: a slot may have freed up, the header ACK may now fit,
     * or a new session header may be waiting behind a stop. */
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

    if (g_ctx || ring_hw_busy()) {
        LOG_ERR("Refusing connection: previous session still active\r\n");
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

    LOG_L2("Connection accepted\r\n");
    return ERR_OK;
}

int start_application()
{
	struct tcp_pcb *pcb;
	err_t err;
	unsigned port = 7;

	pcb = tcp_new_ip_type(IPADDR_TYPE_ANY);
	if (!pcb) {
        DEBUG_PRINT("Error creating PCB. Out of Memory\n\r");
		return -1;
	}

	err = tcp_bind(pcb, IP_ANY_TYPE, port);
	if (err != ERR_OK) {
        DEBUG_PRINT("Unable to bind to port %d: err = %d\n\r", port, err);
		return -2;
	}

	tcp_arg(pcb, NULL);

	pcb = tcp_listen(pcb);
	if (!pcb) {
        DEBUG_PRINT("Out of memory while tcp_listen\n\r");
		return -3;
	}

	tcp_accept(pcb, accept_callback);

    LOG_L2("TCP streaming server started @ port %d\n\r", port);

	return 0;
}
