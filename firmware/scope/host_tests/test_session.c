//----------------------------------------------------------------------------------------------------------------------------------
// Session / handler tests for pc_cmds.c against mock_hal.c. Host build: make -C firmware/scope/host_tests test
//
// Protocol 1.3: shared control with the UI (docs/protocol.md section 14, docs/plans/collaborative-mode.md).
//----------------------------------------------------------------------------------------------------------------------------------

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "pc_cmds.h"
#include "cap_stage.h"
#include "gen_pat.h"
#include "mock_hal.h"
#include "disp_rate.h"
#include "ui_fmt.h"
#include "ui_eye.h"
#include "test_util.h"

static pc_session S;
static uint16_t   next_seq = 1;

//Decoded response
typedef struct
{
  int       ok;            //frame valid (magic, CRCs, RESPONSE flag)
  pc_header h;
  uint8_t  *p;
  uint32_t  len;
} resp_t;

static resp_t decode(const mock_resp *r)
{
  resp_t d;

  memset(&d, 0, sizeof(d));

  if(r->len < 16 || !pc_header_valid(r->data))
    return d;

  pc_header_decode(r->data, &d.h);
  d.p   = r->data + 16;
  d.len = d.h.len;

  if(r->len != PC_FRAME_SIZE(d.h.len))
    return d;

  if(d.h.len && pc_crc32(d.p, d.h.len) != pc_get_u32(d.p + d.h.len))
    return d;

  d.ok = (d.h.flags == PC_FLAG_RESPONSE) && (d.h.proto_major == 1);
  return d;
}

static void push_frame(uint16_t cmd, uint16_t seq, const void *payload, uint32_t len)
{
  static uint8_t f[600];

  memcpy(f + 16, payload, len);
  mock_rx_push(f, pc_frame_finish(f, cmd, seq, 0, 0, len));
}

//Response with this seq among the captured ones, or NULL
static int find_resp(uint16_t seq, resp_t *out)
{
  uint32_t j;

  for(j=0;j<mock_nresps;j++)
  {
    resp_t d = decode(&mock_resps[j]);

    if(d.ok && d.h.seq == seq)
    {
      *out = d;
      return 1;
    }
  }

  return 0;
}

//Send one request, poll until a response with that seq appears (or give up)
static resp_t req_ctx(uint16_t cmd, const void *payload, uint32_t len, int ctx)
{
  uint16_t seq = next_seq++;
  resp_t d;
  int i;

  mock_clear_resps();
  push_frame(cmd, seq, payload, len);

  for(i=0;i<50;i++)
  {
    pc_poll(&S, ctx);

    if(find_resp(seq, &d))
      return d;

    mock.now += 1;
  }

  {
    static uint8_t zero[70000];
    resp_t none;
    memset(&none, 0, sizeof(none));
    none.p = zero;
    none.h.status = 0xEEEE;
    t_checks++; t_failures++;
    printf("FAIL: no response to cmd 0x%04x seq %u\n", cmd, seq);
    return none;
  }
}

static resp_t req(uint16_t cmd, const void *payload, uint32_t len)
{
  return req_ctx(cmd, payload, len, PC_CTX_MAIN);
}

//Fresh session; the main loop has run its first passes (not STARTING)
static void setup(uint16_t version)
{
  mock_reset(version);
  pc_session_init(&S);
  next_seq = 1;
  pc_poll(&S, PC_CTX_MAIN);
  mock.now += 30;
  pc_poll(&S, PC_CTX_MAIN);
}

static void set_trigger(uint16_t mask, uint8_t src, uint8_t edge, uint8_t level, uint8_t mode,
                        uint32_t pre, uint32_t total, uint32_t hold, uint32_t ato, resp_t *out)
{
  uint8_t p[24];

  memset(p, 0, sizeof(p));
  pc_put_u16(p, mask); p[2] = src; p[3] = edge; p[4] = level; p[5] = mode;
  pc_put_u32(p + 8, pre); pc_put_u32(p + 12, total); pc_put_u32(p + 16, hold); pc_put_u32(p + 20, ato);
  *out = req(PC_CMD_SET_TRIGGER, p, 24);
}

//One UI capture through the hooks the 1.00o5 code calls: fpga_do_conversion (its sampling reset calls the 1.30 ring hook
//first, fpga_bus.c), 0x14 read, readout done
static void ui_capture(uint16_t addr)
{
  pc_ring_pre_reset(&S);
  pc_ui_capture_start(&S);
  mock.ui_armed = 1;
  pc_ui_capture_addr(&S, addr);
  pc_ui_capture_done(&S);
  mock.ui_armed = 0;
}

static resp_t status(void)
{
  return req(PC_CMD_GET_STATUS, 0, 0);
}

static resp_t wait_done(uint32_t ms)
{
  uint8_t w[4];

  pc_put_u32(w, ms);
  return req(PC_CMD_WAIT, w, 4);
}

//----------------------------------------------------------------------------------------------------------------------------------

static void test_info(void)
{
  resp_t r;
  uint32_t caps;
  const uint32_t fixed = PC_CAP_PROG_TRIGGER_POS | PC_CAP_GENERATOR | PC_CAP_EXT_TRIGGER | PC_CAP_DECIM | PC_CAP_FIR |
                         PC_CAP_SEQ | PC_CAP_ENC_CHECK | PC_CAP_CAPTURE_STAGES | PC_CAP_ENTER_FEL | PC_CAP_SHARED_MODE |
                         PC_CAP_SD_SECTORS | PC_CAP_SCREENSHOT | PC_CAP_HOLDOFF | PC_CAP_TRIG_TYPES;   //1.26: 0x153C

  setup(PC_FW_FPGA_VERSION);
  r = req(PC_CMD_GET_INFO, 0, 0);
  T_TRUE(r.ok); T_EQ(r.h.status, 0); T_EQ(r.len, PC_INFO_LEN);
  T_EQ(r.p[0], 1); T_EQ(r.p[1], 42); T_EQ(pc_get_u16(r.p + 2), 512); T_EQ(pc_get_u32(r.p + 4), 66560);
  T_EQ(pc_get_u16(r.p + 8), PC_FW_FPGA_VERSION); T_EQ(r.p[10], 2); T_EQ(pc_get_u16(r.p + 12), 8192);
  caps = pc_get_u32(r.p + 20);
  //The capability word is the firmware's (PC_FW_FPGA_VERSION), never derived from the version word read
  T_EQ(caps & fixed, fixed);
  T_EQ(caps & PC_CAP_READ_LAG_UNVERIFIED, PC_CAP_READ_LAG_UNVERIFIED);                //BENCH: T3 still open
  T_EQ(caps & PC_CAP_INTERLEAVE_UNVERIFIED, 0);                                       //the mock's boot 0x33: convention 1
  T_EQ(caps & (PC_CAP_TRIG_BOTH_CORES | PC_CAP_DEVICE_AVERAGE), 0);                  //planned, never built
  T_EQ(caps & (1u << 9), 0);                                                         //reserved (LIVE_READ, retired)
  T_EQ(caps & PC_CAP_UI_CONTROL, PC_CAP_UI_CONTROL);                                  //1.33: GET_VIEW / SET_VIEW
  T_EQ(caps & PC_CAP_UI_DISPLAY, PC_CAP_UI_DISPLAY);                                  //1.34: GET/SET_DISPLAY, CARDS
  T_EQ(caps & PC_CAP_CANFD_EYE, PC_CAP_CANFD_EYE);                                    //canfd-p4: EYE_* (no minor of its own)
  T_EQ(caps & PC_CAP_REBOOT, PC_CAP_REBOOT);                                          //1.36: REBOOT
  T_EQ(caps & 0x0F000000u, 0);                                                        //bits 24-27 reserved
  T_EQ(pc_get_u32(r.p + 24), 200000000); T_EQ(pc_get_u16(r.p + 28), 16382); T_EQ(pc_get_u16(r.p + 30), 80);
  T_EQ(r.p[32], 0); T_EQ(r.p[35], 0);
  T_STR((char *)r.p + 36, PC_FW_VERSION);
  T_EQ(pc_get_u16(r.p + 72), 800);
  //1.25: the bitstream this firmware is built for, and no mismatch
  T_EQ(pc_get_u16(r.p + 76), PC_FW_FPGA_VERSION); T_EQ(r.p[78], 0); T_EQ(r.p[79], 0);
  r = req(PC_CMD_GET_HEALTH, 0, 0);
  T_EQ(r.len, PC_HEALTH_LEN); T_EQ(r.p[0], 3); T_EQ(pc_get_u16(r.p + 2), PC_HEALTH_LEN);
  T_EQ(pc_get_u16(r.p + 124), PC_FW_FPGA_VERSION); T_EQ(r.p[126], 0); T_EQ(r.p[127], 0);
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(mock.arms, 1);

  //Any other bitstream (older, newer, stock, EF2, unknown): the same geometry and caps on the wire, the mismatch flagged
  //in GET_INFO and GET_HEALTH, every acquisition and configuration command refused with one clear status, and the link,
  //the diagnostics readers, the card, the screen and FEL still answering (the notice screen on the scope says what to do)
  {
    static const uint16_t other[] = { 0x1432, 0x1532, 0x153A, 0x153B, 0x153C, 0x153D, 0x153E, 0x1632, 0x9999 };
    uint32_t i;

    for(i=0;i<sizeof(other) / sizeof(other[0]);i++)
    {
      uint8_t p[4] = { 1, 0, 0, 0 };

      setup(other[i]);
      T_EQ(S.var.mismatch, 1);
      r = req(PC_CMD_GET_INFO, 0, 0);
      T_EQ(r.h.status, 0); T_EQ(r.len, PC_INFO_LEN);
      T_EQ(pc_get_u16(r.p + 8), other[i]); T_EQ(r.p[10], 2); T_EQ(pc_get_u16(r.p + 12), 8192);
      T_EQ(pc_get_u32(r.p + 20) & fixed, fixed);
      T_EQ(pc_get_u16(r.p + 76), PC_FW_FPGA_VERSION); T_EQ(r.p[78], PC_FPGA_F_MISMATCH);
      r = req(PC_CMD_GET_HEALTH, 0, 0);
      T_EQ(r.h.status, 0); T_EQ(r.p[126], PC_FPGA_F_MISMATCH);
      r = req(PC_CMD_PING, "x", 1);                 T_EQ(r.h.status, PC_OK);
      r = req(PC_CMD_GET_STATUS, 0, 0);             T_EQ(r.h.status, PC_OK);
      r = req(PC_CMD_GET_LINK_STATS, 0, 0);         T_EQ(r.h.status, PC_OK);
      r = req(PC_CMD_GET_EVENT_LOG, 0, 0);          T_EQ(r.h.status, PC_OK);
      r = req(PC_CMD_GET_CAL, "\0", 1);             T_EQ(r.h.status, PC_OK);
      r = req(PC_CMD_SD_INFO, "\0", 1);             T_EQ(r.h.status, PC_OK);
      r = req(PC_CMD_READ_SCREEN, "\0\0\1\0", 4);  T_EQ(r.h.status, PC_OK);
      r = req(PC_CMD_SET_REMOTE, p, 4);
      T_EQ(r.h.status, PC_E_UNSUPPORTED); T_EQ(pc_get_u16(r.p), PC_UNSUP_FPGA_MISMATCH);
      r = req(PC_CMD_GET_CHANNEL, "\0", 1);         T_EQ(r.h.status, PC_E_UNSUPPORTED);
      r = req(PC_CMD_GET_TRIGGER, 0, 0);            T_EQ(r.h.status, PC_E_UNSUPPORTED);
      r = req(PC_CMD_GET_DECIM, 0, 0);              T_EQ(r.h.status, PC_E_UNSUPPORTED);
      r = req(PC_CMD_ARM, 0, 0);
      T_EQ(r.h.status, PC_E_UNSUPPORTED); T_EQ(pc_get_u16(r.p), PC_UNSUP_FPGA_MISMATCH); T_EQ(mock.arms, 0);
      T_EQ(mock.ext_reads, 0);                                  //0x28 never read on a bitstream the firmware does not know
    }
  }
}

//No ownership: every command works without SET_REMOTE; SET_REMOTE and #LOCAL are compatibility no-ops
static void test_shared_basics(void)
{
  uint8_t p[12];
  resp_t r;

  setup(PC_FW_FPGA_VERSION);
  memset(p, 0, sizeof(p));

  //SET_CHANNEL writes the live UI settings at once (1.2: E_NOT_REMOTE)
  p[0] = 0; p[1] = PC_CH_RANGE; p[3] = 3;
  r = req(PC_CMD_SET_CHANNEL, p, 12);
  T_EQ(r.h.status, 0); T_EQ(r.p[2], 3); T_EQ(mock.ch[0].range, 3); T_EQ(mock.ch_writes, 1);

  r = req(PC_CMD_GET_CHANNEL, "\1", 1);
  T_EQ(r.h.status, 0); T_EQ(r.len, 24); T_EQ(r.p[0], 1); T_EQ(r.p[2], 5); T_EQ(r.p[3], 5);
  T_EQ(pc_get_u16(r.p + 10), 1050); T_EQ(pc_get_u16(r.p + 12), 1050);
  //uv_per_lsb_q8 = 3800000 * 200 * 10 / 8192 = 927734.375 -> 927734
  T_EQ(pc_get_u32(r.p + 16), 927734); T_EQ((int32_t)pc_get_u32(r.p + 20), 128 * 256);

  r = req(PC_CMD_GET_TIMEBASE, 0, 0);
  T_EQ(r.p[0], 24); T_EQ(pc_get_u32(r.p + 4), 19); T_EQ(pc_get_u32(r.p + 8), 10000000); T_EQ(pc_get_u32(r.p + 12), 100000);

  //Settings changed by the user on the touch screen are what GET_* return
  mock.tb.timeperdiv = 21;
  r = req(PC_CMD_GET_TIMEBASE, 0, 0);
  T_EQ(r.p[0], 21);

  r = req(0x7777, 0, 0);
  T_EQ(r.h.status, PC_E_UNKNOWN_CMD);

  //SET_REMOTE: OK no-op with any action or flags, answers the 1.3 status body
  {
    uint8_t sr[4] = { 1, 0x07, 15, 0 };
    r = req(PC_CMD_SET_REMOTE, sr, 4);
    T_EQ(r.h.status, 0); T_EQ(r.len, PC_STATUS_LEN); T_EQ(r.p[0], PC_SHARED); T_EQ(pc_get_u16(r.p + 20), 0xFFFF); T_EQ(r.p[23], 0);
    sr[0] = 0;
    r = req(PC_CMD_SET_REMOTE, sr, 4);
    T_EQ(r.h.status, 0); T_EQ(r.p[0], PC_SHARED);
    sr[0] = 2;
    r = req(PC_CMD_SET_REMOTE, sr, 4);
    T_EQ(r.h.status, 0);
    T_EQ(mock.run_sets, 0);                                      //no effect on the UI
  }

  //#LOCAL answers #OK and changes nothing
  mock_clear_resps();
  mock_rx_push((const uint8_t *)"#LOCAL\n", 7);
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock_nresps, 1); T_EQ(mock_resps[0].len, 4); T_MEM(mock_resps[0].data, "#OK\n", 4);

  //Not built in this firmware: capability bits are 0 and the commands fail closed
  r = req(PC_CMD_ENTER_FEL, 0, 0);      T_EQ(r.h.status, PC_E_BAD_ARG);   //magic missing; FEL itself in test_fel_reset_stall
  r = req(PC_CMD_ACQUIRE_AVG, 0, 0);    T_EQ(r.h.status, PC_E_UNSUPPORTED);
  r = req(PC_CMD_RETIRED_0206, 0, 0);   T_EQ(r.h.status, PC_E_UNSUPPORTED);   //was READ_LIVE, retired in 1.27
#if !PC_DEBUG
  r = req(PC_CMD_FORCE, 0, 0);          T_EQ(r.h.status, PC_E_UNSUPPORTED);
  r = req(PC_CMD_DEBUG_FPGA, 0, 0);     T_EQ(r.h.status, PC_E_UNSUPPORTED);
#endif
}

static void test_ascii_ver(void)
{
  setup(PC_FW_FPGA_VERSION);
  mock_clear_resps();
  mock_rx_push((const uint8_t *)"#VER\r\n#FOO\n", 11);
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock_nresps, 2);
  mock_resps[0].data[mock_resps[0].len - 1] = 0;
  T_STR((char *)mock_resps[0].data, "#OK,FNIRSI-1013D-AI,fw=" PC_FW_VERSION ",proto=1.42,fpga=0x153f");
  T_MEM(mock_resps[1].data, "#ERR,UNKNOWN\n", 13);
}

static void test_channel(void)
{
  uint8_t p[12];
  resp_t r;

  setup(PC_FW_FPGA_VERSION);

  memset(p, 0, sizeof(p));
  p[0] = 0; p[1] = PC_CH_RANGE; p[3] = 7;
  r = req(PC_CMD_SET_CHANNEL, p, 12);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 1);
  T_EQ(mock.ch_writes, 0);

  //Range 2, coupling AC, raw PWM 900, invert
  p[1] = PC_CH_RANGE | PC_CH_COUPLING | PC_CH_OFFSET | PC_CH_INVERT; p[3] = 2; p[4] = 1; p[5] = 1; p[7] = 1;
  pc_put_u32(p + 8, 900);
  r = req(PC_CMD_SET_CHANNEL, p, 12);
  T_EQ(r.h.status, 0);
  T_EQ(r.p[2], 2); T_EQ(r.p[4], 1); T_EQ(r.p[5], 1);
  T_EQ(pc_get_u16(r.p + 10), 900); T_EQ((int16_t)pc_get_u16(r.p + 8), 900 - 1020);
  T_EQ(S.settle_pending, 1);

  //PWM outside 0..2000
  p[1] = PC_CH_OFFSET; p[7] = 0; pc_put_u32(p + 8, 5000);
  r = req(PC_CMD_SET_CHANNEL, p, 12);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 3);

  p[0] = 2;
  r = req(PC_CMD_SET_CHANNEL, p, 12);
  T_EQ(r.h.status, PC_E_BAD_ARG);

  //ARM waits out the relay settling (50 ms)
  {
    uint32_t t0 = mock.now;
    r = req(PC_CMD_ARM, 0, 0);
    T_EQ(r.h.status, 0);
    T_TRUE(mock.now - t0 >= 40);
  }
}

static void test_timebase(void)
{
  uint8_t p[8];
  resp_t r;

  setup(PC_FW_FPGA_VERSION);

  memset(p, 0, 8); pc_put_u32(p + 4, 21);
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  T_EQ(r.h.status, 0); T_EQ(r.p[0], 21); T_EQ(pc_get_u32(r.p + 4), 199); T_EQ(pc_get_u32(r.p + 8), 1000000);

  //1.33: 0..8 are the roll time bases (test_view), 9 / 10 only the waveform viewer's
  pc_put_u32(p + 4, 9);
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  T_EQ(r.h.status, PC_E_UNSUPPORTED); T_EQ(pc_get_u16(r.p), 4);
  pc_put_u32(p + 4, 10);
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  T_EQ(r.h.status, PC_E_UNSUPPORTED); T_EQ(pc_get_u16(r.p), 4);
  T_EQ(mock.long_mode, 0); T_EQ(mock.view_sets, 0);

  pc_put_u32(p + 4, 35);
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  T_EQ(r.h.status, PC_E_BAD_ARG);

  //A raw divider above 20 bits is refused (the FPGA compares 20 bits of 0x0D: PC_DIVIDER_MAX); the UI's own table never
  //exceeds it (399,999 at 500 Sa/s; the mock's copy of variables.c's sample_rate_settings below)
  p[0] = 1; pc_put_u32(p + 4, PC_DIVIDER_MAX + 1);
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);
  pc_put_u32(p + 4, 0xFFFFFFFFu);
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  T_EQ(r.h.status, PC_E_BAD_ARG);
  T_EQ(PC_DIVIDER_MAX, 0xFFFFFu);
  {
    uint32_t i, worst = 0;

    for(i=0;i<29;i++)
      if(mock_sr_div(i) > worst)
        worst = mock_sr_div(i);

    T_EQ(worst, 399999); T_TRUE(worst <= PC_DIVIDER_MAX);
  }
  pc_put_u32(p + 4, PC_DIVIDER_MAX);
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  T_EQ(r.h.status, 0); T_EQ(r.p[0], 0xFF); T_EQ(r.p[1], 0xFF); T_EQ(pc_get_u32(r.p + 4), PC_DIVIDER_MAX);
  T_EQ(pc_get_u32(r.p + 8), 190); T_EQ(pc_get_u32(r.p + 12), 0xFFFFFFFFu);    //200 MHz / 2^20 = 190 Sa/s, period clamped

  p[0] = 1; pc_put_u32(p + 4, 4);
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  T_EQ(pc_get_u32(r.p + 8), 40000000); T_EQ(pc_get_u32(r.p + 12), 25000);

  //The raw divider holds until the UI selects a time base again, which writes the table's divider to the FPGA
  mock.tb.timeperdiv = 23; mock.tb.samplerate = 5; mock.tb.divider = 39; mock.fpga_divider = 39;
  r = req(PC_CMD_GET_STATUS, 0, 0);
  r = req(PC_CMD_GET_TIMEBASE, 0, 0);
  T_EQ(r.p[0], 23); T_EQ(pc_get_u32(r.p + 4), 39); T_EQ(S.tb_raw, 0);

  //The same divider again from the UI at another index: the UI's pair is what runs. 39 is a UI rate, which SET_TIMEBASE
  //adopts since row 73 (test_timebase_adopt); the raw path is checked here with adoption off
  mock.tb_adopt = 0;
  p[0] = 1; pc_put_u32(p + 4, 39);
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  T_EQ(r.p[0], 0xFF);
  mock.tb.timeperdiv = 24;
  r = req(PC_CMD_GET_STATUS, 0, 0);
  r = req(PC_CMD_GET_TIMEBASE, 0, 0);
  T_EQ(r.p[0], 24); T_EQ(pc_get_u32(r.p + 4), 39); T_EQ(S.tb_raw, 0);

  //Someone else's 0x0D while a raw divider runs (a logger, a sweep) and back: GET_TIMEBASE says what the FPGA holds, and
  //a UI write of the table's divider at the same index ends the raw divider
  p[0] = 1; pc_put_u32(p + 4, 4);
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  mock.tb.divider = 39;                                         //the table's, as pc_hal_timebase_read gives it
  mock.fpga_divider = 999;
  r = req(PC_CMD_GET_STATUS, 0, 0);
  r = req(PC_CMD_GET_TIMEBASE, 0, 0);
  T_EQ(r.p[0], 0xFF); T_EQ(pc_get_u32(r.p + 4), 999); T_EQ(pc_get_u32(r.p + 8), 200000);
  mock.fpga_divider = 4;
  r = req(PC_CMD_GET_TIMEBASE, 0, 0);
  T_EQ(r.p[0], 0xFF); T_EQ(pc_get_u32(r.p + 4), 4);
  mock.fpga_divider = 39;
  r = req(PC_CMD_GET_STATUS, 0, 0);
  r = req(PC_CMD_GET_TIMEBASE, 0, 0);
  T_EQ(r.p[0], 24); T_EQ(pc_get_u32(r.p + 4), 39); T_EQ(S.tb_raw, 0);
}

static void test_trigger(void)
{
  resp_t r;

  setup(PC_FW_FPGA_VERSION);

  set_trigger(0x3F, 1, 1, 140, 1, 2000, 16000, 0, 0, &r);
  T_EQ(r.h.status, 0);
  T_EQ(r.p[0], 1); T_EQ(r.p[1], 1); T_EQ(r.p[2], 140); T_EQ(r.p[3], 1);
  T_EQ(mock.trg.ui_mode, 2);                                   //protocol normal = UI 2
  T_EQ(pc_get_u32(r.p + 4), 2000); T_EQ(pc_get_u32(r.p + 8), 16000);
  T_EQ(pc_get_u32(r.p + 16), 16000);                           //auto_timeout default = total
  T_EQ(pc_get_u16(r.p + 20), 1000); T_EQ(pc_get_u16(r.p + 22), 8000);

  set_trigger(0x20, 0, 0, 0, 0, 0, 16001, 0, 0, &r);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 5);
  set_trigger(0x20, 0, 0, 0, 0, 0, 16384, 0, 0, &r);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 5);
  set_trigger(0x20, 0, 0, 0, 0, 0, 78, 0, 0, &r);     T_EQ(r.h.status, PC_E_BAD_ARG);
  set_trigger(0x10, 0, 0, 0, 0, 15999, 0, 0, 0, &r);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);
  set_trigger(0x10, 0, 0, 0, 0, 15999 + 1, 0, 0, 0, &r); T_EQ(r.h.status, PC_E_BAD_ARG);   //> total - 2
  set_trigger(0x10, 0, 0, 0, 0, 15998, 0, 0, 0, &r);  T_EQ(r.h.status, 0);
  //1.26: the hold-off is a 0x1B value in 5 ns units (E_UNSUPPORTED detail 6 up to 1.25); each write asks for the clear
  T_EQ(mock.trig_ext_writes, 0);
  set_trigger(0x40, 0, 0, 0, 0, 0, 0, 5, 0, &r);      T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p + 12), 5);
  T_EQ(mock.trig_ext.holdoff, 5); T_EQ(mock.trig_ext.type, 0); T_EQ(mock.trig_ext_writes, 1);
  T_EQ(pc_get_u32(r.p + 44), 5); T_EQ(r.len, PC_TRIGGER_LEN);
  set_trigger(0x40, 0, 0, 0, 0, 0, 0, 0, 0, &r);      T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p + 12), 0);
  T_EQ(mock.trig_ext_writes, 2);
  set_trigger(0x01, 0, 0, 0, 0, 0, 0, 0, 0, &r);      T_EQ(r.h.status, 0); T_EQ(mock.trig_ext_writes, 2);   //no hold-off bit
  set_trigger(0x08, 0, 0, 0, 3, 0, 0, 0, 0, &r);      T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 3);
  set_trigger(0x80, 0, 0, 0, 0, 0, 0, 0, 12345, &r);  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p + 16), 12345);

  set_trigger(0x08, 0, 0, 0, 2, 0, 0, 0, 0, &r);       T_EQ(r.h.status, 0); T_EQ(mock.trg.ui_mode, 1);   //single
}

//1.26 (fw-c5, FPGA 0x153C): SET_TRIGGER2 / GET_TRIGGER, the refusals, the hold-off through both commands, the status
//bytes of GET_STATUS and the capture's trigger definition in GET_CAPTURE_INFO (docs/protocol.md row 66)
static void set_trigger2(uint8_t type, uint8_t pol, uint8_t flags, uint8_t src, uint32_t n, uint32_t h, uint16_t level,
                         uint16_t level2, uint32_t hold, resp_t *out)
{
  uint8_t p[24];

  memset(p, 0, sizeof(p));
  p[0] = type; p[1] = pol; p[2] = flags; p[3] = src;
  pc_put_u32(p + 4, n); pc_put_u32(p + 8, h); pc_put_u16(p + 12, level); pc_put_u16(p + 14, level2); pc_put_u32(p + 16, hold);
  *out = req(PC_CMD_SET_TRIGGER2, p, 24);
}

static void test_trigger2(void)
{
  resp_t r;
  uint32_t seq0, seq1, writes;

  setup(PC_FW_FPGA_VERSION);

  //Caps bits 2 and 20, features bit 8, GET_STATUS 52 bytes with the status bytes at 48..51 (zero: nothing in flight)
  r = req(PC_CMD_GET_INFO, 0, 0);
  T_EQ(pc_get_u32(r.p + 20) & (PC_CAP_HOLDOFF | PC_CAP_TRIG_TYPES), PC_CAP_HOLDOFF | PC_CAP_TRIG_TYPES);
  r = status();
  T_EQ(r.len, PC_STATUS_LEN); T_EQ(pc_get_u16(r.p + 44) & PC_FEAT_W_TRIG_TYPES, PC_FEAT_W_TRIG_TYPES);
  T_EQ(r.p[48], 0); T_EQ(r.p[49], 0); T_EQ(pc_get_u16(r.p + 50), 0);
  seq0 = pc_get_u32(r.p + 32);

  //At boot the edge type: GET_TRIGGER 52 bytes, 28..51 the SET_TRIGGER2 body that reproduces it
  r = req(PC_CMD_GET_TRIGGER, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_TRIGGER_LEN); T_EQ(pc_get_u32(r.p + 12), 0);
  T_EQ(r.p[28], PC_TRG_T_EDGE); T_EQ(r.p[29], r.p[1]); T_EQ(r.p[30], 0); T_EQ(r.p[31], r.p[0]);
  T_EQ(pc_get_u32(r.p + 32), 0); T_EQ(pc_get_u32(r.p + 36), 0); T_EQ(pc_get_u16(r.p + 40), r.p[2]);
  T_EQ(pc_get_u16(r.p + 42), 0); T_EQ(pc_get_u32(r.p + 44), 0); T_EQ(pc_get_u32(r.p + 48), 0);

  //Pulse width shorter than 1500 samples, negative pulse, CH2, level 140, hold-off 200000 x 5 ns = 1 ms: the edge
  //trigger's registers take source / polarity / level, the extension is written once (with the clear request)
  set_trigger2(PC_TRG_T_PULSE, 1, 0, 1, 1500, 0, 140, 0, 200000, &r);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_TRIGGER_LEN);
  T_EQ(r.p[0], 1); T_EQ(r.p[1], 1); T_EQ(r.p[2], 140); T_EQ(pc_get_u32(r.p + 12), 200000);
  T_EQ(r.p[28], PC_TRG_T_PULSE); T_EQ(r.p[29], 1); T_EQ(r.p[30], 0); T_EQ(r.p[31], 1);
  T_EQ(pc_get_u32(r.p + 32), 1500); T_EQ(pc_get_u32(r.p + 36), 0); T_EQ(pc_get_u16(r.p + 40), 140);
  T_EQ(pc_get_u16(r.p + 42), 0); T_EQ(pc_get_u32(r.p + 44), 200000); T_EQ(pc_get_u32(r.p + 48), 0);
  T_EQ(mock.trg.source, 1); T_EQ(mock.trg.edge, 1); T_EQ(mock.trg.level, 140);
  T_EQ(mock.trig_ext.type, PC_TRG_T_PULSE); T_EQ(mock.trig_ext.flags, 0); T_EQ(mock.trig_ext.n, 1500);
  T_EQ(mock.trig_ext.h, 0); T_EQ(mock.trig_ext.holdoff, 200000); T_EQ(mock.trig_ext_writes, 1);
  r = req(PC_CMD_GET_TRIGGER, 0, 0);
  T_EQ(r.p[28], PC_TRG_T_PULSE); T_EQ(pc_get_u32(r.p + 32), 1500); T_EQ(pc_get_u32(r.p + 12), 200000);

  //Longer than the largest N, positive pulse, CH1 (the generator stays as it was)
  set_trigger2(PC_TRG_T_PULSE, 0, PC_TRG_F_LONGER, 0, 0xFFFFFF, 0, 128, 0, 0, &r);
  T_EQ(r.h.status, 0); T_EQ(r.p[30], PC_TRG_F_LONGER); T_EQ(pc_get_u32(r.p + 32), 0xFFFFFF); T_EQ(mock.trig_ext_writes, 2);
  T_EQ(mock.trig_ext.flags, PC_TRG_F_LONGER);

  //The 3rd rising edge after 100000 idle samples on EXT (the generator shares the pin: switched off as SET_TRIGGER does)
  mock.gen_en = mock.gen_hw_en = 1;
  set_trigger2(PC_TRG_T_NTH, 0, 0, 2, 3, 100000, 128, 0, 0, &r);
  T_EQ(r.h.status, 0); T_EQ(r.p[28], PC_TRG_T_NTH); T_EQ(r.p[31], 2); T_EQ(pc_get_u32(r.p + 32), 3);
  T_EQ(pc_get_u32(r.p + 36), 100000); T_EQ(mock.trg.source, 2); T_EQ(mock.gen_en, 0); T_EQ(mock.trig_ext_writes, 3);
  set_trigger2(PC_TRG_T_NTH, 1, 0, 0, 65535, 0xFFFFFF, 128, 0, 0, &r);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p + 32), 65535); T_EQ(pc_get_u32(r.p + 36), 0xFFFFFF);

  //Timeout: the level held low for 20000 samples
  set_trigger2(PC_TRG_T_TIMEOUT, 1, 0, 0, 20000, 0, 100, 0, 0, &r);
  T_EQ(r.h.status, 0); T_EQ(r.p[28], PC_TRG_T_TIMEOUT); T_EQ(r.p[29], 1); T_EQ(r.p[2], 100); T_EQ(pc_get_u32(r.p + 32), 20000);

  //Back to the edge type
  set_trigger2(PC_TRG_T_EDGE, 0, 0, 0, 0, 0, 128, 0, 0, &r);
  T_EQ(r.h.status, 0); T_EQ(r.p[28], PC_TRG_T_EDGE); T_EQ(mock.trig_ext.type, 0); T_EQ(mock.trig_ext_writes, 6);
  writes = mock.trig_ext_writes;

  //Refusals: E_BAD_ARG, detail = the byte offset of the field; nothing written
  set_trigger2(PC_TRG_T_RUNT, 0, 0, 0, 0, 0, 128, 0, 0, &r);   T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);
  set_trigger2(PC_TRG_T_WINDOW, 0, 0, 0, 0, 0, 128, 0, 0, &r); T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);
  set_trigger2(6, 0, 0, 0, 0, 0, 128, 0, 0, &r);               T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);
  set_trigger2(0xFF, 0, 0, 0, 0, 0, 128, 0, 0, &r);            T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);
  set_trigger2(0, 2, 0, 0, 0, 0, 128, 0, 0, &r);               T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 1);
  set_trigger2(1, 0, PC_TRG_F_RANGE, 0, 10, 0, 128, 0, 0, &r); T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);
  set_trigger2(1, 0, PC_TRG_F_BOTH, 0, 10, 0, 128, 0, 0, &r);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);
  set_trigger2(1, 0, 0x08, 0, 10, 0, 128, 0, 0, &r);           T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);
  set_trigger2(0, 0, PC_TRG_F_LONGER, 0, 0, 0, 128, 0, 0, &r); T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);
  set_trigger2(2, 0, PC_TRG_F_LONGER, 0, 3, 0, 128, 0, 0, &r); T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);
  set_trigger2(0, 0, 0, 4, 0, 0, 128, 0, 0, &r);               T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 3);
  set_trigger2(1, 0, 0, 0, 0, 0, 128, 0, 0, &r);               T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);
  set_trigger2(1, 0, 0, 0, 0x1000000, 0, 128, 0, 0, &r);       T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);
  set_trigger2(1, 0, 0, 0, 10, 1, 128, 0, 0, &r);              T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 8);
  set_trigger2(2, 0, 0, 0, 0, 0, 128, 0, 0, &r);               T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);
  set_trigger2(2, 0, 0, 0, 65536, 0, 128, 0, 0, &r);           T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);
  set_trigger2(2, 0, 0, 0, 3, 0x1000000, 128, 0, 0, &r);       T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 8);
  set_trigger2(3, 0, 0, 0, 0, 0, 128, 0, 0, &r);               T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);
  set_trigger2(3, 0, 0, 0, 10, 5, 128, 0, 0, &r);              T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 8);
  set_trigger2(0, 0, 0, 0, 1, 0, 128, 0, 0, &r);               T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);
  set_trigger2(0, 0, 0, 0, 0, 1, 128, 0, 0, &r);               T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 8);
  set_trigger2(0, 0, 0, 0, 0, 0, 256, 0, 0, &r);               T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 12);
  set_trigger2(0, 0, 0, 0, 0, 0, 128, 1, 0, &r);               T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 14);
  T_EQ(mock.trig_ext_writes, writes); T_EQ(mock.trig_ext.type, 0); T_EQ(mock.trg.source, 0);

  //The old SET_TRIGGER: its hold-off bit writes 0x1B with the type and its parameters kept; its edge is the polarity
  set_trigger2(PC_TRG_T_PULSE, 0, 0, 0, 10, 0, 128, 0, 0, &r);
  T_EQ(r.h.status, 0);
  set_trigger(0x40, 0, 0, 0, 0, 0, 0, 777, 0, &r);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p + 12), 777); T_EQ(r.p[28], PC_TRG_T_PULSE); T_EQ(pc_get_u32(r.p + 32), 10);
  T_EQ(pc_get_u32(r.p + 44), 777); T_EQ(mock.trig_ext.holdoff, 777); T_EQ(mock.trig_ext.type, PC_TRG_T_PULSE);
  T_EQ(mock.trig_ext_writes, writes + 2);
  set_trigger(0x02, 0, 1, 0, 0, 0, 0, 0, 0, &r);
  T_EQ(r.h.status, 0); T_EQ(r.p[1], 1); T_EQ(r.p[29], 1); T_EQ(mock.trig_ext_writes, writes + 2);

  //A pure extension change (the same source / polarity / level) moves settings_seq: the fingerprint carries it
  r = status(); seq0 = pc_get_u32(r.p + 32);
  set_trigger2(PC_TRG_T_TIMEOUT, 1, 0, 0, 10, 0, 128, 0, 777, &r);
  T_EQ(r.h.status, 0);
  r = status(); seq1 = pc_get_u32(r.p + 32);
  T_TRUE(seq1 != seq0);

  //A host capture: ARM zeroes the status bytes, the MAIN polls while it is in flight read 0x37 / 0x34 into GET_STATUS,
  //DONE's GET_CAPTURE_INFO carries the trigger definition the capture was armed with
  set_trigger(0x38, 0, 0, 0, 1, 2000, 16000, 0, 0, &r);
  T_EQ(r.h.status, 0);
  mock.polls_to_trigger = 3; mock.polls_to_done = 4;
  mock.trig_st[0] = 0x10; mock.trig_st[1] = 0x23; mock.trig_st[2] = 0x01; mock.trig_st[3] = 0x09;
  writes = mock.trig_status_reads;
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.p[1], PC_ACQ_ARMED);
  pc_poll(&S, PC_CTX_MAIN);
  r = status();
  T_EQ(r.p[48], 0x10); T_EQ(r.p[49], 0x23); T_EQ(pc_get_u16(r.p + 50), 0x0109);
  T_TRUE(mock.trig_status_reads > writes);
  r = wait_done(100);
  T_EQ(r.h.status, 0); T_EQ(r.p[1], PC_ACQ_DONE);
  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_CAPTURE_INFO_LEN);
  T_EQ(r.p[96], PC_TRG_T_TIMEOUT); T_EQ(r.p[97], 0); T_EQ(pc_get_u16(r.p + 98), 0);
  T_EQ(pc_get_u32(r.p + 100), 10); T_EQ(pc_get_u32(r.p + 104), 0); T_EQ(pc_get_u32(r.p + 108), 777);
  T_EQ(r.p[22], 1); T_EQ(r.p[23], 128);                                       //polarity and level as before
  writes = mock.trig_status_reads;
  r = status();
  T_EQ(mock.trig_status_reads, writes);                                       //nothing in flight: no read
  T_EQ(r.p[48], 0x10);                                                        //the last values stay readable
}

//Host single capture: ARM stops the UI, DONE builds the trace, READ_RAW reads the ring
static void test_capture_and_raw(void)
{
  uint8_t p[16];
  resp_t r;
  uint32_t i, c;

  setup(PC_FW_FPGA_VERSION);
  set_trigger(0x3B, 0, 0, 128, 1, 2000, 16000, 0, 0, &r);   //source edge mode pre total (level unchanged)

  //READ_RAW before any capture with the UI stopped
  mock.ui_run = 0;
  memset(p, 0, 16); p[0] = 1; pc_put_u32(p + 8, 16);
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), 0);
  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(r.h.status, PC_E_STATE);
  mock.ui_run = 1;

  //ARM stops the UI acquisition and writes the latched geometry; run_state SINGLE while armed
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.p[1], PC_ACQ_ARMED); T_EQ(r.p[40], PC_RUN_SINGLE);
  T_EQ(mock.ui_run, 0); T_EQ(mock.last_run_set, 0);
  T_EQ(mock.arm_pre, 1000); T_EQ(mock.arm_total, 8000); T_EQ(mock.arm_auto, 16000); T_EQ(mock.arm_normal, 1);

  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, PC_E_STATE);

  //READ_RAW while the host single is armed
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, PC_E_STATE);

  //WAIT is deferred until DONE; DONE fills the trace buffers so the screen shows the capture
  mock.polls_to_done = 6;
  r = wait_done(1000);
  T_EQ(r.h.status, 0); T_EQ(r.p[1], PC_ACQ_DONE);
  T_EQ(pc_get_u32(r.p + 4), 1);                              //capture_id
  T_EQ(pc_get_u16(r.p + 8), 100);                            //trigger_addr
  T_EQ(pc_get_u16(r.p + 10), (100 + 8192 - 1000) % 8192);    //modular start: 7292
  T_EQ(r.p[2] & 0x07, 0x03);                                 //triggered, done, no auto timeout
  T_EQ(r.p[40], PC_RUN_STOP); T_EQ(r.p[41], PC_ORIGIN_HOST);
  T_EQ(pc_get_u32(r.p + 36), pc_get_u32(r.p + 32));          //capture_settings_seq = settings_seq
  T_EQ(mock.trace_builds, 1);

  //Full ring, all four cores, relative to the capture start: wraps at 8192
  memset(p, 0, 16); p[0] = 0x0F; p[1] = 1; pc_put_u32(p + 8, 8192);
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, 0); T_EQ(r.len, 16 + 4 * 8192);
  T_EQ(pc_get_u32(r.p), 1);
  T_EQ(pc_get_u16(r.p + 4), 7292); T_EQ(pc_get_u16(r.p + 6), 8192); T_EQ(pc_get_u32(r.p + 8), 8192);
  {
    int bad = 0;
    for(c=0;c<4;c++)
      for(i=0;i<8192;i++)
        if(r.p[16 + c * 8192 + i] != mock.ring[c][(7292 + i) % 8192]) bad++;
    T_EQ(bad, 0);
  }
  T_TRUE(mock.max_read_start < 8192);

  //Relative to trigger_addr, negative offset, interleaved CH2 stream: B before A
  memset(p, 0, 16); p[0] = 0x0C; p[1] = 2; p[2] = 1; pc_put_u32(p + 4, (uint32_t)-150); pc_put_u32(p + 8, 300);
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, 0); T_EQ(r.len, 16 + 600);
  T_EQ(pc_get_u16(r.p + 4), (100 - 150 + 8192) % 8192);
  {
    int bad = 0;
    for(i=0;i<300;i++)
    {
      uint32_t a = (8142 + i) % 8192;
      if(r.p[16 + 2 * i] != mock.ring[3][a] || r.p[16 + 2 * i + 1] != mock.ring[2][a]) bad++;
    }
    T_EQ(bad, 0);
  }

  //Layout 1 needs both cores of a channel
  p[0] = 0x04;
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, PC_E_BAD_ARG);

  //Absolute addresses reduce modulo ring_words
  memset(p, 0, 16); p[0] = 0x01; p[1] = 0; pc_put_u32(p + 4, 8192 * 3 + 5); pc_put_u32(p + 8, 4);
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(pc_get_u16(r.p + 4), 5); T_EQ(r.p[16], mock.ring[0][5]);

  p[1] = 0; pc_put_u32(p + 8, 8193);
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, PC_E_BAD_ARG);

  //GET_CAPTURE_INFO: the settings of that capture
  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_CAPTURE_INFO_LEN);
  T_EQ(pc_get_u32(r.p), 1); T_EQ(r.p[8], PC_ORIGIN_HOST); T_EQ(r.p[9] & 0x13, 0x01);
  T_EQ(pc_get_u16(r.p + 10), 100); T_EQ(pc_get_u16(r.p + 12), 7292);
  T_EQ(pc_get_u32(r.p + 16), 19); T_EQ(r.p[20], 24); T_EQ(r.p[24], 1);
  T_EQ(pc_get_u32(r.p + 28), 2000); T_EQ(pc_get_u32(r.p + 32), 16000);
  T_EQ(r.p[36], 1); T_EQ(r.p[37], 5); T_EQ(pc_get_u16(r.p + 42), 1050); T_EQ(pc_get_u32(r.p + 44), 927734);
  T_EQ(r.p[52 + 1], 5);
  //fw-xzero: the snapshot carries each channel's view of the other one's range at the arm (its relays shift the zero);
  //a later range change does not reach it, and GET_CAPTURE_INFO keeps the capture's ranges for the host
  T_EQ(S.cap.ch[0].xrange, S.cap.ch[1].range); T_EQ(S.cap.ch[1].xrange, S.cap.ch[0].range);
  mock.ch[1].range = 1;
  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(r.p[52 + 1], 5); T_EQ(S.cap.ch[0].xrange, 5);
  mock.ch[1].range = 5;

  //Duplicate request (same seq + cmd) is answered from the cache: ARM is not executed twice
  {
    uint32_t arms;
    uint16_t seq = next_seq++;
    uint32_t j, n = 0;

    mock_clear_resps();
    push_frame(PC_CMD_ARM, seq, 0, 0);
    pc_poll(&S, PC_CTX_MAIN);
    arms = mock.arms;
    push_frame(PC_CMD_ARM, seq, 0, 0);
    pc_poll(&S, PC_CTX_MAIN);
    T_EQ(mock.arms, arms);
    for(j=0;j<mock_nresps;j++)
      if(decode(&mock_resps[j]).h.seq == seq) n++;
    T_EQ(n, 2);
    T_EQ(mock_resps[0].len, mock_resps[1].len);
    T_MEM(mock_resps[0].data, mock_resps[1].data, mock_resps[0].len);
    T_EQ(S.duplicates, 1);
  }

  //fw-roll: ARM while the UI rolls (long time base, running) takes precedence: the UI stops, the capture arms
  setup(PC_FW_FPGA_VERSION);
  mock.long_mode = 1;
  mock.ui_run = 1;
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.p[1], PC_ACQ_ARMED); T_EQ(mock.arms, 1);
  T_EQ(mock.ui_run, 0); T_EQ(mock.last_run_set, 0);
}

static void test_auto_timeout_and_stop(void)
{
  resp_t r;
  uint8_t w[4];

  setup(PC_FW_FPGA_VERSION);

  //Auto mode with no trigger: DONE with 0x18 = 0 -> auto_timeout flag. Since fw 0.2.41 auto arms normal (the firmware
  //keeps the time-out; 0x153B reads the newest total words at the forced stop)
  mock.polls_to_trigger = -1; mock.polls_to_done = 2;
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(mock.arm_normal, 1);
  r = wait_done(500);
  T_EQ(r.p[1], PC_ACQ_DONE); T_EQ(r.p[2] & 0x04, 0x04);
  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(r.p[9] & 0x03, 0x02);

  //WAIT times out with status OK, state still ARMED
  mock.polls_to_done = -1;
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0);
  {
    uint16_t seq = next_seq++;
    resp_t d;
    int found = 0, k;

    mock_clear_resps();
    pc_put_u32(w, 20);
    push_frame(PC_CMD_WAIT, seq, w, 4);
    for(k=0;k<30 && !found;k++)
    {
      pc_poll(&S, PC_CTX_MAIN);
      if(find_resp(seq, &d)) { found = 1; T_EQ(d.h.status, 0); T_EQ(d.p[1], PC_ACQ_ARMED); T_TRUE(k >= 19); }
      mock.now += 1;
    }
    T_TRUE(found);
  }

  //A normal request while WAIT is pending gets E_BUSY; STOP aborts the WAIT
  {
    uint16_t sw = next_seq++, sg, ss;
    resp_t d;

    mock_clear_resps();
    pc_put_u32(w, 5000);
    push_frame(PC_CMD_WAIT, sw, w, 4);
    pc_poll(&S, PC_CTX_MAIN);
    T_EQ(mock_nresps, 0);
    //A retransmitted pending WAIT (same seq) is ignored, not answered with E_BUSY
    push_frame(PC_CMD_WAIT, sw, w, 4);
    pc_poll(&S, PC_CTX_MAIN);
    T_EQ(mock_nresps, 0);
    sg = next_seq++;
    push_frame(PC_CMD_GET_TRIGGER, sg, 0, 0);
    ss = next_seq++;
    push_frame(PC_CMD_STOP, ss, 0, 0);
    pc_poll(&S, PC_CTX_MAIN);
    pc_poll(&S, PC_CTX_MAIN);

    T_TRUE(find_resp(sg, &d)); T_EQ(d.h.status, PC_E_BUSY);
    T_TRUE(find_resp(ss, &d)); T_EQ(d.h.status, 0); T_EQ(d.p[1], PC_ACQ_ABORTED); T_EQ(d.p[40], PC_RUN_STOP);
    T_TRUE(find_resp(sw, &d)); T_EQ(d.h.status, PC_E_ABORTED); T_EQ(d.h.cmd, PC_CMD_WAIT);
  }

  //SET_ACQ_STATE RUN while WAIT is pending: the host single is aborted, the UI runs
  r = req(PC_CMD_ARM, 0, 0);
  {
    uint16_t sw = next_seq++, sr = next_seq++;
    uint8_t run[4] = { 1, 0, 0, 0 };
    resp_t d;

    mock_clear_resps();
    pc_put_u32(w, 5000);
    push_frame(PC_CMD_WAIT, sw, w, 4);
    pc_poll(&S, PC_CTX_MAIN);
    push_frame(PC_CMD_SET_ACQ_STATE, sr, run, 4);
    pc_poll(&S, PC_CTX_MAIN);
    pc_poll(&S, PC_CTX_MAIN);
    T_TRUE(find_resp(sw, &d)); T_EQ(d.h.status, PC_E_ABORTED);
    T_TRUE(find_resp(sr, &d)); T_EQ(d.h.status, 0); T_EQ(d.p[1], PC_ACQ_ABORTED); T_EQ(d.p[40], PC_RUN_RUN);
    T_EQ(mock.ui_run, 1);
  }

  //RUN pressed on the screen while a host single is armed: aborted at the next poll
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(mock.ui_run, 0);
  {
    uint16_t sw = next_seq++;
    resp_t d;

    mock_clear_resps();
    pc_put_u32(w, 5000);
    push_frame(PC_CMD_WAIT, sw, w, 4);
    pc_poll(&S, PC_CTX_MAIN);
    mock.ui_run = 1;
    pc_poll(&S, PC_CTX_MAIN);
    pc_poll(&S, PC_CTX_MAIN);
    T_TRUE(find_resp(sw, &d)); T_EQ(d.h.status, PC_E_ABORTED);
  }

  //The UI arming a conversion (any path through fpga_do_conversion) also aborts it
  mock.ui_run = 0;
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(S.acq_state, PC_ACQ_ARMED);
  pc_ui_capture_start(&S);
  T_EQ(S.acq_state, PC_ACQ_ABORTED);

  //SET_ACQ_STATE argument check; STOP from the host stops the UI
  {
    uint8_t st[4] = { 2, 0, 0, 0 };
    r = req(PC_CMD_SET_ACQ_STATE, st, 4);
    T_EQ(r.h.status, PC_E_BAD_ARG);
    st[0] = 0;
    mock.ui_run = 1;
    r = req(PC_CMD_SET_ACQ_STATE, st, 4);
    T_EQ(r.h.status, 0); T_EQ(r.len, PC_STATUS_LEN); T_EQ(mock.ui_run, 0); T_EQ(r.p[40], PC_RUN_STOP);
    st[0] = 1;
    mock.trg.ui_mode = 1;                                        //UI single trigger mode: RUN is the UI single "WAIT"
    r = req(PC_CMD_SET_ACQ_STATE, st, 4);
    T_EQ(r.p[40], PC_RUN_SINGLE);
    mock.trg.ui_mode = 0;
  }

  //FPGA never ready
  mock.arm_fail = 1;
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, PC_E_FPGA);
}

static void test_trace(void)
{
  uint8_t p[12];
  resp_t r;
  uint32_t k;

  setup(PC_FW_FPGA_VERSION);

  //No capture yet: the UI's trace buffer and geometry
  memset(mock.trace[0], 0x42, 3000);
  memset(p, 0, 12); p[0] = 1;
  r = req(PC_CMD_READ_TRACE, p, 12);
  T_EQ(r.h.status, 0); T_EQ(r.len, 32 + 16 + 3000);
  T_EQ(pc_get_u32(r.p + 4), 3000); T_EQ(pc_get_u32(r.p + 16), 1500); T_EQ((int32_t)pc_get_u32(r.p + 20), 1502);
  T_EQ(r.p[29], PC_ORIGIN_UI_RUN); T_EQ(r.p[48], 0x42); T_EQ(mock.trace_builds, 0);

  //A UI capture: still the UI buffer, origin and capture_id of that capture
  ui_capture(200);
  r = req(PC_CMD_READ_TRACE, p, 12);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p), 1); T_EQ(r.p[29], PC_ORIGIN_UI_RUN); T_EQ(mock.trace_builds, 0);

  //Host single: built from the ring once, at DONE
  {
    resp_t t;
    set_trigger(0x30, 0, 0, 0, 0, 2000, 4000, 0, 0, &t);
  }
  r = req(PC_CMD_ARM, 0, 0);
  r = wait_done(100);
  T_EQ(r.p[1], PC_ACQ_DONE);
  T_EQ(mock.trace_builds, 1);
  p[0] = 3; pc_put_u32(p + 4, 10); pc_put_u32(p + 8, 100);
  r = req(PC_CMD_READ_TRACE, p, 12);
  T_EQ(r.h.status, 0); T_EQ(r.len, 32 + 32 + 200);
  T_EQ(pc_get_u32(r.p), 2); T_EQ(pc_get_u32(r.p + 4), 4000); T_EQ(pc_get_u32(r.p + 16), 2000); T_EQ(r.p[29], PC_ORIGIN_HOST);
  T_EQ(mock.trace_builds, 1);
  {
    uint32_t start = (100 + 8192 - 1000) % 8192, bad = 0;
    for(k=0;k<100;k++)
    {
      uint32_t s = 10 + k, a = (start + s / 2) % 8192;
      uint8_t  exp = (s & 1) ? mock.ring[0][a] : mock.ring[1][a];
      if(r.p[64 + k] != exp) bad++;
    }
    T_EQ(bad, 0);
  }
  r = req(PC_CMD_READ_TRACE, p, 12);
  T_EQ(mock.trace_builds, 1);
  p[1] = 0x01;                                                  //REREAD
  r = req(PC_CMD_READ_TRACE, p, 12);
  T_EQ(mock.trace_builds, 2);

  //A channel disabled at DONE is built on request
  mock.ch[1].enable = 0;
  r = req(PC_CMD_ARM, 0, 0);
  r = wait_done(100);
  T_EQ(mock.trace_builds, 3); T_EQ(S.trace_mask, 0x01);
  p[0] = 2; p[1] = 0;
  r = req(PC_CMD_READ_TRACE, p, 12);
  T_EQ(r.h.status, 0); T_EQ(mock.trace_builds, 4); T_EQ(S.trace_mask, 0x03);
  mock.ch[1].enable = 1;

  //NO_INVERT undoes the firmware's inversion (invert as set when the capture was armed)
  mock.ch[0].invert = 1;
  r = req(PC_CMD_ARM, 0, 0);
  r = wait_done(100);
  p[0] = 1; p[1] = 0x01; pc_put_u32(p + 4, 0); pc_put_u32(p + 8, 4);
  r = req(PC_CMD_READ_TRACE, p, 12);
  T_EQ(r.p[32 + 3] & 1, 1);
  {
    uint8_t inv0 = r.p[48];
    p[1] = 0x02;
    r = req(PC_CMD_READ_TRACE, p, 12);
    T_EQ(r.p[32 + 3] & 1, 0);
    T_EQ(r.p[48], 255 - inv0);
  }

  //count 0 = to the end; a count past the end is clipped; start past the end is an error
  p[1] = 0; pc_put_u32(p + 4, 3990); pc_put_u32(p + 8, 0);
  r = req(PC_CMD_READ_TRACE, p, 12);
  T_EQ(pc_get_u32(r.p + 12), 10);
  pc_put_u32(p + 8, 16000);
  r = req(PC_CMD_READ_TRACE, p, 12);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p + 4), 4000); T_EQ(pc_get_u32(r.p + 12), 10); T_EQ(r.len, 32 + 16 + 10);
  pc_put_u32(p + 4, 4000); pc_put_u32(p + 8, 5);
  r = req(PC_CMD_READ_TRACE, p, 12);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p + 12), 0);
  pc_put_u32(p + 4, 4001);
  r = req(PC_CMD_READ_TRACE, p, 12);
  T_EQ(r.h.status, PC_E_BAD_ARG);
  T_EQ(pc_get_u16(r.p), 4);                                     //detail = byte offset of start
  T_TRUE(r.len > 2); T_MEM(r.p + 2, "start", 5);                //error text follows the detail
}

//1.27 (fw-d5, FPGA 0x153D): the generator is a fractional two-step square; SET_GEN raw modes P16 / H16, GEN 40 bytes
static resp_t set_gen(uint8_t mask, uint8_t en, uint8_t fmode, uint8_t dmode, uint64_t freq, uint64_t duty)
{
  uint8_t p[20];

  memset(p, 0, sizeof(p));
  p[0] = mask; p[1] = en; p[2] = fmode; p[3] = dmode;
  pc_put_u64(p + 4, freq);
  pc_put_u64(p + 12, duty);                                            //u32 duty + u32 reserved, or u64 H16
  return req(PC_CMD_SET_GEN, p, 20);
}

static void test_generator(void)
{
  resp_t r;

  //The contract's formulas (gen_pat.h): three worked examples
  T_EQ(gp_p16_from_mhz(1000000), 13107200000ull);                      //1 kHz: 200,000 clocks
  T_EQ(gp_h16_from_bp(13107200000ull, 5000), 6553600000ull);           //n_h = n_l = 100,000, no fraction
  T_EQ(gp_p16_from_mhz(123456000), 106168999ull);                      //123.456 kHz: 1620.0225 clocks
  T_EQ(gp_h16_from_bp(106168999ull, 2500), 26542250ull);               //n_h 405 + 170 / 65536, n_l 1215 + 509 / 65536
  T_EQ(gp_mhz_from_p16(106168999ull), 123456001ull);                   //back: 123456.001 Hz
  T_EQ(gp_bp_from_h16(106168999ull, 26542250ull), 2500);
  T_EQ(gp_p16_from_mhz(10000000000ull), 20ull << 16);                  //10 MHz: 20 clocks, 10 + 10
  T_EQ(gp_p16_from_mhz(999500), 13113756878ull);                       //999.5 Hz: a fractional period
  T_EQ(gp_mhz_from_p16(13113756878ull), 999500);

  setup(PC_FW_FPGA_VERSION);
  r = req(PC_CMD_GET_INFO, 0, 0);
  T_EQ(pc_get_u32(r.p + 24), 200000000u);                              //the generator clock: 200 MHz
  T_EQ(pc_get_u32(r.p + 20) & PC_CAP_GENERATOR, PC_CAP_GENERATOR);
  T_EQ(pc_get_u32(r.p + 20) & ((1u << 24) | (1u << 27)), 0);          //fw-nopat: PATTERN_GEN / _TRIGGER reserved
  r = status();
  T_EQ(pc_get_u16(r.p + 44) & 0x3000, 0);                              //features 0x1000 / 0x2000 reserved

  //The cut commands: SET_PATTERN 0x0217 and SET_PATTERN_TRIGGER 0x021A are unknown
  {
    uint8_t p[28];

    memset(p, 0, sizeof(p));
    r = req(0x0217, p, 20);  T_EQ(r.h.status, PC_E_UNKNOWN_CMD);
    r = req(0x021A, p, 28);  T_EQ(r.h.status, PC_E_UNKNOWN_CMD);
  }

  //The UI's 1 kHz 50 %: GEN 40 bytes, P16 / H16 of the contract's formulas, the status read in the main loop
  mock.gen_st[0] = 0xA1; mock.gen_st[1] = 0x01;
  r = req(PC_CMD_GET_GEN, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_GEN_LEN); T_EQ(r.p[0], 0);
  T_EQ(r.p[1], 0xA1); T_EQ(pc_get_u16(r.p + 2), 0); T_EQ(r.p[22], 0x01); T_EQ(r.p[23], 0);
  T_EQ(pc_get_u32(r.p + 4), 0); T_EQ(pc_get_u32(r.p + 8), 0);
  T_EQ(pc_get_u64(r.p + 12), 1000000); T_EQ(pc_get_u16(r.p + 20), 5000);
  T_EQ(pc_get_u64(r.p + 24), 13107200000ull); T_EQ(pc_get_u64(r.p + 32), 6553600000ull);
  T_EQ(mock.gen_status_reads, 1);

  //Inside a menu (modal context) no FPGA access: the last status read is reported
  mock.gen_st[0] = 0;
  r = req_ctx(PC_CMD_GET_GEN, 0, 0, PC_CTX_MODAL);
  T_EQ(r.h.status, 0); T_EQ(r.p[1], 0xA1); T_EQ(mock.gen_status_reads, 1);

  //10 kHz 25 %: exact, 5000 + 15000 clocks
  r = set_gen(7, 1, 0, 0, 10000000, 2500);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_GEN_LEN); T_EQ(r.p[0], 1); T_EQ(r.p[23], 0);
  T_EQ(mock.gen_p16, 20000ull << 16); T_EQ(mock.gen_h16, 5000ull << 16); T_EQ(mock.gen_hw_en, 1);
  T_EQ(pc_get_u64(r.p + 12), 10000000); T_EQ(pc_get_u16(r.p + 20), 2500);
  T_EQ(pc_get_u64(r.p + 24), 20000ull << 16); T_EQ(pc_get_u64(r.p + 32), 5000ull << 16);
  T_EQ(mock.gen_hz, 10000); T_EQ(mock.gen_duty, 25); T_EQ(mock.gen_en, 1);   //UI copy, rounded

  //123.456 kHz: the duty in basis points follows the frequency
  r = set_gen(2, 0, 0, 0, 123456000, 0);
  T_EQ(r.h.status, 0); T_EQ(mock.gen_p16, 106168999ull); T_EQ(mock.gen_h16, 26542250ull);
  T_EQ(pc_get_u64(r.p + 12), 123456001ull); T_EQ(pc_get_u16(r.p + 20), 2500);

  //Refusals: over 25 MHz, 0 Hz, a raw period under 8 clocks or at 2^49, a duty that leaves a step under 2 clocks, the
  //reserved bytes with duty_mode 0, modes over 1. Nothing is written
  {
    uint32_t w = mock.gen_writes;

    r = set_gen(2, 0, 0, 0, 25000000001ull, 0);        T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 1);
    r = set_gen(2, 0, 0, 0, 0, 0);                     T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 1);
    r = set_gen(2, 0, 1, 0, (8ull << 16) - 1, 0);      T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 1);
    r = set_gen(2, 0, 1, 0, 1ull << 49, 0);            T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 1);
    r = set_gen(6, 0, 0, 0, 25000000000ull, 1000);     T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);  //0.8 clock high
    r = set_gen(4, 0, 0, 0, 0, 10001);                 T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);
    r = set_gen(4, 0, 0, 0, 0, 5000ull | (1ull << 32)); T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);
    r = set_gen(4, 0, 0, 1, 0, 1ull << 16);            T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);  //1 clock high
    r = set_gen(2, 0, 2, 0, 1000, 0);                  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 1);
    r = set_gen(4, 0, 0, 2, 0, 0);                     T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);
    T_EQ(mock.gen_writes, w);
  }

  //Raw modes: H16 kept as a time across a raw period change (20.5 clocks with 3.25 high)
  r = set_gen(4, 0, 0, 1, 0, (3ull << 16) | 0x4000);
  T_EQ(r.h.status, 0); T_EQ(mock.gen_h16, (3ull << 16) | 0x4000);
  r = set_gen(2, 0, 1, 0, (20ull << 16) | 0x8000, 0);
  T_EQ(r.h.status, 0); T_EQ(mock.gen_p16, (20ull << 16) | 0x8000); T_EQ(mock.gen_h16, (3ull << 16) | 0x4000);
  T_EQ(pc_get_u64(r.p + 24), (20ull << 16) | 0x8000);
  T_EQ(pc_get_u16(r.p + 20), 1585);                                    //3.25 / 20.5
  r = req(PC_CMD_GET_GEN, 0, 0);
  T_EQ(pc_get_u64(r.p + 32), (3ull << 16) | 0x4000);

  //The user changes the generator on the screen: the UI values win
  mock.gen_hz = 2000;
  r = req(PC_CMD_GET_GEN, 0, 0);
  T_EQ(pc_get_u64(r.p + 24), 6553600000ull); T_EQ(S.gen_valid, 0);

  //EXT trigger: enabling the generator is refused (the pin is the input)
  mock.trg.source = 2;
  r = set_gen(1, 1, 0, 0, 0, 0);
  T_EQ(r.h.status, PC_E_STATE);
  mock.trg.source = 0;

  //The enable alone keeps the square (the UI's 1 kHz again): written with the pin
  {
    uint32_t w = mock.gen_writes;

    r = set_gen(1, 1, 0, 0, 0, 0);
    T_EQ(r.h.status, 0); T_EQ(mock.gen_writes, w + 1); T_EQ(mock.gen_hw_en, 1); T_EQ(mock.gen_p16, 6553600000ull);
  }

  //fw-nopat: trigger source 3 (the cut pattern's marker) is refused by SET_TRIGGER and SET_TRIGGER2
  set_trigger(0x01, 3, 0, 0, 0, 0, 0, 0, 0, &r);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);
  set_trigger2(PC_TRG_T_EDGE, 1, 0, 3, 0, 0, 128, 0, 0, &r);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 3);
}

static void test_cal_battery_pattern(void)
{
  uint8_t p[8];
  resp_t r;
  uint32_t i, x;
  uint8_t  xr0;

  setup(PC_FW_FPGA_VERSION);
  r = req(PC_CMD_GET_CAL, "\1", 1);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_CAL_RESP_LEN); T_EQ(r.p[0], 1);
  T_EQ(pc_get_u16(r.p + 4 + 2 * 6), 1060); T_EQ(pc_get_u32(r.p + 20 + 4 * 6), 7600000);
  T_EQ((int16_t)pc_get_u16(r.p + 48), 2); T_EQ((int16_t)pc_get_u16(r.p + 50), -1);
  T_EQ(pc_get_u32(r.p + 60), 385);
  //1.12 extension without a v3 block: version 1, 1.00o5 compensations, the 1.00o5 zero, unity gains, tables zero
  T_EQ(r.p[72], 1); T_EQ(r.p[73], 0);
  T_EQ((int16_t)pc_get_u16(r.p + 74), 2); T_EQ((int16_t)pc_get_u16(r.p + 76), -1);
  T_EQ(r.p[78], 0); T_EQ(r.p[79], 0);
  T_EQ((int32_t)pc_get_u32(r.p + 80), 128 * 256); T_EQ((int32_t)pc_get_u32(r.p + 84), 8);
  T_EQ(pc_get_u32(r.p + 92), 65536); T_EQ(pc_get_u32(r.p + 96), 65536);
  T_EQ((int32_t)pc_get_u32(r.p + 100), 2 * 65536); T_EQ((int32_t)pc_get_u32(r.p + 104), -65536);
  T_EQ(pc_get_u32(r.p + 108), 65536);
  T_EQ(pc_get_u16(r.p + 112), 0); T_EQ(pc_get_u16(r.p + 254), 0);
  //1.14 tail without tracking data: no flags, ages "never"
  T_EQ(r.p[256], 0); T_EQ(r.p[257], 0);
  T_EQ(pc_get_u16(r.p + 258), 0); T_EQ(pc_get_u32(r.p + 260), 0); T_EQ(pc_get_u32(r.p + 264), 0);
  T_EQ(pc_get_u32(r.p + 268), 0xFFFFFFFFu); T_EQ(pc_get_u32(r.p + 272), 0);
  T_EQ(pc_get_u16(r.p + 280), 0); T_EQ(pc_get_u16(r.p + 282), 0); T_EQ(pc_get_u32(r.p + 284), 0xFFFFFFFFu);

  //v3 block bound to the PWM centres, gains never measured: per-core zeros at the gated clock, dcoffset 100 (v2 numbers)
  {
    pc_hw_channel *c = &mock.ch[1];
    uint32_t j, k;

    c->cal2_loaded = 1;
    c->divider     = 199;
    c->dcoffset    = 100;
    c->range       = 3;
    for(j=0;j<ACAL_RANGES;j++)
    {
      c->cal2.pwm[j] = c->cal_offset[j];
      for(k=0;k<2;k++)
      {
        c->cal2.zero[ACAL_FULL][k][j]  = (int16_t)(k ? 2067 : 2107);
        c->cal2.zero[ACAL_GATED][k][j] = (int16_t)(k ? 2010 : 2094);
        c->cal2.slope[ACAL_GATED][k][j] = (int16_t)(k ? -17026 : -17308);
        c->cal2.slope[ACAL_FULL][k][j]  = (int16_t)(k ? -17026 : -17308);
        c->cal2.noise[ACAL_GATED][k][j] = (uint8_t)(10 + k);
      }
    }
    acal_gain_carry(0, &c->cal2);

    r = req(PC_CMD_GET_CAL, "", 1);
    T_EQ(r.len, PC_CAL_RESP_LEN);
    T_EQ(r.p[72], 3); T_EQ(r.p[73], 1 | 2 | 4);
    //T = 128 - 100 x 100 / 385 = 103; A: 2094 + round(-17308 x 100 / 4096) = 2094 - 423 = 1671, to 1648: -23 sixteenths
    T_EQ((int16_t)pc_get_u16(r.p + 74), -2); T_EQ(r.p[78], 9);
    //B: 2010 - 416 = 1594, to 1648: +54 = 3 codes + 6
    T_EQ((int16_t)pc_get_u16(r.p + 76), 3); T_EQ(r.p[79], 6);
    T_EQ((int32_t)pc_get_u32(r.p + 80), 103 * 256);
    //16-bit: full-rate zeros 2107 - 423 = 1684, 2067 - 416 = 1651: 1648 - 1667.5 -> -20 (half away from zero)
    T_EQ((int32_t)pc_get_u32(r.p + 84), -20);
    T_EQ((int32_t)pc_get_u32(r.p + 88), 25);
    //unity gains: offsets 4096 x the sixteenths, gain16 1
    T_EQ(pc_get_u32(r.p + 92), 65536); T_EQ(pc_get_u32(r.p + 96), 65536);
    T_EQ((int32_t)pc_get_u32(r.p + 100), 4096 * -23); T_EQ((int32_t)pc_get_u32(r.p + 104), 4096 * 54);
    T_EQ(pc_get_u32(r.p + 108), 65536);
    //the stored block, layout of protocol row 51
    T_EQ(pc_get_u16(r.p + 112), c->cal_offset[0]);
    T_EQ((int16_t)pc_get_u16(r.p + 124), 2107);                 //zero[full][A][0]
    T_EQ((int16_t)pc_get_u16(r.p + 124 + 24 + 12 + 6), 2010);   //zero[gated][B][3]
    T_EQ((int16_t)pc_get_u16(r.p + 172 + 24 + 12), -17026);     //slope[gated][B][0]
    T_EQ(r.p[220 + 12 + 6], 11);                                //noise[gated][B][0]
    T_EQ(pc_get_u16(r.p + 244), ACAL_GAIN_ONE);                 //gain[full][A]
    T_EQ(r.p[252], ACAL_GAIN_NONE); T_EQ(r.p[253], 0);

    //measured gains (gated A 0.9979, B 1.0021), carried over from an earlier calibration
    c->cal2.gain[ACAL_GATED][0] = 32699;
    c->cal2.gain[ACAL_GATED][1] = 32837;
    c->cal2.gain_range = 2;
    c->cal2.gain_flags = ACAL_GAIN_KEPT;
    r = req(PC_CMD_GET_CAL, "", 1);
    T_EQ(r.p[72], 3); T_EQ(r.p[73], 1 | 2 | 4 | 8 | 16);
    T_EQ((int16_t)pc_get_u16(r.p + 74), -2); T_EQ(r.p[78], 9);  //the correction at 0 V is unchanged
    T_EQ(pc_get_u32(r.p + 92), 65398); T_EQ(pc_get_u32(r.p + 96), 65674);
    //(1648 x 65536 - 65398 x 1671) / 16 = -79795.6, (1648 x 65536 - 65674 x 1594) / 16 = 207435.8
    T_EQ((int32_t)pc_get_u32(r.p + 100), -79796); T_EQ((int32_t)pc_get_u32(r.p + 104), 207436);
    T_EQ(pc_get_u32(r.p + 108), 65536);                         //full-class gains still unity
    T_EQ(pc_get_u16(r.p + 248), 32699); T_EQ(r.p[252], 2); T_EQ(r.p[253], ACAL_GAIN_KEPT);
    acal_gain_carry(0, &c->cal2);

    //GET_CHANNEL zero_q8 follows the v3 zero
    r = req(PC_CMD_GET_CHANNEL, "", 1);
    T_EQ((int32_t)pc_get_u32(r.p + 20), 103 * 256);

    //1.29 (fw-xzero): no table: flags 0, no shift, the numbers above unchanged whatever CH1's range
    xr0 = mock.ch[0].range;
    mock.ch[0].range = 1;
    r = req(PC_CMD_GET_CAL, "\1", 1);
    T_EQ(r.p[432], 0); T_EQ(r.p[433], 1); T_EQ(r.p[434], 0); T_EQ(pc_get_u16(r.p + 436), 0);
    T_EQ((int16_t)pc_get_u16(r.p + 74), -2); T_EQ(r.p[78], 9); T_EQ((int32_t)pc_get_u32(r.p + 84), -20);
    T_EQ(r.p[440], 0); T_EQ(r.p[457], 0); T_EQ(r.p[460], 0); T_EQ(r.p[477], 0); T_EQ(pc_get_u16(r.p + 438), 0);

    //A table: range 3 moves -1 code with CH1's relays all off (range 1), +0.875 with two on (ranges 2, 4), gated; the
    //full class half of it (the 16-bit path, corr16)
    c->cal2.xz[ACAL_GATED][3][0] = -16; c->cal2.xz[ACAL_GATED][3][2] = 14; c->cal2.xz[ACAL_GATED][5][0] = 4;
    c->cal2.xz[ACAL_FULL][3][0] = -8; c->cal2.xz[ACAL_FULL][3][2] = 6; c->cal2.xz[ACAL_FULL][5][0] = 2;
    c->cal2.xz_valid = ACAL_XZ_V_GATED | ACAL_XZ_V_FULL;
    r = req(PC_CMD_GET_CAL, "\1", 1);
    T_EQ(r.p[432], 1 | 2 | 4); T_EQ(r.p[433], 1); T_EQ(r.p[434], 0); T_EQ((int16_t)pc_get_u16(r.p + 436), -16);
    T_EQ((int16_t)pc_get_u16(r.p + 438), -8);
    T_EQ((int8_t)r.p[440 + 9], -16); T_EQ(r.p[440 + 10], 0); T_EQ(r.p[440 + 11], 14); T_EQ(r.p[440 + 15], 4);
    T_EQ((int8_t)r.p[460 + 9], -8); T_EQ(r.p[460 + 11], 6); T_EQ(r.p[460 + 15], 2);
    //A 1671 - 16 = 1655, to 1648: -7 = -1 code + 9; B 1594 - 16 = 1578: +70 = 4 + 6; 16-bit (full class, -8)
    //1648 - (1676 + 1643) / 2 = -11.5 -> -12; the 0 V code stays T
    T_EQ((int16_t)pc_get_u16(r.p + 74), -1); T_EQ(r.p[78], 9);
    T_EQ((int16_t)pc_get_u16(r.p + 76), 4); T_EQ(r.p[79], 6);
    T_EQ((int32_t)pc_get_u32(r.p + 84), -12);
    T_EQ((int32_t)pc_get_u32(r.p + 100), 4096 * -7); T_EQ((int32_t)pc_get_u32(r.p + 104), 4096 * 70);
    T_EQ((int32_t)pc_get_u32(r.p + 80), 103 * 256);
    r = req(PC_CMD_GET_CHANNEL, "\1", 1);
    T_EQ((int32_t)pc_get_u32(r.p + 20), 103 * 256);
    //two on: A 1671 + 14 = 1685: -37 = -3 + 11
    for(j=2;j<=4;j+=2)
    {
      mock.ch[0].range = (uint8_t)j;
      r = req(PC_CMD_GET_CAL, "\1", 1);
      T_EQ(r.p[434], 2); T_EQ((int16_t)pc_get_u16(r.p + 436), 14); T_EQ((int16_t)pc_get_u16(r.p + 438), 6);
      T_EQ((int16_t)pc_get_u16(r.p + 74), -3); T_EQ(r.p[78], 11);
      T_EQ((int32_t)pc_get_u32(r.p + 84), -26);                 //1648 - (1690 + 1657) / 2 = -25.5
    }
    //one on (ranges 0, 3, 5 and the zoom 6): the reference class, no shift
    for(j=0;j<=6;j++)
    {
      if((j == 1) || (j == 2) || (j == 4))
        continue;
      mock.ch[0].range = (uint8_t)j;
      r = req(PC_CMD_GET_CAL, "\1", 1);
      T_EQ(r.p[434], 1); T_EQ(pc_get_u16(r.p + 436), 0);
      T_EQ((int16_t)pc_get_u16(r.p + 74), -2); T_EQ(r.p[78], 9); T_EQ((int32_t)pc_get_u32(r.p + 84), -20);
    }
    //the channel's own range picks the row: range 5 with CH1 at range 1, +0.25 code
    mock.ch[0].range = 1;
    c->range = 5;
    r = req(PC_CMD_GET_CAL, "\1", 1);
    T_EQ((int16_t)pc_get_u16(r.p + 436), 4); T_EQ((int16_t)pc_get_u16(r.p + 438), 2);
    //the full class at divider 0: the 8-bit loop takes the full table too
    c->divider = 0;
    r = req(PC_CMD_GET_CAL, "\1", 1);
    T_EQ(r.p[73] & 4, 0); T_EQ((int16_t)pc_get_u16(r.p + 436), 2); T_EQ((int16_t)pc_get_u16(r.p + 438), 2);
    c->divider = 199;
    //a table without the full class (a 10fa8d3 save: the gated copy): bit 2 clear
    c->cal2.xz_valid = ACAL_XZ_V_GATED;
    r = req(PC_CMD_GET_CAL, "\1", 1);
    T_EQ(r.p[432], 1 | 2);
    c->cal2.xz_valid = ACAL_XZ_V_GATED | ACAL_XZ_V_FULL;
    c->range = 3;
    //a block that is not bound: version 1, the table reported (bit 0) but not applied
    c->cal_offset[2]++;
    r = req(PC_CMD_GET_CAL, "\1", 1);
    T_EQ(r.p[72], 1); T_EQ(r.p[432], 1 | 4); T_EQ(pc_get_u16(r.p + 436), 0); T_EQ((int16_t)pc_get_u16(r.p + 74), 2);
    c->cal_offset[2]--;
    memset(c->cal2.xz, 0, sizeof(c->cal2.xz)); c->cal2.xz_valid = 0;
    mock.ch[0].range = xr0;

    //1.14: calibration v4 state in the channel snapshot (acal_live.c on the scope). Gated divider: the tracker is not
    //applied and cm only moves corr16 (the 16-bit path is the full class)
    {
      pc_decim_cfg dsave = mock.decim_cur;
      int          wsave = mock.decim_written;
      acal_corr    e;

      c->trk.d_q8 = 437; c->trk.e_q24 = 503316; c->trk.q_q24 = -9500;
      c->trk.flags = ACAL_TRK_DATA | ACAL_TRK_GAIN | ACAL_TRK_LAST;
      c->trk.last_ms = mock.now - 1234; c->trk.records = 77; c->trk.last_pairs = 2900; c->trk.spread16 = 450;
      c->cm.cm_q8 = 205; c->cm.probes = 3; c->cm.last_ms = mock.now - 5000; c->cm.flags = ACAL_CM_DATA | ACAL_CM_LAST;
      mock.decim_written = 0;

      r = req(PC_CMD_GET_CAL, "", 1);
      T_EQ(r.len, PC_CAL_RESP_LEN);
      T_EQ(r.p[256], 0x01 | 0x02 | 0x08 | 0x20 | 0x40); T_EQ(r.p[257], 0);
      T_EQ((int16_t)pc_get_u16(r.p + 258), 437); T_EQ((int32_t)pc_get_u32(r.p + 260), 503316);
      T_EQ((int32_t)pc_get_u32(r.p + 264), -9500); T_EQ(pc_get_u32(r.p + 268), 1234);
      T_EQ(pc_get_u32(r.p + 272), 77); T_EQ(pc_get_u16(r.p + 276), 2900); T_EQ(pc_get_u16(r.p + 278), 450);
      T_EQ((int16_t)pc_get_u16(r.p + 280), 205); T_EQ(pc_get_u16(r.p + 282), 3); T_EQ(pc_get_u32(r.p + 284), 5000);
      //corr16 -20 - round(205 / 16) = -33; the 8-bit gated correction and the 0 V fields unchanged
      T_EQ((int32_t)pc_get_u32(r.p + 84), -33);
      T_EQ(pc_get_u32(r.p + 92), 65536); T_EQ(pc_get_u32(r.p + 96), 65536);
      T_EQ((int32_t)pc_get_u32(r.p + 100), 4096 * -23); T_EQ((int32_t)pc_get_u32(r.p + 104), 4096 * 54);
      T_EQ(pc_get_u32(r.p + 108), 65536);
      T_EQ((int32_t)pc_get_u32(r.p + 80), 103 * 256);
      T_EQ((int16_t)pc_get_u16(r.p + 74), -2); T_EQ(r.p[78], 9);

      //Full class (divider 0), last arm legacy: applied to the next readout (bit 4). Gains 1 -+ e / 2: 65536 x 0.015 =
      //983.04; offsets: cm off both cores, then the split, as the readout does it (acal_v4_apply)
      c->divider = 0;
      r = req(PC_CMD_GET_CAL, "", 1);
      T_EQ(r.p[256], 0x01 | 0x02 | 0x08 | 0x10 | 0x20 | 0x40);
      T_EQ(pc_get_u32(r.p + 92), 65536 - 983); T_EQ(pc_get_u32(r.p + 96), 65536 + 983);
      acal_correction(&c->cal2, c->cal_offset, c->range, 0, c->dcoffset, c->dc_shift_value, c->adc_a_comp, c->adc_b_comp, &e);
      T_EQ((int32_t)pc_get_u32(r.p + 84), e.corr16 - 13);
      T_EQ(pc_get_u32(r.p + 108), e.gain16);
      acal_v4_apply(&c->trk, &c->cm, &e);
      T_EQ((int32_t)pc_get_u32(r.p + 100), e.off_a); T_EQ((int32_t)pc_get_u32(r.p + 104), e.off_b);
      T_EQ(pc_get_u32(r.p + 92), e.gain_a);

      //A 16-bit arm (K 2): the next readout does not run the 8-bit correction, bit 4 clear, the numbers the same
      mock.decim_written = 1;
      mock.decim_cur.k = 2;
      r = req(PC_CMD_GET_CAL, "", 1);
      T_EQ(r.p[256], 0x01 | 0x02 | 0x08 | 0x20 | 0x40);
      T_EQ((int32_t)pc_get_u32(r.p + 100), e.off_a);

      //Tracking data without a bound block: version 1, nothing applied, the tail still reports the state
      c->cal_offset[2]++;
      r = req(PC_CMD_GET_CAL, "", 1);
      T_EQ(r.p[72], 1); T_EQ(r.p[256], 0x01 | 0x02 | 0x08 | 0x20 | 0x40);
      T_EQ((int32_t)pc_get_u32(r.p + 84), 8); T_EQ(pc_get_u32(r.p + 92), 65536);
      c->cal_offset[2]--;

      mock.decim_cur = dsave;
      mock.decim_written = wsave;
      c->divider = 199;
      acal_track_reset(&c->trk);
      acal_cm_reset(&c->cm);
    }

    //not bound (sector 709 values changed): back to 1.00o5, flags say why
    c->cal_offset[2]++;
    r = req(PC_CMD_GET_CAL, "", 1);
    T_EQ(r.p[72], 1); T_EQ(r.p[73], 1 | 4);
    T_EQ((int16_t)pc_get_u16(r.p + 74), 2);
    c->cal_offset[2]--;
    c->cal2_loaded = 0;
    c->dcoffset = 0;
    c->range = 5;
  }

  r = req(PC_CMD_GET_BATTERY, 0, 0);
  T_EQ(r.len, 4); T_EQ(r.p[0], 17); T_EQ(r.p[1], 1); T_EQ(r.p[2], 50);

  //TEST_PATTERN: the ZLP boundary sizes and the largest response
  memset(p, 0, 8); pc_put_u32(p, 4076);
  r = req(PC_CMD_TEST_PATTERN, p, 8);
  T_EQ(r.len, 4076); T_EQ(PC_FRAME_SIZE(r.len), 4096); T_EQ(r.p[300], 300 & 0xFF);
  pc_put_u32(p, 66560); p[4] = 3;
  r = req(PC_CMD_TEST_PATTERN, p, 8);
  T_EQ(r.h.status, 0); T_EQ(r.len, 66560);
  x = 66560; x ^= x << 13; x ^= x >> 17; x ^= x << 5;
  T_EQ(r.p[0], x & 0xFF); T_EQ(r.p[3], x >> 24);
  for(i=0;i<1;i++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; }
  T_EQ(r.p[4], x & 0xFF);
  pc_put_u32(p, 66561);
  r = req(PC_CMD_TEST_PATTERN, p, 8);
  T_EQ(r.h.status, PC_E_BAD_ARG);
  pc_put_u32(p, 0); p[4] = 0;
  r = req(PC_CMD_TEST_PATTERN, p, 8);
  T_EQ(r.h.status, 0); T_EQ(r.len, 0);
}

static void test_busy_context(void)
{
  resp_t r;
  uint16_t seq;

  setup(PC_FW_FPGA_VERSION);

  //A BUSY poll answers the safe set, SET_REMOTE (a no-op now) included
  r = req_ctx(PC_CMD_GET_STATUS, 0, 0, PC_CTX_BUSY);
  T_EQ(r.h.status, 0); T_EQ(r.p[3], PC_UI_IDLE);
  r = req_ctx(PC_CMD_SET_REMOTE, "\1", 1, PC_CTX_BUSY);
  T_EQ(r.h.status, 0);

  //...and leaves anything else for the next MAIN poll while the UI is not modal
  mock.now += 10;
  pc_poll(&S, PC_CTX_MAIN);
  mock_clear_resps();
  seq = next_seq++;
  push_frame(PC_CMD_GET_CHANNEL, seq, "\0", 1);
  pc_poll(&S, PC_CTX_BUSY);
  T_EQ(mock_nresps, 0);
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock_nresps, 1);

  //When no MAIN poll came for PC_MODAL_MS the UI is modal: ui_busy in GET_STATUS; the safe set is still answered
  mock.now += PC_MODAL_MS + 1;
  r = req_ctx(PC_CMD_GET_STATUS, 0, 0, PC_CTX_BUSY);
  T_EQ(r.p[3], PC_UI_MODAL); T_FALSE(pc_ui_yield_pending(&S));
  r = req_ctx(PC_CMD_GET_BATTERY, 0, 0, PC_CTX_BUSY);
  T_EQ(r.h.status, 0);
  r = req_ctx(PC_CMD_GET_CAPTURE_INFO, 0, 0, PC_CTX_BUSY);
  T_EQ(r.h.status, PC_E_STATE);                                  //answered (no capture yet), not E_BUSY
  T_FALSE(pc_ui_yield_pending(&S));

  //1.23: anything else asks the modal UI to yield (no E_BUSY, no FPGA access) and the next MAIN poll answers it
  mock_clear_resps();
  seq = next_seq++;
  push_frame(PC_CMD_SET_CHANNEL, seq, "\0\x01\0\x03", 4);
  pc_poll(&S, PC_CTX_BUSY);
  T_EQ(mock_nresps, 0); T_EQ(mock.ch_writes, 0); T_TRUE(pc_ui_yield_pending(&S));
  pc_poll(&S, PC_CTX_MAIN);
  T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, 0); T_EQ(mock.ch_writes, 1);
  T_FALSE(pc_ui_yield_pending(&S));

  //STARTING: USB is up but the main loop has not finished its first pass
  mock_reset(PC_FW_FPGA_VERSION);
  pc_session_init(&S);
  r = req_ctx(PC_CMD_GET_STATUS, 0, 0, PC_CTX_ISR);
  T_EQ(r.p[3], PC_UI_STARTING);
  pc_poll(&S, PC_CTX_MAIN);
  r = req_ctx(PC_CMD_GET_STATUS, 0, 0, PC_CTX_ISR);
  T_EQ(r.p[3], PC_UI_STARTING);
  mock.now += 30;                                                //a slow first pass: battery ...
  pc_ui_pass_mark(&S, 0);
  mock.now += 1170;                                              //... 0x05 wait ...
  pc_ui_capture_start(&S);
  mock.now += 300;                                               //... capture ...
  pc_ui_capture_addr(&S, 1);
  pc_ui_capture_done(&S);
  pc_ui_pass_mark(&S, 1);
  mock.now += 3300;                                              //... touch
  pc_ui_pass_mark(&S, 2);
  pc_ui_pass_mark(&S, 3);
  pc_poll(&S, PC_CTX_MAIN);
  pc_ui_pass_mark(&S, 3);                                        //second pass: not recorded
  r = req_ctx(PC_CMD_GET_STATUS, 0, 0, PC_CTX_ISR);
  T_EQ(r.p[3], PC_UI_IDLE);
  r = req_ctx(PC_CMD_GET_LINK_STATS, 0, 0, PC_CTX_ISR);
  T_EQ(pc_get_u16(r.p), 70); T_EQ(pc_get_u32(r.p + 4 + 4 * 28), 4800);       //duration of the first pass
  T_EQ(pc_get_u32(r.p + 4 + 4 * 29), 1200 + 1); T_EQ(pc_get_u32(r.p + 4 + 4 * 30), 1500 + 1);
  T_EQ(pc_get_u32(r.p + 4 + 4 * 31), 30 + 1); T_EQ(pc_get_u32(r.p + 4 + 4 * 32), 1500 + 1);
  T_EQ(pc_get_u32(r.p + 4 + 4 * 33), 4800 + 1); T_EQ(pc_get_u32(r.p + 4 + 4 * 34), 4800 + 1);
}

//1.23 (fw 0.2.78, docs/protocol.md section 14 row 63): host requests close the modal screens. The mock UI runs its
//innermost modal loop (mock_ui_modal_pass: the touch scan's BUSY poll, then the yield check) with the timer poll beside
//it; the main loop's MAIN poll comes only once every screen has closed.
static uint32_t ui_run_modal(uint32_t max_ms)
{
  uint32_t t;

  for(t = 0; (t < max_ms) && mock.ui_modal; t++)
  {
    mock.now++;
    pc_poll(&S, PC_CTX_ISR);
    mock_ui_modal_pass(&S);
    mock_tx_release();
  }

  return t;
}

static uint32_t link_counter(int i)
{
  resp_t r = req_ctx(PC_CMD_GET_LINK_STATS, 0, 0, PC_CTX_ISR);

  T_EQ(pc_get_u16(r.p), PC_LINK_COUNTERS);
  return pc_get_u32(r.p + 4 + 4 * i);
}

static void busy_with_hold(uint8_t why, const char *text)
{
  resp_t   r;
  uint16_t seq;
  uint32_t refused = link_counter(69), writes = mock.ch_writes;

  mock.ui_modal  = 1;
  mock.ui_hold   = why;
  mock.ui_cancels = 0;
  mock_clear_resps();
  seq = next_seq++;
  push_frame(PC_CMD_SET_CHANNEL, seq, "\0\x01\0\x03", 4);
  ui_run_modal(5);

  //E_BUSY at once with the reason as detail and text; the screen stays open, nothing yields
  T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, PC_E_BUSY); T_EQ(pc_get_u16(r.p), why);
  T_EQ(r.len, 2 + strlen(text)); T_TRUE(!memcmp(r.p + 2, text, strlen(text)));
  T_EQ(mock.ui_modal, 1); T_EQ(mock.ui_cancels, 0); T_EQ(mock.ch_writes, writes); T_FALSE(pc_ui_yield_pending(&S));
  T_EQ(link_counter(69), refused + 1);

  //The step ends: the next request yields as usual (fw 0.2.94: one outside the read-only set, TEST_PATTERN)
  mock.ui_hold = 0;
  mock_clear_resps();
  seq = next_seq++;
  push_frame(PC_CMD_TEST_PATTERN, seq, "\4\0\0\0\0", 5);
  ui_run_modal(50);
  T_EQ(mock.ui_modal, 0); T_EQ(mock.ui_cancels, 1); T_EQ(mock_nresps, 0);
  pc_poll(&S, PC_CTX_MAIN);
  T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, 0);
  mock.now += PC_MODAL_MS + 1;
}

static void test_modal_yield(void)
{
  resp_t   r;
  uint16_t seq;
  uint32_t t, yields;

  setup(PC_FW_FPGA_VERSION);
  yields = link_counter(68);
  T_EQ(yields, 0); T_EQ(link_counter(69), 0);

  //A menu with a fold-out over it, the user idle in it: no request, nothing closes
  mock.ui_modal = 2;
  t = ui_run_modal(PC_MODAL_MS + 50);
  T_EQ(t, PC_MODAL_MS + 50); T_EQ(mock.ui_modal, 2); T_EQ(mock.ui_cancels, 0);

  //Commands answered from the ISR never yield: GET_STATUS reports the modal UI truthfully
  r = req_ctx(PC_CMD_GET_STATUS, 0, 0, PC_CTX_ISR);
  T_EQ(r.h.status, 0); T_EQ(r.p[3], PC_UI_MODAL);
  r = req_ctx(PC_CMD_PING, "y", 1, PC_CTX_ISR);
  T_EQ(r.h.status, 0);
  r = req_ctx(PC_CMD_GET_HEALTH, 0, 0, PC_CTX_ISR);
  T_EQ(r.h.status, 0);
  T_FALSE(pc_ui_yield_pending(&S)); T_EQ(mock.ui_modal, 2);

  //SET_CHANNEL: both screens unwind by their cancel paths, innermost first, then the main loop answers it
  mock_clear_resps();
  seq = next_seq++;
  push_frame(PC_CMD_SET_CHANNEL, seq, "\0\x01\0\x03", 4);
  t = ui_run_modal(100);
  T_TRUE(t <= 3);
  T_EQ(mock.ui_modal, 0); T_EQ(mock.ui_cancels, 2);
  T_EQ(mock_nresps, 0); T_EQ(mock.ch_writes, 0);                 //nothing ran outside the main loop
  T_TRUE(pc_ui_yield_pending(&S));
  push_frame(PC_CMD_GET_STATUS, next_seq++, 0, 0);               //queued behind the request: answered after it
  pc_poll(&S, PC_CTX_ISR);
  pc_poll(&S, PC_CTX_ISR);
  T_EQ(mock_nresps, 0);
  pc_poll(&S, PC_CTX_MAIN);
  T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, 0); T_EQ(mock.ch_writes, 1);
  T_FALSE(pc_ui_yield_pending(&S));
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(link_counter(68), yields + 1); T_EQ(link_counter(69), 0);

  //After the answer a screen opened again stays open (the MAIN poll cleared the request)
  mock.ui_modal = 1;
  mock.ui_cancels = 0;
  mock.now += PC_MODAL_MS + 1;
  ui_run_modal(20);
  T_EQ(mock.ui_modal, 1); T_EQ(mock.ui_cancels, 0);

  //The exceptions: E_BUSY with the reason, the screen stays
  busy_with_hold(PC_BUSY_CAL, "calibration measurement running");
  busy_with_hold(PC_BUSY_SAVE, "file save in progress");
  busy_with_hold(PC_BUSY_USB_DRIVE, "USB drive mode");

  //A hold that starts after the request asked to yield (the wizard's Calibrate tapped at that moment): E_BUSY then
  mock.ui_modal = 1;
  mock.ui_cancels = 0;
  mock_clear_resps();
  seq = next_seq++;
  push_frame(PC_CMD_SET_CHANNEL, seq, "\0\x01\0\x03", 4);
  pc_poll(&S, PC_CTX_ISR);
  T_TRUE(pc_ui_yield_pending(&S));
  mock.ui_hold = PC_BUSY_CAL;
  T_FALSE(pc_ui_yield_pending(&S));
  ui_run_modal(3);
  T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, PC_E_BUSY); T_EQ(pc_get_u16(r.p), PC_BUSY_CAL);
  T_EQ(mock.ui_modal, 1);
  mock.ui_hold = 0;

  //A UI pass with no yield check (auto set, a step that must finish): E_BUSY detail 2 after PC_YIELD_MS
  mock_clear_resps();
  seq = next_seq++;
  push_frame(PC_CMD_SET_CHANNEL, seq, "\0\x01\0\x03", 4);
  for(t = 0; (t < PC_YIELD_MS + 10) && !mock_nresps; t++)
  {
    mock.now++;
    pc_poll(&S, PC_CTX_ISR);
    pc_poll(&S, PC_CTX_BUSY);
    mock_tx_release();
  }
  T_TRUE(t >= PC_YIELD_MS); T_TRUE(t <= PC_YIELD_MS + 2);
  T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, PC_E_BUSY); T_EQ(pc_get_u16(r.p), PC_BUSY_NO_YIELD);
  T_TRUE(!memcmp(r.p + 2, "UI did not return to the main screen", 36));
  T_FALSE(pc_ui_yield_pending(&S)); T_EQ(mock.ch_writes, 1);
  T_EQ(mock.ui_modal, 1);

  //Not modal (the main loop runs): requests wait for it, nothing yields
  pc_poll(&S, PC_CTX_MAIN);
  mock_clear_resps();
  seq = next_seq++;
  push_frame(PC_CMD_GET_CHANNEL, seq, "\0", 1);
  pc_poll(&S, PC_CTX_ISR);
  pc_poll(&S, PC_CTX_BUSY);
  T_FALSE(pc_ui_yield_pending(&S)); T_EQ(mock_nresps, 0);
  pc_poll(&S, PC_CTX_MAIN);
  T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, 0);
  mock.ui_modal = 0;
}

//fw 0.2.94 (docs-guide 14:15: screenshots of Settings, menus, viewers came out as the screen after the menu closed):
//read-only requests (F_MODAL: READ_SCREEN, GET_CHANNEL / TIMEBASE / TRIGGER / DECIM / SEQ / GEN / CAL, READ_BODE) are
//answered at the modal loop's yield check and the screens stay open; state-changing ones still unwind them (1.23)
static void test_modal_read_only(void)
{
  extern uint16_t mock_screen_pixel(uint32_t row, uint32_t x);
  uint8_t  q[4];
  resp_t   r;
  uint16_t seq, seq2;
  uint32_t t, refused;

  setup(PC_FW_FPGA_VERSION);
  mock.ui_modal = 2;
  mock.ui_cancels = 0;
  ui_run_modal(PC_MODAL_MS + 5);
  refused = link_counter(69);

  //A screenshot of the open screens, 40 rows at a time: answered inside the modal loop, nothing closes, no MAIN poll
  pc_put_u16(q, 0); pc_put_u16(q + 2, 40);
  mock_clear_resps();
  seq = next_seq++;
  push_frame(PC_CMD_READ_SCREEN, seq, q, 4);
  t = ui_run_modal(5);
  T_EQ(t, 5); T_EQ(mock.ui_modal, 2); T_EQ(mock.ui_cancels, 0);
  T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, 0); T_EQ(r.len, 8 + 40 * 800 * 2);
  T_EQ(pc_get_u16(r.p + 8 + 2 * 7), mock_screen_pixel(0, 7));
  T_FALSE(pc_ui_yield_pending(&S)); T_FALSE(pc_ui_modal_pending(&S));

  //The GET_* that only read the settings: the same, one after the other
  mock_clear_resps();
  seq = next_seq++;
  push_frame(PC_CMD_GET_CHANNEL, seq, "\1", 1);
  seq2 = next_seq++;
  push_frame(PC_CMD_GET_TRIGGER, seq2, 0, 0);
  ui_run_modal(10);
  T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, 0);
  T_TRUE(find_resp(seq2, &r)); T_EQ(r.h.status, 0);
  T_EQ(mock.ui_modal, 2); T_EQ(mock.ui_cancels, 0);

  //Only the yield check answers them: the touch scan's BUSY poll and the timer poll leave them queued
  mock_clear_resps();
  seq = next_seq++;
  push_frame(PC_CMD_READ_SCREEN, seq, q, 4);
  pc_poll(&S, PC_CTX_ISR);
  pc_poll(&S, PC_CTX_BUSY);
  T_EQ(mock_nresps, 0); T_TRUE(pc_ui_modal_pending(&S)); T_FALSE(pc_ui_yield_pending(&S));
  mock_ui_modal_pass(&S);
  T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, 0); T_FALSE(pc_ui_modal_pending(&S));
  T_EQ(mock.ui_modal, 2);

  //A state-changing request behind a screenshot: the screenshot first (the menus open), then the screens unwind
  mock_clear_resps();
  seq = next_seq++;
  push_frame(PC_CMD_READ_SCREEN, seq, q, 4);
  seq2 = next_seq++;
  push_frame(PC_CMD_SET_CHANNEL, seq2, "\0\0", 2);
  mock.now++;
  pc_poll(&S, PC_CTX_ISR);
  mock_ui_modal_pass(&S);
  T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, 0);
  T_EQ(mock.ui_modal, 1);                 //the same yield check then asks the screens to close for SET_CHANNEL
  ui_run_modal(10);
  T_EQ(mock.ui_modal, 0); T_EQ(mock.ui_cancels, 2);
  pc_poll(&S, PC_CTX_MAIN);
  T_TRUE(find_resp(seq2, &r)); T_EQ(r.h.status, 0);

  //A hold (a calibration step): E_BUSY with its reason at once, as for a yield (row 63)
  mock.ui_modal = 1;
  mock.ui_cancels = 0;
  mock.now += PC_MODAL_MS + 1;
  ui_run_modal(2);
  mock.ui_hold = PC_BUSY_CAL;
  mock_clear_resps();
  seq = next_seq++;
  push_frame(PC_CMD_READ_SCREEN, seq, q, 4);
  ui_run_modal(3);
  T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, PC_E_BUSY); T_EQ(pc_get_u16(r.p), PC_BUSY_CAL);
  T_EQ(mock.ui_modal, 1); T_EQ(link_counter(69), refused + 1);
  mock.ui_hold = 0;

  //A UI pass with no yield check (auto set): E_BUSY detail 2 after PC_YIELD_MS
  mock_clear_resps();
  seq = next_seq++;
  push_frame(PC_CMD_READ_SCREEN, seq, q, 4);
  for(t = 0; (t < PC_YIELD_MS + 10) && !mock_nresps; t++)
  {
    mock.now++;
    pc_poll(&S, PC_CTX_ISR);
    pc_poll(&S, PC_CTX_BUSY);
    mock_tx_release();
  }
  T_TRUE(t >= PC_YIELD_MS); T_TRUE(t <= PC_YIELD_MS + 2);
  T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, PC_E_BUSY); T_EQ(pc_get_u16(r.p), PC_BUSY_NO_YIELD);
  T_FALSE(pc_ui_modal_pending(&S)); T_EQ(mock.ui_modal, 1);

  //Not modal (the main loop runs): a screenshot waits for the main loop as before
  pc_poll(&S, PC_CTX_MAIN);
  mock_clear_resps();
  seq = next_seq++;
  push_frame(PC_CMD_READ_SCREEN, seq, q, 4);
  pc_poll(&S, PC_CTX_ISR);
  pc_poll(&S, PC_CTX_BUSY);
  T_FALSE(pc_ui_modal_pending(&S)); T_EQ(mock_nresps, 0);
  pc_poll(&S, PC_CTX_MAIN);
  T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, 0);
  mock.ui_modal = 0;
}

//fw 0.2.96 (bench 2026-10-20 15:25, fw 0.2.95: tools/screenshots.py with Diagnostics open drew the Spectrum's waterfall
//and later the Frequency response into the Diagnostics frame and never left it). Diagnostics is a main-loop screen over
//the view, so the modal yield never reached it: a state-changing request now leaves it by Back before its handler
//runs (pc_hal_ui_leave_screen), a read-only one (and the F_BUSY set) is answered with it open
static void diag_screen_seq(uint8_t view)
{
  extern uint8_t mock_display_mode;
  uint8_t  q[4], tb[8], run[4] = { 1, 0, 0, 0 };
  resp_t   r;
  uint32_t yields = link_counter(68);

  mock_display_mode = view;
  mock.ui_screen = 1;
  mock.ui_screen_leaves = 0;
  mock.under_screen = 0;
  pc_put_u16(q, 0); pc_put_u16(q + 2, 40);

  //Read-only and F_BUSY requests: answered, Diagnostics stays, the screenshot is of Diagnostics
  r = req(PC_CMD_READ_SCREEN, q, 4);
  T_EQ(r.h.status, 0); T_EQ(mock.screen_read_under, 1);
  r = req(PC_CMD_GET_CHANNEL, "\0", 1);
  T_EQ(r.h.status, 0);
  r = req(PC_CMD_GET_TIMEBASE, 0, 0);
  T_EQ(r.h.status, 0);
  r = req(PC_CMD_GET_STATUS, 0, 0);
  T_EQ(r.h.status, 0);
  r = req(PC_CMD_PING, "d", 1);
  T_EQ(r.h.status, 0);
  T_EQ(mock.ui_screen, 1); T_EQ(mock.ui_screen_leaves, 0); T_EQ(link_counter(68), yields);

  //tools/screenshots.py "scope": SET_CHANNEL x2, SET_TIMEBASE, RUN, then READ_SCREEN. The first one leaves Diagnostics
  //before it writes anything; nothing is drawn under the screen; the screenshot is of the view
  r = req(PC_CMD_SET_CHANNEL, "\0\x01\0\x03", 4);
  T_EQ(r.h.status, 0);
  T_EQ(mock.ui_screen, 0); T_EQ(mock.ui_screen_leaves, 1); T_EQ(mock.under_screen, 0);
  T_EQ(link_counter(68), yields + 1);
  r = req(PC_CMD_SET_CHANNEL, "\1\x01\0\x03", 4);
  T_EQ(r.h.status, 0);
  memset(tb, 0, 8); pc_put_u32(tb + 4, 21);
  r = req(PC_CMD_SET_TIMEBASE, tb, 8);
  T_EQ(r.h.status, 0);
  r = req(PC_CMD_SET_ACQ_STATE, run, 4);
  T_EQ(r.h.status, 0);
  r = req(PC_CMD_READ_SCREEN, q, 4);
  T_EQ(r.h.status, 0); T_EQ(mock.screen_read_under, 0);
  T_EQ(mock.ui_screen_leaves, 1); T_EQ(link_counter(68), yields + 1);

  //SET_TIMEBASE alone, Diagnostics opened again: the same
  mock.ui_screen = 1;
  r = req(PC_CMD_SET_TIMEBASE, tb, 8);
  T_EQ(r.h.status, 0); T_EQ(mock.ui_screen, 0); T_EQ(mock.ui_screen_leaves, 2); T_EQ(mock.under_screen, 0);
  r = req(PC_CMD_READ_SCREEN, q, 4);
  T_EQ(r.h.status, 0); T_EQ(mock.screen_read_under, 0);

  //The calibration wizard open over Diagnostics (a modal loop inside it): the wizard cancels by the yield, then the
  //main loop leaves Diagnostics before the request runs
  mock.ui_screen = 1;
  mock.ui_modal = 1;
  mock.ui_cancels = 0;
  mock.now += PC_MODAL_MS + 1;
  ui_run_modal(2);
  mock_clear_resps();
  {
    uint16_t seq = next_seq++;

    push_frame(PC_CMD_SET_TIMEBASE, seq, tb, 8);
    ui_run_modal(20);
    T_EQ(mock.ui_modal, 0); T_EQ(mock.ui_cancels, 1); T_EQ(mock.ui_screen, 1); T_EQ(mock_nresps, 0);
    pc_poll(&S, PC_CTX_MAIN);
    T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, 0);
  }
  T_EQ(mock.ui_screen, 0); T_EQ(mock.ui_screen_leaves, 3); T_EQ(mock.under_screen, 0);

  mock_display_mode = 0;
}

static void test_main_screen_leave(void)
{
  uint8_t  p[16];
  resp_t   r;

  //Diagnostics over the Spectrum analyser (display mode 1), then over the Frequency response (5)
  setup(PC_FW_FPGA_VERSION);
  diag_screen_seq(1);
  setup(PC_FW_FPGA_VERSION);
  diag_screen_seq(5);

  //tools/screenshots.py "frequency-response": BODE_CTRL open, then run, with Diagnostics open: it leaves first
  setup(PC_FW_FPGA_VERSION);
  mock.ui_screen = 1;
  memset(p, 0, sizeof(p));
  p[0] = 9;
  r = req(PC_CMD_BODE_CTRL, p, 16);
  T_EQ(r.h.status, 0); T_EQ(mock.ui_screen, 0); T_EQ(mock.ui_screen_leaves, 1); T_EQ(mock.under_screen, 0);
  mock.ui_screen = 1;
  p[0] = 1; pc_put_u32(p + 4, 10000); pc_put_u32(p + 8, 10000000); pc_put_u16(p + 12, 40);
  r = req(PC_CMD_BODE_CTRL, p, 16);
  T_EQ(r.h.status, 0); T_EQ(mock.ui_screen, 0); T_EQ(mock.ui_screen_leaves, 2); T_EQ(mock.under_screen, 0);
  //READ_BODE is read-only: answered with Diagnostics open
  mock.ui_screen = 1;
  memset(p, 0, 8);
  r = req(PC_CMD_READ_BODE, p, 8);
  T_EQ(r.h.status, 0); T_EQ(mock.ui_screen, 1); T_EQ(mock.ui_screen_leaves, 2);
  mock.ui_screen = 0;
}

static void test_isr_context(void)
{
  resp_t r;
  uint32_t k;

  //The 1 ms tick poll answers the safe set at once
  setup(PC_FW_FPGA_VERSION);
  r = req_ctx(PC_CMD_PING, "x", 1, PC_CTX_ISR);
  T_EQ(r.h.status, 0); T_EQ(r.len, 1);
  r = req_ctx(PC_CMD_GET_STATUS, 0, 0, PC_CTX_ISR);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_STATUS_LEN); T_EQ(r.p[0], PC_SHARED);

  //...and leaves everything else for the main loop: no E_BUSY while the main loop runs (1.23: a modal UI is asked to
  //yield and E_BUSY comes only after PC_MODAL_MS + PC_YIELD_MS without a MAIN poll, test_modal_yield)
  mock_clear_resps();
  push_frame(PC_CMD_SET_CHANNEL, 2000, "\0\x01\0\x03", 4);
  for(k=0;k<1000;k++)
  {
    mock.now++;
    pc_poll(&S, PC_CTX_ISR);
  }
  T_EQ(mock_nresps, 0); T_EQ(mock.ch_writes, 0);
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock_nresps, 1); T_EQ(decode(&mock_resps[0]).h.status, 0); T_EQ(mock.ch_writes, 1);

  //FPGA commands stay on the main loop
  mock_clear_resps();
  push_frame(PC_CMD_ARM, 2001, 0, 0);
  pc_poll(&S, PC_CTX_ISR);
  T_EQ(mock_nresps, 0); T_EQ(mock.arms, 0);
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock.arms, 1);

  //Never nests into a running poll or a UI hook
  S.in_poll = 1;
  mock_clear_resps();
  push_frame(PC_CMD_PING, 2002, "y", 1);
  pc_poll(&S, PC_CTX_ISR);
  T_EQ(mock_nresps, 0);
  S.in_poll = 0;
  pc_poll(&S, PC_CTX_ISR);
  T_EQ(mock_nresps, 1);
}

static void test_transport_window(void)
{
  uint16_t s1, s2;

  setup(PC_FW_FPGA_VERSION);

  //One response in flight: the next request waits until the TX staging buffer is free
  mock.tx_hold = 1;
  mock_clear_resps();
  s1 = next_seq++; s2 = next_seq++;
  push_frame(PC_CMD_PING, s1, "a", 1);
  push_frame(PC_CMD_PING, s2, "b", 1);
  pc_poll(&S, PC_CTX_MAIN);
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock_nresps, 1); T_EQ(decode(&mock_resps[0]).h.seq, s1);
  mock_tx_release();
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock_nresps, 2); T_EQ(decode(&mock_resps[1]).h.seq, s2);

  //Bad payload CRC: E_BAD_CRC with the request's cmd and seq
  {
    uint8_t f[64];
    uint32_t n;
    resp_t d;

    mock.tx_hold = 0;
    mock_tx_release();
    mock_clear_resps();
    memcpy(f + 16, "xyz", 3);
    n = pc_frame_finish(f, PC_CMD_PING, 4242, 0, 0, 3);
    f[17] ^= 1;
    mock_rx_push(f, n);
    pc_poll(&S, PC_CTX_MAIN);
    T_EQ(mock_nresps, 1);
    d = decode(&mock_resps[0]);
    T_TRUE(d.ok); T_EQ(d.h.status, PC_E_BAD_CRC); T_EQ(d.h.seq, 4242); T_EQ(d.h.cmd, PC_CMD_PING);

    //GET_BAD_FRAME returns the damaged request byte for byte
    {
      resp_t b = req(PC_CMD_GET_BAD_FRAME, 0, 0);
      T_EQ(b.h.status, 0); T_EQ(pc_get_u32(b.p), 1); T_EQ(pc_get_u16(b.p + 8), n);
      T_MEM(b.p + 12, f, n);
      mock_clear_resps();
    }

    //Header CRC error: no answer at all
    mock_clear_resps();
    n = pc_frame_finish(f, PC_CMD_PING, 4243, 0, 0, 0);
    f[15] ^= 1;
    mock_rx_push(f, n);
    pc_poll(&S, PC_CTX_MAIN);
    T_EQ(mock_nresps, 0);

    //Oversize: E_BAD_LEN
    n = pc_frame_finish(f, PC_CMD_PING, 4244, 0, 0, 0);
    pc_put_u32(f + 10, 600); pc_put_u16(f + 14, pc_crc16(f, 14));
    mock_rx_push(f, 16);
    pc_poll(&S, PC_CTX_MAIN);
    T_EQ(mock_nresps, 1); T_EQ(decode(&mock_resps[0]).h.status, PC_E_BAD_LEN);

    //The parser now skips the 604 announced bytes; the host stops sending, 100 ms later it hunts again
    mock.now += 150;
    pc_poll(&S, PC_CTX_MAIN);
    T_EQ(S.parser.stats.timeouts, 1);
  }

  //PING echoes up to 492 bytes
  {
    uint8_t big[492];
    resp_t r;
    uint32_t i;
    for(i=0;i<492;i++) big[i] = (uint8_t)(i ^ 0x5A);
    r = req(PC_CMD_PING, big, 492);
    T_EQ(r.len, 492); T_MEM(r.p, big, 492);
  }
}

//settings_seq follows changes from either side; captures carry the seq they were armed with
static void test_settings_seq(void)
{
  uint8_t p[12];
  resp_t r;
  uint32_t s0, s1;

  setup(PC_FW_FPGA_VERSION);
  r = status();
  s0 = pc_get_u32(r.p + 32);
  T_EQ(pc_get_u32(r.p + 36), PC_SEQ_INVALID);                  //no capture yet
  r = status();
  T_EQ(pc_get_u32(r.p + 32), s0);                              //nothing changed

  //The user changes the range on the screen
  mock.ch[0].range = 2;
  r = status();
  s1 = pc_get_u32(r.p + 32);
  T_EQ(s1, s0 + 1);

  //The host changes the timebase; the next status shows it
  memset(p, 0, 12); pc_put_u32(p + 4, 20);
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  r = status();
  T_EQ(pc_get_u32(r.p + 32), s1 + 1);

  //A raw divider counts, and so does dropping it when the UI selects a time base again
  p[0] = 1; pc_put_u32(p + 4, 7);
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  r = status();
  T_EQ(pc_get_u32(r.p + 32), s1 + 2);
  mock.tb.timeperdiv = 25;
  r = status();
  T_EQ(pc_get_u32(r.p + 32), s1 + 3); T_EQ(S.tb_raw, 0);

  //Never the invalid value: the counter skips it
  S.settings_seq = PC_SEQ_INVALID - 1;
  mock.ch[1].coupling = 1;
  r = status();
  T_EQ(pc_get_u32(r.p + 32), 0);
}

//UI captures through the 1.00o5 hooks: capture_id, origin, settings, GET_CAPTURE_INFO
static void test_ui_capture(void)
{
  resp_t r;
  uint32_t seq;

  setup(PC_FW_FPGA_VERSION);
  mock.polls_to_trigger = 0;                                   //0x18 reads 1 at the UI capture's DONE
  r = status();
  seq = pc_get_u32(r.p + 32);
  T_EQ(r.p[40], PC_RUN_RUN);

  ui_capture(500);
  r = status();
  T_EQ(pc_get_u32(r.p + 4), 1); T_EQ(r.p[1], PC_ACQ_IDLE);    //acq_state is the host single's only
  T_EQ(pc_get_u16(r.p + 8), 500); T_EQ(pc_get_u16(r.p + 10), 500 + 8192 - 750);
  T_EQ(pc_get_u32(r.p + 36), seq); T_EQ(r.p[41], PC_ORIGIN_UI_RUN);

  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p), 1); T_EQ(pc_get_u32(r.p + 4), seq); T_EQ(r.p[8], PC_ORIGIN_UI_RUN);
  T_EQ(r.p[9] & 0x13, 0x01); T_EQ(pc_get_u16(r.p + 10), 500); T_EQ(pc_get_u16(r.p + 12), 500 + 8192 - 750);
  T_EQ(pc_get_u32(r.p + 28), 1500); T_EQ(pc_get_u32(r.p + 32), 3000);

  //Settings changed while the capture ran: capture_settings_seq invalid, flag bit 4
  pc_ui_capture_start(&S);
  mock.ch[0].range = 1;
  pc_ui_capture_addr(&S, 600);
  pc_ui_capture_done(&S);
  r = status();
  T_EQ(pc_get_u32(r.p + 4), 2); T_EQ(pc_get_u32(r.p + 36), PC_SEQ_INVALID);
  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(r.p[9] & 0x10, 0x10); T_EQ(r.p[37], 5);                 //CH1 range as armed, not the new 1

  //A DONE without a conversion start (1.00o5 re-processes a finished conversion while the arm gate holds) is not a new
  //capture
  pc_ui_capture_addr(&S, 600);
  pc_ui_capture_done(&S);
  r = status();
  T_EQ(pc_get_u32(r.p + 4), 2);

  //UI single trigger mode
  mock.trg.ui_mode = 1;
  ui_capture(10);
  r = status();
  T_EQ(r.p[41], PC_ORIGIN_UI_SINGLE); T_EQ(pc_get_u16(r.p + 10), (10 + 8192 - 750) % 8192);
}

//READ_RAW of a UI capture: served while the ring holds it, held until the capture in flight finishes in RUN
static void test_read_raw_hold(void)
{
  uint8_t p[16];
  resp_t r;
  uint16_t seq;
  int k;

  setup(PC_FW_FPGA_VERSION);
  memset(p, 0, 16); p[0] = 0x01; p[1] = 1; pc_put_u32(p + 8, 8);

  //Finished UI capture, not yet re-armed: answered at once
  ui_capture(300);
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p), 1); T_EQ(pc_get_u16(r.p + 4), 300 - 750 + 8192);

  //The UI armed the next one: the request waits and the UI may not re-arm after it
  pc_ui_capture_start(&S);
  mock.ui_armed = 1;
  mock_clear_resps();
  seq = next_seq++;
  push_frame(PC_CMD_READ_RAW, seq, p, 16);
  for(k=0;k<20;k++) { pc_poll(&S, PC_CTX_MAIN); mock.now++; }
  T_EQ(mock_nresps, 0); T_EQ(pc_ui_arm_allowed(&S), 0);

  //PING meanwhile waits too (one request at a time), but the timer poll keeps the link alive
  pc_ui_capture_addr(&S, 1000);
  pc_ui_capture_done(&S);
  mock.ui_armed = 0;
  pc_poll(&S, PC_CTX_MAIN);
  T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p), 2); T_EQ(pc_get_u16(r.p + 4), 250);
  T_EQ(pc_ui_arm_allowed(&S), 1);

  //No capture finishes within PC_HOLD_MS: E_BUSY detail 1, the UI may arm again
  pc_ui_capture_start(&S);
  mock.ui_armed = 1;
  mock_clear_resps();
  seq = next_seq++;
  push_frame(PC_CMD_READ_RAW, seq, p, 16);
  pc_poll(&S, PC_CTX_MAIN);
  mock.now += PC_HOLD_MS - 1;
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock_nresps, 0);
  mock.now += 1;
  pc_poll(&S, PC_CTX_MAIN);
  T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, PC_E_BUSY); T_EQ(pc_get_u16(r.p), 1);
  T_EQ(pc_ui_arm_allowed(&S), 1);

  //A USB reset drops a held request and releases the UI (a "#RESET" line is only parsed after the hold ends)
  mock_clear_resps();
  push_frame(PC_CMD_READ_RAW, next_seq++, p, 16);
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(pc_ui_arm_allowed(&S), 0);
  mock.link_events = PC_LINK_RESET;
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(pc_ui_arm_allowed(&S), 1); T_EQ(mock_nresps, 0);

  //Stopped with the ring overwritten (STOP while a UI capture was armed): E_STATE detail 1
  mock.ui_run = 0;
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), 1);

  //ANY reads the ring as it is
  p[3] = 0x01;
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, 0);
  p[3] = 0;

  //fw-roll: rolling (long time base, running): the stream overwrites the ring
  mock.long_mode = 1;
  mock.ui_run = 1;
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), 2);

  //Stopped in the long time base: as stopped in the short ones (the ring was overwritten: detail 1)
  mock.ui_run = 0;
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), 1);
  mock.long_mode = 0;
}

//1.30 (fw-hostkeep): one host single armed, done, then RUN / UI captures / STOP at the scope before the host reads it
static void host_single(void)
{
  resp_t r;

  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0);
  mock.polls_to_done = 3;
  r = wait_done(1000);
  T_EQ(r.h.status, 0); T_EQ(r.p[1], PC_ACQ_DONE);
}

//The UI's sampling reset overwrites the ring (the mock keeps its words otherwise)
static void ui_overwrite_ring(void)
{
  uint32_t c, a;

  for(c=0;c<4;c++)
    for(a=0;a<8192;a++)
      mock.ring[c][a] = (uint8_t)(mock.ring[c][a] ^ 0xA5);
}

static void test_host_keep(void)
{
  static uint8_t want[4][8192];
  uint8_t p[16], ci[4];
  resp_t r;
  uint32_t c, i, kept_id;
  uint16_t seq;
  int bad;

  setup(PC_FW_FPGA_VERSION);
  set_trigger(0x3B, 0, 0, 128, 1, 2000, 16000, 0, 0, &r);
  memset(ci, 0, 4); ci[0] = PC_CI_F_KEPT;

  //Nothing kept before the first host capture: GET_STATUS 24 = 0, KEPT reads E_STATE detail 6
  r = status();
  T_EQ(pc_get_u32(r.p + 24), 0);
  memset(p, 0, 16); p[0] = 0x0F; p[1] = 1; p[3] = PC_RAW_F_KEPT; pc_put_u32(p + 8, 8192);
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_STATE_NO_KEPT);
  r = req(PC_CMD_GET_CAPTURE_INFO, ci, 4);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_STATE_NO_KEPT);

  //Bad arguments: an unknown READ_RAW flag, KEPT with addr_mode 3, an unknown GET_CAPTURE_INFO flag
  p[3] = 0x04;
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 3);
  p[1] = 3; p[3] = PC_RAW_F_KEPT;
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 1);
  p[1] = 1;
  ci[0] = 0x02;
  r = req(PC_CMD_GET_CAPTURE_INFO, ci, 4);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);
  ci[0] = PC_CI_F_KEPT;

  //The bench case (2026-11-12): the host arms a single; the event comes; nobody reads it yet
  mock.ui_run = 1;
  host_single();
  kept_id = S.capture_id;
  r = status();
  T_EQ(pc_get_u32(r.p + 24), kept_id); T_EQ(r.p[41], PC_ORIGIN_HOST);
  r = req(PC_CMD_GET_CAPTURE_INFO, ci, 4);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p), kept_id); T_EQ(r.p[8], PC_ORIGIN_HOST);
  T_EQ(r.p[25], PC_KEPT_F_IS);                                         //in the ring, not read
  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(r.p[25], PC_KEPT_F_IS);                                         //the latest is the kept one
  for(c=0;c<4;c++)
    for(i=0;i<8192;i++)
      want[c][i] = mock.ring[c][(7292 + i) % 8192];

  //...the owner presses RUN: the first UI sampling reset copies the ring (once), then the UI overwrites it, several
  //captures finish and the last one is armed with no trigger coming
  pc_hal_ui_set_run(1);
  pc_ring_pre_reset(&S);
  ui_overwrite_ring();
  pc_ui_capture_start(&S);
  pc_ui_capture_addr(&S, 3000);
  pc_ui_capture_done(&S);
  ui_capture(4000);
  ui_capture(5000);
  pc_ring_pre_reset(&S);
  pc_ui_capture_start(&S);
  mock.ui_armed = 1;
  T_EQ(S.kept_state, PC_KEPT_COPY);

  r = status();
  T_EQ(pc_get_u32(r.p + 4), kept_id + 3); T_EQ(r.p[41], PC_ORIGIN_UI_RUN); T_EQ(pc_get_u32(r.p + 24), kept_id);
  r = req(PC_CMD_GET_CAPTURE_INFO, ci, 4);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p), kept_id); T_EQ(r.p[8], PC_ORIGIN_HOST);
  T_EQ(pc_get_u16(r.p + 12), 7292); T_EQ(pc_get_u32(r.p + 28), 2000); T_EQ(pc_get_u32(r.p + 32), 16000);
  T_EQ(r.p[25], PC_KEPT_F_IS | PC_KEPT_F_COPY);
  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(pc_get_u32(r.p), kept_id + 3); T_EQ(r.p[25], 0);

  //KEPT answers at once in RUN (no hold): the event's words, all four cores, relative to its capture start
  mock_clear_resps();
  seq = next_seq++;
  push_frame(PC_CMD_READ_RAW, seq, p, 16);
  pc_poll(&S, PC_CTX_MAIN);
  T_TRUE(find_resp(seq, &r));
  T_EQ(r.h.status, 0); T_EQ(r.len, 16 + 4 * 8192);
  T_EQ(pc_get_u32(r.p), kept_id); T_EQ(pc_get_u16(r.p + 4), 7292); T_EQ(pc_get_u16(r.p + 6), 8192);
  bad = 0;
  for(c=0;c<4;c++)
    for(i=0;i<8192;i++)
      if(r.p[16 + c * 8192 + i] != want[c][i]) bad++;
  T_EQ(bad, 0);
  T_EQ(pc_ui_arm_allowed(&S), 1);
  r = req(PC_CMD_GET_CAPTURE_INFO, ci, 4);
  T_EQ(r.p[25], PC_KEPT_F_IS | PC_KEPT_F_COPY | PC_KEPT_F_READ);

  //Interleaved CH2 relative to the trigger (B before A) and the 16-bit layout (low byte core A) from the copy
  memset(p, 0, 16); p[0] = 0x0C; p[1] = 2; p[2] = 1; p[3] = PC_RAW_F_KEPT; pc_put_u32(p + 4, (uint32_t)-150);
  pc_put_u32(p + 8, 300);
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u16(r.p + 4), 8142);
  bad = 0;
  for(i=0;i<300;i++)
    if((r.p[16 + 2 * i] != want[3][850 + i]) || (r.p[16 + 2 * i + 1] != want[2][850 + i])) bad++;
  T_EQ(bad, 0);
  p[0] = 0x03; p[1] = 1; p[2] = 2; pc_put_u32(p + 4, 8000); pc_put_u32(p + 8, 400);
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u16(r.p + 4), (7292 + 8000) % 8192); T_EQ(r.len, 16 + 800);
  bad = 0;
  for(i=0;i<400;i++)
    if(pc_get_u16(r.p + 16 + 2 * i) != (uint16_t)(want[0][(8000 + i) % 8192] | (want[1][(8000 + i) % 8192] << 8))) bad++;
  T_EQ(bad, 0);

  //The latest UI capture, as before: the plain READ_RAW holds in RUN, E_BUSY detail 1 when nothing finishes
  memset(p, 0, 16); p[0] = 0x01; p[1] = 1; pc_put_u32(p + 8, 8);
  mock_clear_resps();
  seq = next_seq++;
  push_frame(PC_CMD_READ_RAW, seq, p, 16);
  pc_poll(&S, PC_CTX_MAIN);
  mock.now += PC_HOLD_MS;
  pc_poll(&S, PC_CTX_MAIN);
  T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, PC_E_BUSY); T_EQ(pc_get_u16(r.p), PC_BUSY_CAPTURE);

  //STOP at the scope with that UI capture armed: plain reads "ring overwritten", KEPT still has the event
  pc_hal_ui_set_run(0);
  mock.ui_armed = 0;
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), 1);
  p[3] = PC_RAW_F_KEPT;
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p), kept_id); T_EQ(r.p[16], want[0][0]);

  //A host STOP keeps it too; only the next host ARM drops it
  r = req(PC_CMD_STOP, 0, 0);
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p), kept_id);
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0);
  T_EQ(pc_get_u32(r.p + 24), 0); T_EQ(S.kept_state, PC_KEPT_NONE);
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_STATE_NO_KEPT);
  r = req(PC_CMD_GET_CAPTURE_INFO, ci, 4);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_STATE_NO_KEPT);

  //The new single is kept in its place; a plain read marks it read; no copy while nothing else arms
  mock.polls_to_done = 3;
  r = wait_done(1000);
  T_EQ(r.p[1], PC_ACQ_DONE); kept_id = S.capture_id;
  T_EQ(pc_get_u32(r.p + 24), kept_id); T_EQ(S.kept_state, PC_KEPT_RING);
  p[3] = 0;
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p), kept_id);
  r = req(PC_CMD_GET_CAPTURE_INFO, ci, 4);
  T_EQ(r.p[25], PC_KEPT_F_IS | PC_KEPT_F_READ);
  memcpy(want[0], mock.ring[0], 8192);

  //Fault (b) when the screen's last capture is the kept host capture: RUN arms a UI capture that never finishes, then
  //STOP. The plain read is served from the copy (stopped: at once; in RUN: after the hold)
  pc_hal_ui_set_run(1);
  pc_ring_pre_reset(&S);
  ui_overwrite_ring();
  pc_ui_capture_start(&S);
  mock.ui_armed = 1;
  mock_clear_resps();
  seq = next_seq++;
  push_frame(PC_CMD_READ_RAW, seq, p, 16);
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock_nresps, 0);
  mock.now += PC_HOLD_MS;
  pc_poll(&S, PC_CTX_MAIN);
  T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p), kept_id);
  T_EQ(pc_get_u16(r.p + 4), 7292); T_EQ(r.p[16], want[0][7292]);
  T_EQ(pc_ui_arm_allowed(&S), 1);
  pc_hal_ui_set_run(0);
  mock.ui_armed = 0;
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p), kept_id); T_EQ(r.p[16], want[0][7292]);
}

//MCP chip: steady while DTR is up or traffic within 2 s (no pulse)
static void test_indicator(void)
{
  setup(PC_FW_FPGA_VERSION);
  //Off at boot: nothing to draw (the version text is there)
  mock.dtr = 0;
  pc_ui_service(&S);
  T_EQ(mock.indicator, -1);

  mock.dtr = 1;
  pc_ui_service(&S);
  T_EQ(mock.indicator, 1);

  T_EQ(pc_ui_chip_shown(&S), 1);
  (void)req(PC_CMD_PING, "z", 1);
  pc_ui_service(&S);
  T_EQ(mock.indicator, 1);                                       //no pulse on traffic

  //Redrawn periodically, not every pass
  {
    uint32_t n = mock.indicator_draws;
    pc_ui_service(&S);
    T_EQ(mock.indicator_draws, n);
    mock.now += PC_CHIP_REDRAW_MS;
    pc_ui_service(&S);
    T_EQ(mock.indicator_draws, n + 1);
  }

  //Port open without DTR: traffic keeps it on for 2 s
  mock.dtr = 0;
  pc_ui_service(&S);
  T_EQ(mock.indicator, 1);
  mock.now += PC_HOST_ACTIVE_MS;
  pc_ui_service(&S);
  T_EQ(mock.indicator, 0); T_EQ(pc_ui_chip_shown(&S), 0);
}

//SD sector commands: info, read, stage + write with every safety limit
static void sd_stage_all(const uint8_t *data, uint32_t n)
{
  uint8_t p[8 + 480];
  uint32_t off;
  resp_t r;

  for(off=0;off<n;off+=480)
  {
    uint32_t k = (n - off > 480) ? 480 : n - off;

    pc_put_u32(p, off); pc_put_u16(p + 4, (uint16_t)k); pc_put_u16(p + 6, 0);
    memcpy(p + 8, data + off, k);
    r = req(PC_CMD_SD_STAGE, p, 8 + k);
    T_EQ(r.h.status, 0);
    if(pc_get_u32(r.p + 8) != pc_crc32(data + off, k)) { T_TRUE(0); break; }
  }
}

static resp_t sd_write(uint32_t sector, uint16_t count, uint8_t flags, uint32_t crc, uint32_t magic)
{
  uint8_t p[16];

  memset(p, 0, 16);
  pc_put_u32(p, sector); pc_put_u16(p + 4, count); p[6] = flags; pc_put_u32(p + 8, crc); pc_put_u32(p + 12, magic);
  return req(PC_CMD_SD_WRITE_SECTORS, p, 16);
}

static void test_sd(void)
{
  static uint8_t img[128 * 512];
  uint8_t p[16];
  resp_t r;
  uint32_t i, crc;

  setup(PC_FW_FPGA_VERSION);
  r = req(PC_CMD_GET_INFO, 0, 0);
  T_EQ(pc_get_u32(r.p + 20) & PC_CAP_SD_SECTORS, PC_CAP_SD_SECTORS);

  //SD_INFO: card, partition, write window, stage size, the three eGON headers
  r = req(PC_CMD_SD_INFO, "\x01", 1);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_SD_INFO_LEN); T_EQ(r.p[64], PC_ID_NOT_READ);
  T_EQ(pc_get_u32(r.p), MOCK_SD_SECTORS); T_EQ(pc_get_u32(r.p + 4), 2048); T_EQ(pc_get_u32(r.p + 8), 2048);
  T_EQ(pc_get_u32(r.p + 12), 65536);
  T_EQ(pc_get_u32(r.p + 16), 16);  T_EQ(r.p[20], 1); T_EQ(r.p[21], 1); T_EQ(pc_get_u32(r.p + 24), 8 * 512);
  T_EQ(pc_get_u32(r.p + 32), 80);  T_EQ(r.p[36], 0); T_EQ(r.p[37], 0);
  T_EQ(pc_get_u32(r.p + 48), 750); T_EQ(r.p[52], 2); T_EQ(r.p[53], 1); T_EQ(pc_get_u32(r.p + 56), 750 * 512);
  mock.sd[750 * 512 + 9000] ^= 1;                               //damaged image: checksum bad
  r = req(PC_CMD_SD_INFO, "\x01", 1);
  T_EQ(r.p[53], 2);
  r = req(PC_CMD_SD_INFO, "\x00", 1);
  T_EQ(r.p[53], 0); T_EQ(r.p[52], 2);                           //not checked without VERIFY
  r = req(PC_CMD_SD_INFO, "\x04", 1);
  T_EQ(r.h.status, PC_E_BAD_ARG);

  //SD_READ_SECTORS
  memset(p, 0, 16); pc_put_u32(p, 750); pc_put_u16(p + 4, 128);
  r = req(PC_CMD_SD_READ_SECTORS, p, 8);
  T_EQ(r.h.status, 0); T_EQ(r.len, 16 + 128 * 512);
  T_MEM(r.p + 16, mock.sd + 750 * 512, 128 * 512);
  T_EQ(pc_get_u32(r.p + 8), pc_crc32(mock.sd + 750 * 512, 128 * 512));
  pc_put_u16(p + 4, 129);
  r = req(PC_CMD_SD_READ_SECTORS, p, 8);      T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);
  pc_put_u32(p, MOCK_SD_SECTORS - 1); pc_put_u16(p + 4, 2);
  r = req(PC_CMD_SD_READ_SECTORS, p, 8);      T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);

  //Stage 128 sectors and write them to 750: read back equal, CRC answered
  for(i=0;i<sizeof(img);i++) img[i] = (uint8_t)(i * 7 + 3);
  sd_stage_all(img, sizeof(img));
  crc = pc_crc32(img, sizeof(img));
  r = sd_write(750, 128, 0, crc, PC_SD_WRITE_MAGIC);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p + 8), crc);
  T_MEM(mock.sd + 750 * 512, img, sizeof(img));

  //SD_STAGE is answered from the timer poll (no main-loop pass per 484-byte piece)
  {
    uint8_t s[12];
    pc_put_u32(s, 0); pc_put_u16(s + 4, 4); pc_put_u16(s + 6, 0); memcpy(s + 8, img, 4);
    r = req_ctx(PC_CMD_SD_STAGE, s, 12, PC_CTX_ISR);
    T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p + 8), pc_crc32(img, 4));
  }

  //Stage limits
  {
    uint8_t s[12];
    pc_put_u32(s, 65536 - 2); pc_put_u16(s + 4, 4); pc_put_u16(s + 6, 0); memset(s + 8, 0, 4);
    r = req(PC_CMD_SD_STAGE, s, 12);          T_EQ(r.h.status, PC_E_BAD_ARG);
    pc_put_u32(s, 0); pc_put_u16(s + 4, 3);
    r = req(PC_CMD_SD_STAGE, s, 12);          T_EQ(r.h.status, PC_E_BAD_LEN);
  }

  //Every refusal leaves the card untouched
  {
    uint32_t w = mock.sd_writes;
    r = sd_write(750, 1, 0, pc_crc32(img, 512), 0x12345678);      T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 12);
    r = sd_write(750, 1, 0, crc, PC_SD_WRITE_MAGIC);              T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 8);   //stage crc
    r = sd_write(709, 1, 0, pc_crc32(img, 512), PC_SD_WRITE_MAGIC); T_EQ(r.h.status, PC_E_BAD_ARG);                         //config
    r = sd_write(700, 16, 0, pc_crc32(img, 8192), PC_SD_WRITE_MAGIC); T_EQ(r.h.status, PC_E_BAD_ARG);                       //spans 708
    r = sd_write(16, 1, 0, pc_crc32(img, 512), PC_SD_WRITE_MAGIC);  T_EQ(r.h.status, PC_E_BAD_ARG);                         //bootloader
    r = sd_write(15, 1, PC_SD_WF_BOOT, pc_crc32(img, 512), PC_SD_WRITE_MAGIC); T_EQ(r.h.status, PC_E_BAD_ARG);              //below 16
    r = sd_write(2047, 2, 0, pc_crc32(img, 1024), PC_SD_WRITE_MAGIC); T_EQ(r.h.status, PC_E_BAD_ARG);                       //partition
    r = sd_write(800, 0, 0, 0, PC_SD_WRITE_MAGIC);                  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);
    r = sd_write(800, 1, 0x04, pc_crc32(img, 512), PC_SD_WRITE_MAGIC); T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 6);
    T_EQ(mock.sd_writes, w);
  }

  //With the flags the protected areas can be written
  r = sd_write(709, 1, PC_SD_WF_CONFIG, pc_crc32(img, 512), PC_SD_WRITE_MAGIC);   T_EQ(r.h.status, 0);
  r = sd_write(16, 1, PC_SD_WF_BOOT, pc_crc32(img, 512), PC_SD_WRITE_MAGIC);      T_EQ(r.h.status, 0);
  r = sd_write(2047, 1, 0, pc_crc32(img, 512), PC_SD_WRITE_MAGIC);                T_EQ(r.h.status, 0);

  //A partition below 2048 moves the window down
  pc_put_u32(mock.sd + 0x1BE + 8, 1500);
  r = req(PC_CMD_SD_INFO, "\0", 1);           T_EQ(pc_get_u32(r.p + 8), 1500);
  r = sd_write(1499, 2, 0, pc_crc32(img, 1024), PC_SD_WRITE_MAGIC);               T_EQ(r.h.status, PC_E_BAD_ARG);
  r = sd_write(1499, 1, 0, pc_crc32(img, 512), PC_SD_WRITE_MAGIC);                T_EQ(r.h.status, 0);

  //No partition table: writes off
  mock.sd[510] = 0;
  r = req(PC_CMD_SD_INFO, "\0", 1);           T_EQ(pc_get_u32(r.p + 4), 0); T_EQ(pc_get_u32(r.p + 8), 0);
  r = sd_write(800, 1, 0, pc_crc32(img, 512), PC_SD_WRITE_MAGIC);                 T_EQ(r.h.status, PC_E_STATE);
  mock.sd[510] = 0x55;

  //Driver error and verify mismatch
  mock.sd_fail_write = -2;
  r = sd_write(800, 1, 0, pc_crc32(img, 512), PC_SD_WRITE_MAGIC);                 T_EQ(r.h.status, PC_E_IO); T_EQ(pc_get_u16(r.p), 2);
  mock.sd_fail_write = 0; mock.sd_corrupt = 1;
  r = sd_write(800, 1, 0, pc_crc32(img, 512), PC_SD_WRITE_MAGIC);                 T_EQ(r.h.status, PC_E_IO); T_EQ(pc_get_u16(r.p), 0xFFFF);
  mock.sd_corrupt = 0;

  //No card
  mock.sd_sectors = 0;
  r = req(PC_CMD_SD_INFO, "\0", 1);           T_EQ(r.h.status, PC_E_IO);

  //A bitstream this firmware is not built for: the card stays reachable (the notice screen needs it)
  setup(0x9999);
  r = req(PC_CMD_SD_INFO, "\0", 1);           T_EQ(r.h.status, 0);
}

static void t_err_text(resp_t r, const char *text)
{
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);
  T_EQ(r.len, 2 + strlen(text)); T_MEM(r.p + 2, text, strlen(text));
}

static void mbr_part(uint32_t start)
{
  pc_put_u32(mock.sd + 0x1BE + 8, start);
  pc_ident_invalidate();
}

//fw 0.2.101: the write window ends at the partition, capped at PC_SD_LIMIT = 16384 (was 2048). fw 0.2.100's image is
//1510 sectors, 750..2259: it fits a card partitioned at 8192 and not one partitioned at 2048.
static void test_sd_window(void)
{
  static uint8_t img[1510 * 512];
  uint32_t off, n, w;
  resp_t r;

  setup(PC_FW_FPGA_VERSION);
  mock.sd_sectors = MOCK_SD_MAX_SECTORS;
  mock_sd_image(750, "eGON.EXE", 1510);
  memcpy(img, mock.sd + 750 * 512, sizeof(img));
  memset(mock.sd + 750 * 512, 0, sizeof(img));
  T_EQ(PC_SD_LIMIT, 16384);

  //Partition at 8192 (the owner's card): window [16, 8192), the whole image goes in and verifies
  mbr_part(8192);
  r = req(PC_CMD_SD_INFO, "\x01", 1);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p + 4), 8192); T_EQ(pc_get_u32(r.p + 8), 8192);
  for(off=0;off<1510;off+=n)
  {
    n = (1510 - off > 128) ? 128 : 1510 - off;
    sd_stage_all(img + off * 512, n * 512);
    r = sd_write(750 + off, (uint16_t)n, 0, pc_crc32(img + off * 512, n * 512), PC_SD_WRITE_MAGIC);
    T_EQ(r.h.status, 0);
  }
  T_MEM(mock.sd + 750 * 512, img, sizeof(img));
  r = req(PC_CMD_SD_INFO, "\x03", 1);
  T_EQ(pc_get_u32(r.p + 48), 750); T_EQ(r.p[52], 2); T_EQ(r.p[53], 1); T_EQ(pc_get_u32(r.p + 56), 1510 * 512);
  T_EQ(r.p[64], PC_ID_UNKNOWN); T_EQ(pc_get_u32(r.p + 96), 1510 * 512);   //read to its end (no identity record)

  //Partition at 2048 (the install guide up to 0.2.100): the last piece is refused, the text names both starts
  mbr_part(2048);
  r = req(PC_CMD_SD_INFO, "\0", 1);           T_EQ(pc_get_u32(r.p + 4), 2048); T_EQ(pc_get_u32(r.p + 8), 2048);
  w = mock.sd_writes;
  sd_stage_all(img + 1408 * 512, 102 * 512);
  r = sd_write(750 + 1408, 102, 0, pc_crc32(img + 1408 * 512, 102 * 512), PC_SD_WRITE_MAGIC);
  t_err_text(r, "partition starts at 2048: it must start at 2260 or later");
  T_EQ(mock.sd_writes, w);
  sd_stage_all(img, 512);
  r = sd_write(2047, 1, 0, pc_crc32(img, 512), PC_SD_WRITE_MAGIC);                T_EQ(r.h.status, 0);
  r = sd_write(2048, 1, 0, pc_crc32(img, 512), PC_SD_WRITE_MAGIC);
  t_err_text(r, "partition starts at 2048: it must start at 2049 or later");

  //The cap: a partition at 20000 still ends the window at 16384
  mbr_part(20000);
  r = req(PC_CMD_SD_INFO, "\0", 1);           T_EQ(pc_get_u32(r.p + 4), 20000); T_EQ(pc_get_u32(r.p + 8), 16384);
  r = sd_write(16383, 1, 0, pc_crc32(img, 512), PC_SD_WRITE_MAGIC);               T_EQ(r.h.status, 0);
  sd_stage_all(img, 1024);
  r = sd_write(16383, 2, 0, pc_crc32(img, 1024), PC_SD_WRITE_MAGIC);
  t_err_text(r, "past sector 16383, the end of the write window");

  //SD_INFO's length check and the card image identity use the same bound: an image may end at 16384, not past it
  mock_sd_image(750, "eGON.EXE", PC_SD_LIMIT - 750);
  pc_ident_invalidate();
  r = req(PC_CMD_SD_INFO, "\x03", 1);
  T_EQ(r.p[53], 1); T_EQ(pc_get_u32(r.p + 56), (PC_SD_LIMIT - 750) * 512); T_EQ(r.p[64], PC_ID_UNKNOWN);
  mock_sd_image(750, "eGON.EXE", PC_SD_LIMIT - 750 + 1);
  pc_ident_invalidate();
  r = req(PC_CMD_SD_INFO, "\x03", 1);
  T_EQ(r.p[53], 3); T_EQ(r.p[64], PC_ID_NO_IMAGE);
}

//EXT trigger (protocol 1.4)
static void test_ext_trigger(void)
{
  resp_t r;
  uint8_t g[20];

  setup(PC_FW_FPGA_VERSION);
  r = req(PC_CMD_GET_INFO, 0, 0);
  T_EQ(r.p[10], 2); T_EQ(pc_get_u16(r.p + 12), 8192); T_EQ(pc_get_u16(r.p + 28), 16382);
  T_EQ(pc_get_u32(r.p + 20) & PC_CAP_EXT_TRIGGER, PC_CAP_EXT_TRIGGER);
  T_EQ(r.p[1], 42);

  //Generator on, then EXT: the generator goes off
  memset(g, 0, 20); g[0] = 1; g[1] = 1;
  r = req(PC_CMD_SET_GEN, g, 20);
  T_EQ(r.h.status, 0); T_EQ(mock.gen_hw_en, 1);
  set_trigger(0x01, 2, 0, 0, 0, 0, 0, 0, 0, &r);
  T_EQ(r.h.status, 0); T_EQ(r.p[0], 2); T_EQ(mock.gen_hw_en, 0); T_EQ(mock.gen_en, 0);

  //...and cannot be switched on while EXT is the source
  r = req(PC_CMD_SET_GEN, g, 20);
  T_EQ(r.h.status, PC_E_STATE);
  g[1] = 0;
  r = req(PC_CMD_SET_GEN, g, 20);
  T_EQ(r.h.status, 0);

  //GET_STATUS byte 42: the FPGA 0x28 bits, read at MAIN polls
  mock.ext_status = 0x05;
  r = status();
  T_EQ(r.p[42], 0x05); T_TRUE(mock.ext_reads > 0);

  //A capture during which an EXT edge was seen: GET_CAPTURE_INFO flags bit 5
  r = req(PC_CMD_ARM, 0, 0);
  r = wait_done(100);
  T_EQ(r.p[1], PC_ACQ_DONE);
  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(r.p[9] & 0x20, 0x20); T_EQ(r.p[21], 2);
  mock.ext_status = 0;
  ui_capture(10);
  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(r.p[9] & 0x20, 0);

  //fw 0.2.72: legacy EXT shift, the ADC pipeline's words plus the capture stages' 4 / 3 (fw 0.2.79): 14 samples at
  //D >= 1, 12 at D 0 (fw-153f, 0x153F: 12 at D 0..3, 14 from D 4): fewer pretrigger words, GET_CAPTURE_INFO 70 the
  //shift in samples, the record start 0x14 - the words written, edge back at pretrigger
  {
    static const uint32_t divs[] = { 199, 9, 4, 3, 1, 0 };
    uint8_t p[8];
    int i;

    for(i=0;i<6;i++)
    {
      uint32_t sh = (divs[i] >= 4) ? 14 : 12;

      memset(p, 0, 8); p[0] = 1; pc_put_u32(p + 4, divs[i]);
      r = req(PC_CMD_SET_TIMEBASE, p, 8);
      T_EQ(r.h.status, 0);
      set_trigger(0x31, 2, 0, 0, 0, 200, 3000, 0, 0, &r);
      T_EQ(r.h.status, 0);
      r = req(PC_CMD_ARM, 0, 0);
      T_EQ(r.h.status, 0); T_EQ(mock.arm_pre, (200 - sh) / 2); T_EQ(mock.arm_total, 1500);
      r = wait_done(100);
      r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
      T_EQ(pc_get_u16(r.p + 70), sh);
      T_EQ(pc_get_u16(r.p + 12), (100 + 8192 - (200 - sh) / 2) % 8192);
    }

    //A pretrigger shorter than the shift: all of it, in whole words
    set_trigger(0x31, 2, 0, 0, 0, 2, 3000, 0, 0, &r);
    T_EQ(r.h.status, 0);
    r = req(PC_CMD_ARM, 0, 0);
    T_EQ(mock.arm_pre, 0);
    r = wait_done(100);
    r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
    T_EQ(pc_get_u16(r.p + 70), 2);
    T_EQ(pc_get_u16(r.p + 12), 100);

    //CH1 source: no shift
    set_trigger(0x31, 0, 0, 0, 0, 200, 3000, 0, 0, &r);
    r = req(PC_CMD_ARM, 0, 0);
    T_EQ(mock.arm_pre, 100);
    r = wait_done(100);
    r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
    T_EQ(pc_get_u16(r.p + 70), 0);
    set_trigger(0x01, 2, 0, 0, 0, 0, 0, 0, 0, &r);
  }

  //Back to CH1: generator allowed again
  set_trigger(0x01, 0, 0, 0, 0, 0, 0, 0, 0, &r);
  g[1] = 1;
  r = req(PC_CMD_SET_GEN, g, 20);
  T_EQ(r.h.status, 0);
}

//The timer-tick (ISR) and BUSY polls must never drive the FPGA bus: they can interrupt the main loop, or a UI busy
//loop, in the middle of a bit-banged FPGA transaction. Worst case for 0x1533: EXT caps, generator on, an armed
//capture, main-loop requests queued behind the safe set, the UI modal. Counts every mock HAL call that drives the bus.
static void test_fast_path_no_fpga(void)
{
  static const uint16_t safe[] = { PC_CMD_PING, PC_CMD_GET_INFO, PC_CMD_GET_STATUS, PC_CMD_GET_BATTERY,
                                   PC_CMD_GET_LINK_STATS, PC_CMD_GET_BAD_FRAME, PC_CMD_GET_EVENT_LOG,
                                   PC_CMD_GET_CAPTURE_INFO };
  static const int ctxs[] = { PC_CTX_ISR, PC_CTX_BUSY };
  resp_t r;
  uint8_t g[20];
  uint32_t ops, i, c, k;

  setup(PC_FW_FPGA_VERSION);
  r = req(PC_CMD_SET_REMOTE, "\1", 1);
  T_EQ(r.h.status, 0);
  memset(g, 0, 20); g[0] = 1; g[1] = 1;
  r = req(PC_CMD_SET_GEN, g, 20);
  T_EQ(r.h.status, 0);
  mock.ext_status = 0x06;
  mock.polls_to_trigger = -1; mock.polls_to_done = -1;
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0);
  r = status();
  T_EQ(r.p[42], 0x06);                                           //cached at the MAIN poll

  ops = mock.fpga_ops;

  for(c=0;c<2;c++)
  {
    for(i=0;i<sizeof(safe)/sizeof(safe[0]);i++)
    {
      r = req_ctx(safe[i], 0, 0, ctxs[c]);
      T_TRUE(r.h.status != 0xEEEE);
    }
    r = req_ctx(PC_CMD_SET_REMOTE, "\1", 1, ctxs[c]);
    T_EQ(r.h.status, 0);
    r = req_ctx(PC_CMD_GET_STATUS, 0, 0, ctxs[c]);
    T_EQ(r.p[42], 0x06);                                         //the cached byte, no 0x28 read
  }

  //FPGA requests queued while only fast polls run (UI not modal, then modal: 1.23 the yield request, session state only)
  for(k=0;k<2;k++)
  {
    mock_clear_resps();
    push_frame(PC_CMD_ARM, next_seq++, 0, 0);
    push_frame(PC_CMD_SET_CHANNEL, next_seq++, "\0\x01\0\x03", 4);
    push_frame(PC_CMD_FORCE, next_seq++, 0, 0);

    for(i=0;i<200;i++)
    {
      mock.now++;
      pc_poll(&S, PC_CTX_ISR);
      pc_poll(&S, PC_CTX_BUSY);
      mock_tx_release();
    }

    if(k == 0)
      mock.now += PC_MODAL_MS + 1;
  }

  T_EQ(mock.fpga_ops, ops);
  T_EQ(mock.arms, 1); T_EQ(mock.ch_writes, 0); T_EQ(mock.forces, 0);

  //Sanity: the counter sees the MAIN poll's own reads (acquisition service, 0x28)
  pc_poll(&S, PC_CTX_MAIN);
  T_TRUE(mock.fpga_ops > ops);
}

//A host opens the port (DTR 0 -> 1) and sends a main-loop request at once. The timer poll parses it before the
//main loop takes the DTR event: the request must still be answered (fw 0.2.10 and older dropped it: bench 0.2.8/0.2.9,
//the first TEST_PATTERN after a FEL load timed out)
static void test_dtr_up_keeps_request(void)
{
  uint8_t p[8];
  resp_t r;
  uint16_t seq;

  setup(PC_FW_FPGA_VERSION);
  memset(p, 0, 8); pc_put_u32(p, 492);

  mock_clear_resps();
  mock.link_events = PC_LINK_DTR_UP;
  seq = next_seq++;
  push_frame(PC_CMD_TEST_PATTERN, seq, p, 8);
  pc_poll(&S, PC_CTX_ISR);                                       //parsed, held for the main loop
  T_EQ(mock_nresps, 0);
  pc_poll(&S, PC_CTX_MAIN);
  T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, 0); T_EQ(r.len, 492);

  //The same with the DTR edge arriving while the request is already pending
  mock_clear_resps();
  seq = next_seq++;
  push_frame(PC_CMD_TEST_PATTERN, seq, p, 8);
  pc_poll(&S, PC_CTX_ISR);
  mock.link_events = PC_LINK_DTR_UP;
  pc_poll(&S, PC_CTX_MAIN);
  T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, 0);

  //A partial frame from before the DTR edge is still discarded: the next complete frame is parsed cleanly
  {
    uint8_t f[64];
    uint32_t n;

    mock_clear_resps();
    n = pc_frame_finish(f, PC_CMD_PING, 0x7000, 0, 0, 0);
    mock_rx_push(f, 10);                                         //10 of 16 header bytes, then the port is reopened
    pc_poll(&S, PC_CTX_ISR);
    mock.link_events = PC_LINK_DTR_UP;
    seq = next_seq++;
    push_frame(PC_CMD_PING, seq, "q", 1);
    pc_poll(&S, PC_CTX_ISR);
    pc_poll(&S, PC_CTX_ISR);
    T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, 0);
    (void)n;
  }
}

//GET_EVENT_LOG (protocol 1.5): answered from the timer poll, entries oldest first
static void test_event_log(void)
{
  resp_t r;

  setup(PC_FW_FPGA_VERSION);
  r = req_ctx(PC_CMD_GET_EVENT_LOG, 0, 0, PC_CTX_ISR);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u16(r.p), 3); T_EQ(pc_get_u32(r.p + 4), 77); T_EQ(pc_get_u32(r.p + 8), mock.now);
  T_EQ(r.len, 12 + 3 * 8 + 8 + 2 * 8 + 8 + 8); T_EQ(pc_get_u32(r.p + 12), 100); T_EQ(r.p[12 + 4], 1); T_EQ(r.p[12 + 8 + 4], 2);
  T_EQ(r.p[12 + 5], 0xA0); T_EQ(pc_get_u16(r.p + 12 + 6), 0x1234);

  //0.2.15: the reset snapshot after the entries
  T_EQ(pc_get_u16(r.p + 36), 2); T_EQ(pc_get_u16(r.p + 38), 1); T_EQ(pc_get_u32(r.p + 40), 95);
  T_EQ(pc_get_u32(r.p + 44), 90); T_EQ(r.p[48], 5); T_EQ(r.p[52 + 4], 1);

  //0.2.24: the bus-level ring after the snapshot
  T_EQ(pc_get_u16(r.p + 60), 1); T_EQ(pc_get_u16(r.p + 62), 0); T_EQ(pc_get_u32(r.p + 64), 9);
  T_EQ(pc_get_u32(r.p + 68), 120); T_EQ(r.p[72], 13); T_EQ(pc_get_u16(r.p + 74), 0x1814);

  //0.2.18: a plain read keeps the snapshot frozen; flag bit 0 re-arms it; other bits are refused
  {
    extern int mock_snap_rearms;
    int before = mock_snap_rearms;

    r = req_ctx(PC_CMD_GET_EVENT_LOG, "\x01", 1, PC_CTX_ISR);
    T_EQ(r.h.status, 0); T_EQ(mock_snap_rearms, before + 1);
    r = req_ctx(PC_CMD_GET_EVENT_LOG, 0, 0, PC_CTX_ISR);
    T_EQ(mock_snap_rearms, before + 1);
    T_EQ(pc_get_u16(r.p + 2), 0);                               //1.22: FPGA write trace off by default

    //1.22: bits 2:1 the FPGA write trace (event type 22): 2 on, 1 off, 0 unchanged, 3 refused; response u16 at 2 bit 0
    r = req_ctx(PC_CMD_GET_EVENT_LOG, "\x04", 1, PC_CTX_ISR);
    T_EQ(r.h.status, 0); T_EQ(mock.fpga_trace, 1); T_EQ(pc_get_u16(r.p + 2), 1); T_EQ(mock_snap_rearms, before + 1);
    r = req_ctx(PC_CMD_GET_EVENT_LOG, 0, 0, PC_CTX_ISR);
    T_EQ(mock.fpga_trace, 1); T_EQ(pc_get_u16(r.p + 2), 1);
    r = req_ctx(PC_CMD_GET_EVENT_LOG, "\x03", 1, PC_CTX_ISR);
    T_EQ(r.h.status, 0); T_EQ(mock.fpga_trace, 0); T_EQ(pc_get_u16(r.p + 2), 0); T_EQ(mock_snap_rearms, before + 2);
    r = req_ctx(PC_CMD_GET_EVENT_LOG, "\x06", 1, PC_CTX_ISR);
    T_EQ(r.h.status, PC_E_BAD_ARG);
    r = req_ctx(PC_CMD_GET_EVENT_LOG, "\x08", 1, PC_CTX_ISR);
    T_EQ(r.h.status, PC_E_BAD_ARG);
  }
}

static void test_fft_bench(void)
{
  extern uint32_t mock_fft_bench_reps;
  resp_t r;

  setup(PC_FW_FPGA_VERSION);

  //Main loop only, default 3 runs, at most 16
  r = req(PC_CMD_FFT_BENCH, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.len, 32); T_EQ(mock_fft_bench_reps, 3);
  T_EQ(pc_get_u16(r.p), 1); T_EQ(pc_get_u16(r.p + 8), 4096); T_EQ(pc_get_u32(r.p + 16), 6000);
  r = req(PC_CMD_FFT_BENCH, "", 1);
  T_EQ(r.h.status, 0); T_EQ(mock_fft_bench_reps, 16);
  r = req(PC_CMD_FFT_BENCH, "", 1);
  T_EQ(r.h.status, PC_E_BAD_ARG);

  //Also on an unknown bitstream (hardware independent)
  setup(0x9999);
  r = req(PC_CMD_FFT_BENCH, "", 1);
  T_EQ(r.h.status, 0); T_EQ(mock_fft_bench_reps, 1);
}

//READ_SCREEN (fw 0.2.70, cap SCREENSHOT): rows of the framebuffer the panel shows; the range and size checks match the
//simulator (mcp simulator.py _cmd_read_screen): E_BAD_ARG outside 0..480 or nrows 0, E_OVERFLOW detail 2 above 41 rows
static void test_read_screen(void)
{
  extern uint32_t mock_screen_calls;
  extern uint16_t mock_screen_pixel(uint32_t row, uint32_t x);
  uint8_t q[4];
  resp_t r;
  uint32_t row, x, bad;

  setup(PC_FW_FPGA_VERSION);
  r = req(PC_CMD_GET_INFO, 0, 0);
  T_EQ(pc_get_u32(r.p + 20) & PC_CAP_SCREENSHOT, PC_CAP_SCREENSHOT);
  T_EQ(pc_get_u16(r.p + 72), 800); T_EQ(pc_get_u16(r.p + 74), 480);

  //40 rows from 0 (the MCP's request size): header, then 40 x 800 RGB565 little-endian
  pc_put_u16(q, 0); pc_put_u16(q + 2, 40);
  r = req(PC_CMD_READ_SCREEN, q, 4);
  T_EQ(r.h.status, 0); T_EQ(r.len, 8 + 40 * 800 * 2);
  T_EQ(pc_get_u16(r.p), 800); T_EQ(pc_get_u16(r.p + 2), 0); T_EQ(pc_get_u16(r.p + 4), 40); T_EQ(pc_get_u16(r.p + 6), 1);
  for(bad=0, row=0;row<40;row++)
    for(x=0;x<800;x++)
      bad += pc_get_u16(r.p + 8 + (row * 800 + x) * 2) != mock_screen_pixel(row, x);
  T_EQ(bad, 0);

  //The last row; 41 rows (the most that fit) at the end of the screen
  pc_put_u16(q, 479); pc_put_u16(q + 2, 1);
  r = req(PC_CMD_READ_SCREEN, q, 4);
  T_EQ(r.h.status, 0); T_EQ(r.len, 8 + 1600); T_EQ(pc_get_u16(r.p + 2), 479); T_EQ(pc_get_u16(r.p + 4), 1);
  T_EQ(pc_get_u16(r.p + 8 + 799 * 2), mock_screen_pixel(479, 799));
  pc_put_u16(q, 439); pc_put_u16(q + 2, 41);
  r = req(PC_CMD_READ_SCREEN, q, 4);
  T_EQ(r.h.status, 0); T_EQ(r.len, 8 + 41 * 1600); T_EQ(pc_get_u16(r.p + 8), mock_screen_pixel(439, 0));

  //Out of range: row 480, nrows 0, past the last row, row 0xFFFF, an empty request (row 0, nrows 0)
  mock_screen_calls = 0;
  pc_put_u16(q, 480); pc_put_u16(q + 2, 1);
  r = req(PC_CMD_READ_SCREEN, q, 4);   T_EQ(r.h.status, PC_E_BAD_ARG);
  pc_put_u16(q, 0); pc_put_u16(q + 2, 0);
  r = req(PC_CMD_READ_SCREEN, q, 4);   T_EQ(r.h.status, PC_E_BAD_ARG);
  pc_put_u16(q, 470); pc_put_u16(q + 2, 11);
  r = req(PC_CMD_READ_SCREEN, q, 4);   T_EQ(r.h.status, PC_E_BAD_ARG);
  pc_put_u16(q, 0xFFFF); pc_put_u16(q + 2, 2);
  r = req(PC_CMD_READ_SCREEN, q, 4);   T_EQ(r.h.status, PC_E_BAD_ARG);
  r = req(PC_CMD_READ_SCREEN, 0, 0);   T_EQ(r.h.status, PC_E_BAD_ARG);

  //More than fits one response
  pc_put_u16(q, 0); pc_put_u16(q + 2, 42);
  r = req(PC_CMD_READ_SCREEN, q, 4);   T_EQ(r.h.status, PC_E_OVERFLOW); T_EQ(pc_get_u16(r.p), 2);
  T_EQ(mock_screen_calls, 0);

  //Main loop only: the timer tick leaves it queued, the next MAIN poll answers it
  mock_clear_resps();
  pc_put_u16(q, 0); pc_put_u16(q + 2, 1);
  push_frame(PC_CMD_READ_SCREEN, next_seq, q, 4);
  pc_poll(&S, PC_CTX_ISR);
  T_EQ(mock_nresps, 0); T_EQ(mock_screen_calls, 0);
  pc_poll(&S, PC_CTX_MAIN);
  T_TRUE(find_resp(next_seq, &r)); T_EQ(r.h.status, 0); T_EQ(mock_screen_calls, 1);
  next_seq++;

  //No FPGA involved: works on a bitstream this firmware is not built for (the notice screen can be read)
  setup(0x9999);
  r = req(PC_CMD_READ_SCREEN, q, 4);   T_EQ(r.h.status, 0);
}

//CAL_PROBE (1.21 provisional, fw 0.2.67): the wizard's zero measurement of one channel and range, UI stopped, no host
//capture pending, main loop only
static void test_cal_probe(void)
{
  extern uint32_t mock_cal_probe_calls;
  extern uint8_t  mock_cal_probe_ch, mock_cal_probe_range, mock_cal_probe_settle, mock_cal_probe_pre, mock_cal_probe_mode;
  uint8_t p[5];
  resp_t  r;

  setup(PC_FW_FPGA_VERSION);

  //UI running: refused, nothing measured
  mock.ui_run = 1;
  p[0] = 0; p[1] = 0;
  r = req(PC_CMD_CAL_PROBE, p, 2);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(mock_cal_probe_calls, 0);

  //Bad channel or range
  mock.ui_run = 0;
  p[0] = 2;
  r = req(PC_CMD_CAL_PROBE, p, 2);
  T_EQ(r.h.status, PC_E_BAD_ARG);
  p[0] = 1; p[1] = 6;
  r = req(PC_CMD_CAL_PROBE, p, 2);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(mock_cal_probe_calls, 0);

  p[1] = 0; p[2] = 16;
  r = req(PC_CMD_CAL_PROBE, p, 3);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(mock_cal_probe_calls, 0);

  p[2] = 0; p[3] = 2;
  r = req(PC_CMD_CAL_PROBE, p, 4);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(mock_cal_probe_calls, 0);

  p[3] = 0; p[4] = 2;
  r = req(PC_CMD_CAL_PROBE, p, 5);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(mock_cal_probe_calls, 0);

  //Settle reads, the write strobe and the wizard mode: passed on, echoed in the flags
  p[0] = 0; p[1] = 0; p[2] = 3; p[3] = 1; p[4] = 1;
  r = req(PC_CMD_CAL_PROBE, p, 5);
  T_EQ(r.h.status, 0); T_EQ(mock_cal_probe_settle, 3); T_EQ(mock_cal_probe_pre, 1); T_EQ(mock_cal_probe_mode, 1);
  T_EQ(r.p[7], 0x3C);

  //Bench 2026-10-19 (0.2.67 diagnostic image): the probe runs 1.5 s inside one main-loop poll; the next request found
  //the session "UI busy" and got E_BUSY. Now a request right after it is answered (here from a BUSY poll, as the
  //scope's own wait loops poll the link)
  r = req_ctx(PC_CMD_GET_STATUS, 0, 0, PC_CTX_BUSY);
  T_EQ(r.h.status, 0); T_EQ(r.p[3], PC_UI_IDLE);
  mock_cal_probe_calls = 0;

  //CH2, range 3, two bytes (settle and prestrobe 0): the packed measurement
  p[0] = 1; p[1] = 3;
  r = req(PC_CMD_CAL_PROBE, p, 2);
  T_EQ(r.h.status, 0); T_EQ(r.len, ACAL_PROBE_BYTES); T_EQ(r.len, 252); T_EQ(pc_get_u16(r.p + 248), 0);
  T_EQ(mock_cal_probe_calls, 1); T_EQ(mock_cal_probe_ch, 1); T_EQ(mock_cal_probe_range, 3); T_EQ(mock_cal_probe_settle, 0); T_EQ(mock_cal_probe_pre, 0); T_EQ(mock_cal_probe_mode, 0);
  T_EQ(r.p[0], 1); T_EQ(r.p[1], 3); T_EQ(pc_get_u16(r.p + 2), 0); T_EQ(r.p[4], ACAL_PT_NONE);
  T_EQ(pc_get_u16(r.p + 16), 800); T_EQ(pc_get_u16(r.p + 18), 812);
  T_EQ(pc_get_u16(r.p + 24 + 28 * ACAL_PT_F_ZERO), 812); T_EQ(r.p[24 + 28 * ACAL_PT_F_ZERO + 3], 64);
  T_EQ(pc_get_u32(r.p + 24 + 28 * ACAL_PT_F_ZERO + 4), 130 * 16);
  T_EQ(pc_get_u32(r.p + 24 + 28 * ACAL_PT_F_ZERO + 16), 126 * 16);

  //A host capture pending: refused
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0);
  mock.ui_run = 0;
  r = req(PC_CMD_CAL_PROBE, p, 2);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(mock_cal_probe_calls, 1);
}

static void test_spectrum(void)
{
  extern uint8_t  mock_display_mode;
  extern int32_t  mock_spec_total;
  extern uint32_t mock_spec_first, mock_spec_max;
  extern int      mock_spec_ch;
  uint8_t p[8];
  resp_t r;

  setup(PC_FW_FPGA_VERSION);

  //GET_STATUS byte 43 follows the display mode, from any poll context
  mock_display_mode = 0;
  r = req_ctx(PC_CMD_GET_STATUS, 0, 0, PC_CTX_ISR);
  T_EQ(r.p[43], 0);
  mock_display_mode = 1;
  r = req_ctx(PC_CMD_GET_STATUS, 0, 0, PC_CTX_ISR);
  T_EQ(r.p[43], 1);

  //READ_SPECTRUM: no spectrum shown, bad channel, then a 2049-bin spectrum read whole and in part
  memset(p, 0, sizeof(p));
  mock_spec_total = -1;
  r = req(PC_CMD_READ_SPECTRUM, p, 8);
  T_EQ(r.h.status, PC_E_STATE);
  p[0] = 2;
  r = req(PC_CMD_READ_SPECTRUM, p, 8);
  T_EQ(r.h.status, PC_E_BAD_ARG);

  mock_spec_total = 2049;
  p[0] = 1;
  r = req(PC_CMD_READ_SPECTRUM, p, 8);
  T_EQ(r.h.status, 0); T_EQ(mock_spec_ch, 1); T_EQ(mock_spec_first, 0); T_EQ(mock_spec_max, (PC_MAX_RESPONSE_PAYLOAD - 32) / 2);
  T_EQ(r.len, 32 + 2 * 2049); T_EQ(pc_get_u16(r.p + 28), 2049); T_EQ((int16_t)pc_get_u16(r.p + 32 + 2 * 5), -1005);

  pc_put_u16(p + 2, 2000); pc_put_u16(p + 4, 10);
  r = req(PC_CMD_READ_SPECTRUM, p, 8);
  T_EQ(r.h.status, 0); T_EQ(r.len, 32 + 2 * 10); T_EQ(mock_spec_first, 2000); T_EQ((int16_t)pc_get_u16(r.p + 32), -3000);

  pc_put_u16(p + 2, 2040); pc_put_u16(p + 4, 100);
  r = req(PC_CMD_READ_SPECTRUM, p, 8);
  T_EQ(r.h.status, 0); T_EQ(r.len, 32 + 2 * 9);

  mock_display_mode = 0;
  mock_spec_total = -1;
}

//Firmware auto mode (fw 0.2.41): no trigger and no FPGA DONE within max(100 ms, two record lengths) -> the firmware
//forces the capture and reports it untriggered, even if 0x18 reads 1 afterwards (0x153B reads the newest total words at
//the stop: the record is contiguous)
static void test_fw_auto_timeout(void)
{
  resp_t r;
  int k, forced = 0;

  T_EQ(pc_auto_deadline_ms(3000, 19), 100);            //10 MS/s, 0.3 ms record: the 100 ms floor
  T_EQ(pc_auto_deadline_ms(3000, 199999), 6000);       //1 kS/s, 3 s record: two records

  setup(PC_FW_FPGA_VERSION);
  mock.polls_to_trigger = -1; mock.polls_to_done = -1;
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(mock.arm_normal, 1);

  for(k = 0; k < 200 && !forced; k++)
  {
    mock.now += 1;
    pc_poll(&S, PC_CTX_MAIN);
    forced = mock.forces > 0;
    if(forced) T_TRUE(k >= 98);
  }
  T_TRUE(forced);

  //After the force 0x18 reads 1 (an edge came after the stop): still untriggered
  mock.polls_to_trigger = 0;
  mock.now += 1;
  pc_poll(&S, PC_CTX_MAIN);
  r = req(PC_CMD_GET_STATUS, 0, 0);
  T_EQ(r.p[1], PC_ACQ_DONE); T_EQ(r.p[2] & 0x05, 0x04);
  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(r.p[9] & 0x03, 0x02);
  T_EQ(r.p[9] & 0x40, 0);                                       //bit 6 ("may be spliced" up to fw 0.2.102) stays 0

  //A trigger in time: no force, triggered
  mock.forces = 0;
  mock.polls_to_trigger = 1; mock.polls_to_done = 3;
  r = req(PC_CMD_ARM, 0, 0);
  for(k = 0; k < 10; k++) { mock.now += 1; pc_poll(&S, PC_CTX_MAIN); }
  T_EQ(mock.forces, 0);
  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(r.p[9] & 0x03, 0x01);
}

//REBOOT (1.36, cap REBOOT): length, magic, flags, reserved byte and delay checked first; the answer carries the card's
//boot-mode byte (sector 710 byte 31, read only) and goes out before the HAL resets; the save only when allowed
static void test_reboot(void)
{
  uint8_t p[8];
  resp_t r;

  setup(PC_FW_FPGA_VERSION);
  r = req(PC_CMD_GET_INFO, 0, 0);
  T_TRUE(pc_get_u32(r.p + 20) & PC_CAP_REBOOT);

  memset(p, 0, sizeof(p));
  r = req(PC_CMD_REBOOT, p, 4);
  T_EQ(r.h.status, PC_E_BAD_LEN);
  r = req(PC_CMD_REBOOT, p, 8);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);                 //magic missing
  pc_put_u32(p, PC_FEL_MAGIC);
  r = req(PC_CMD_REBOOT, p, 8);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);                 //ENTER_FEL's magic is not REBOOT's
  pc_put_u32(p, PC_REBOOT_MAGIC);
  p[4] = 0x02;
  r = req(PC_CMD_REBOOT, p, 8);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);
  p[4] = 0; p[5] = 1;
  r = req(PC_CMD_REBOOT, p, 8);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 5);
  p[5] = 0; pc_put_u16(p + 6, PC_REBOOT_DELAY_MAX + 1);
  r = req(PC_CMD_REBOOT, p, 8);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 6);
  T_EQ(mock.reboots, 0);
  T_EQ(mock.sd_writes, 0);

  //Accepted: answer first, reset once the response has left; the boot-mode byte as the card holds it, nothing written
  mock.sd[PC_REBOOT_BOOT_SECTOR * 512 + 31] = 4;
  p[4] = PC_REBOOT_F_SAVE; pc_put_u16(p + 6, 250);
  mock.tx_hold = 1;
  mock_clear_resps();
  push_frame(PC_CMD_REBOOT, 778, p, 8);
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock_nresps, 1);
  r = decode(&mock_resps[0]);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_REBOOT_LEN);
  T_EQ(r.p[0], 4); T_EQ(r.p[1], PC_REBOOT_RF_SAVE | PC_REBOOT_RF_BOOT); T_EQ(pc_get_u16(r.p + 2), 250);
  T_EQ(pc_get_u32(r.p + 4), 0);
  T_EQ(mock.reboots, 0);                                        //response still in flight
  mock_tx_release();
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock.reboots, 1); T_EQ(mock.reboot_save, 1); T_EQ(mock.reboot_delay, 250);
  T_EQ(mock.sd_writes, 0); T_EQ(mock.fel_entries, 0);
  mock.tx_hold = 0;
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock.reboots, 1);                                        //once

  //No save requested, or not allowed now (a viewer open): flag clear and the HAL is told not to save
  setup(PC_FW_FPGA_VERSION);
  mock.reboot_no_save = 1;
  r = req(PC_CMD_REBOOT, p, 8);
  T_EQ(r.h.status, 0); T_EQ(r.p[1], PC_REBOOT_RF_BOOT); T_EQ(r.p[0], 0);
  mock_tx_release();
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock.reboots, 1); T_EQ(mock.reboot_save, 0);

  //No card: boot-mode byte 0xFF, flag bit 1 clear; still accepted. On an unknown bitstream too (F_BASIC)
  setup(0x9999);
  mock.sd_sectors = 0;
  p[4] = 0;
  r = req(PC_CMD_REBOOT, p, 8);
  T_EQ(r.h.status, 0); T_EQ(r.p[0], 0xFF); T_EQ(r.p[1], 0);
  mock_tx_release();
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock.reboots, 1); T_EQ(mock.reboot_save, 0);
}

//Branch integration (P2 1.34 + REBOOT 1.36): GET_INFO says 1.36 with caps bits 28, 29 and 31 and not bit 30 (reserved
//for the CAN FD eye, 1.35, branch canfd-p4); the P1 / P2 commands and REBOOT coexist: a refused REBOOT leaves the
//session usable, the P2 commands never reset, and an accepted REBOOT resets once after its answer
static void test_integration_caps(void)
{
  uint8_t  p[PC_DISPLAY_LEN];
  resp_t   r;
  uint32_t caps;

  setup(PC_FW_FPGA_VERSION);
  r = req(PC_CMD_GET_INFO, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.p[0], 1); T_EQ(r.p[1], 42); T_EQ(PC_PROTO_MINOR, 42);
  caps = pc_get_u32(r.p + 20);
  T_EQ(caps & (PC_CAP_UI_CONTROL | PC_CAP_UI_DISPLAY | PC_CAP_REBOOT),
       PC_CAP_UI_CONTROL | PC_CAP_UI_DISPLAY | PC_CAP_REBOOT);
  T_EQ(PC_CAP_UI_CONTROL, 1u << 28); T_EQ(PC_CAP_UI_DISPLAY, 1u << 29); T_EQ(PC_CAP_REBOOT, 1u << 31);
  T_EQ(caps & (1u << 30), PC_CAP_CANFD_EYE);                                         //canfd-p4: the eye, no minor of its own
  T_TRUE(PC_CMD_REBOOT != PC_CMD_GET_DISPLAY && PC_CMD_REBOOT != PC_CMD_SET_CARDS);

  //A refused REBOOT, then every P1 / P2 read and a SET_DISPLAY: answered, nothing reset
  memset(p, 0, sizeof(p));
  r = req(PC_CMD_REBOOT, p, PC_REBOOT_REQ_LEN);
  T_EQ(r.h.status, PC_E_BAD_ARG);
  r = req(PC_CMD_GET_VIEW, 0, 0);
  T_EQ(r.h.status, 0);
  r = req(PC_CMD_GET_DISPLAY, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_DISPLAY_LEN);
  r = req(PC_CMD_GET_CARDS, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_CARDS_LEN);
  pc_put_u32(p, PC_DISP_M_GRID); p[8] = 0;
  r = req(PC_CMD_SET_DISPLAY, p, PC_DISPLAY_LEN);
  T_EQ(r.h.status, 0); T_EQ(r.p[8], 0);
  mock_tx_release();
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock.reboots, 0);

  //REBOOT accepted: one reset after the answer; the display setting made before it was applied
  memset(p, 0, sizeof(p));
  pc_put_u32(p, PC_REBOOT_MAGIC);
  r = req(PC_CMD_REBOOT, p, PC_REBOOT_REQ_LEN);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_REBOOT_LEN);
  mock_tx_release();
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock.reboots, 1);
  r = req(PC_CMD_GET_DISPLAY, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.p[8], 0);
}

static void test_fel_reset_stall(void)
{
  uint8_t p[4];
  resp_t r;
  uint32_t j;
  int found;

  //ENTER_FEL: cap set, wrong magic refused, right magic answers OK first and jumps after the response is out
  setup(PC_FW_FPGA_VERSION);
  r = req(PC_CMD_GET_INFO, 0, 0);
  T_TRUE(pc_get_u32(r.p + 20) & PC_CAP_ENTER_FEL);
  T_EQ(r.p[1], 42);
  pc_put_u32(p, 0x12345678);
  r = req(PC_CMD_ENTER_FEL, p, 4);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(mock.fel_entries, 0);
  pc_put_u32(p, PC_FEL_MAGIC);
  mock.tx_hold = 1;
  mock_clear_resps();
  push_frame(PC_CMD_ENTER_FEL, 777, p, 4);
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock_nresps, 1); T_EQ(decode(&mock_resps[0]).h.status, 0);
  T_EQ(mock.fel_entries, 0);                                    //response still in flight
  mock_tx_release();
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock.fel_entries, 1);
  mock.tx_hold = 0;

  //A bitstream this firmware is not built for: ENTER_FEL stays available (the way to load another image)
  setup(0x9999);
  r = req(PC_CMD_GET_INFO, 0, 0);
  T_TRUE(pc_get_u32(r.p + 20) & PC_CAP_ENTER_FEL); T_EQ(r.p[78], PC_FPGA_F_MISMATCH);
  pc_put_u32(p, 0x4C45465F);
  r = req(PC_CMD_ENTER_FEL, p, 4);
  T_EQ(r.h.status, 0);
  mock_tx_release();
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock.fel_entries, 1);

  //TX stall watchdog: a frame that makes no progress for 2 s is dropped, the next request is served
  setup(PC_FW_FPGA_VERSION);
  mock.tx_hold = 1;
  mock_clear_resps();
  push_frame(PC_CMD_PING, 900, "a", 1);
  pc_poll(&S, PC_CTX_MAIN);
  push_frame(PC_CMD_PING, 901, "b", 1);
  mock.now += PC_TX_STALL_MS - 1;
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock_nresps, 1); T_EQ(mock.tx_aborts, 0);
  mock.now += 1;
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock.tx_aborts, 1); T_EQ(S.tx_aborts, 1);
  T_EQ(mock_nresps, 2); T_EQ(decode(&mock_resps[1]).h.seq, 901);

  //#RESET aborts a stuck response at once, drops a pending WAIT and answers #OK
  setup(PC_FW_FPGA_VERSION);
  mock.polls_to_done = -1;
  r = req(PC_CMD_ARM, 0, 0);
  pc_put_u32(p, 5000);
  mock_clear_resps();
  push_frame(PC_CMD_WAIT, 950, p, 4);
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(S.def_active, 1);
  mock.tx_hold = 1;
  push_frame(PC_CMD_TEST_PATTERN, 951, "\x00\x10\x00\x00\x00\x00\x00\x00", 8);
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock.tx_busy, 1);
  mock_rx_push((const uint8_t *)"#RESET\n", 7);
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock.tx_aborts, 1); T_EQ(S.def_active, 0);
  found = 0;
  for(j=0;j<mock_nresps;j++)
    if(mock_resps[j].len == 4 && memcmp(mock_resps[j].data, "#OK\n", 4) == 0) found = 1;
  T_TRUE(found);
  T_TRUE((S.acq_state == PC_ACQ_ARMED) || (S.acq_state == PC_ACQ_TRIGGERED));   //acquisition state unchanged
  mock.tx_hold = 0; mock_tx_release();
  r = req(PC_CMD_GET_STATUS, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.p[2] & 0x20, 0);                  //no deferred request pending

  //GET_LINK_STATS: 11 transport + 8 parser + 8 session + 2 startup counters, answered from every context
  setup(PC_FW_FPGA_VERSION);
  mock.enc.bad = 7100; mock.enc.recovered = 7101;
  r = req_ctx(PC_CMD_GET_LINK_STATS, 0, 0, PC_CTX_ISR);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u16(r.p), 70); T_EQ(r.len, 4 + 70 * 4);
  T_EQ(pc_get_u32(r.p + 4 + 4 * 49), 6000); T_EQ(pc_get_u32(r.p + 4 + 4 * 56), 6007);   //restart record
  T_EQ(pc_get_u32(r.p + 4 + 4 * 57), 0);                         //retired (usb_irq_races, fw 0.2.20)
  T_EQ(pc_get_u32(r.p + 4 + 4 * 47), 0);                         //retired (usb_irq_polled, fw 0.2.12-0.2.20)
  T_EQ(pc_get_u32(r.p + 4 + 4 * 58), 0x0805u); T_EQ(pc_get_u32(r.p + 4 + 4 * 59), 0x80123456u);   //fault status, address (fw 0.2.48)
  T_EQ(pc_get_u32(r.p + 4 + 4 * 60), 7000); T_EQ(pc_get_u32(r.p + 4 + 4 * 61), 7001);   //USB watch (fw 0.2.49)
  T_EQ(pc_get_u32(r.p + 4 + 4 * 62), 7100); T_EQ(pc_get_u32(r.p + 4 + 4 * 63), 7101);   //full-rate check (fw 0.2.61)
  T_EQ(pc_get_u32(r.p + 4 + 4 * 48), 5000);                      //boot splash ms + 1
  T_EQ(pc_get_u32(r.p + 4 + 4 * 41), 3000); T_EQ(pc_get_u32(r.p + 4 + 4 * 46), 3005);   //RX back-pressure
  T_EQ(pc_get_u32(r.p + 4 + 4 * 35), 2000); T_EQ(pc_get_u32(r.p + 4 + 4 * 40), 2005);   //USB events
  T_EQ(pc_get_u32(r.p + 4), 1000); T_EQ(pc_get_u32(r.p + 4 + 4 * 10), 1010);
  T_EQ(pc_get_u32(r.p + 4 + 4 * 11), S.parser.stats.frames);
  T_EQ(pc_get_u32(r.p + 4 + 4 * 24), 0);                         //disp_isr counted after this response
  T_EQ(pc_get_u32(r.p + 4 + 4 * 28), 30);                        //first pass: setup()'s 30 ms
  r = req_ctx(PC_CMD_GET_LINK_STATS, 0, 0, PC_CTX_ISR);
  T_EQ(pc_get_u32(r.p + 4 + 4 * 24), 1);
  r = req(PC_CMD_GET_LINK_STATS, 0, 0);
  T_EQ(pc_get_u32(r.p + 4 + 4 * 22), 0);                         //disp_main, also counted after the response
  r = req(PC_CMD_GET_LINK_STATS, 0, 0);
  T_EQ(pc_get_u32(r.p + 4 + 4 * 22), 1);

  //First MAIN interval (boot) is not a pass
  mock_reset(PC_FW_FPGA_VERSION);
  pc_session_init(&S);
  mock.now += 1500;
  pc_poll(&S, PC_CTX_MAIN);
  r = req(PC_CMD_GET_STATUS, 0, 0);
  T_TRUE(pc_get_u16(r.p + 30) < 100);

  //GET_STATUS 1.1: main-loop pass time, last and max since the previous GET_STATUS
  setup(PC_FW_FPGA_VERSION);
  r = req(PC_CMD_GET_STATUS, 0, 0);
  mock.now += 40; pc_poll(&S, PC_CTX_MAIN);
  mock.now += 90; pc_poll(&S, PC_CTX_MAIN);
  mock.now += 30; pc_poll(&S, PC_CTX_MAIN);
  r = req(PC_CMD_GET_STATUS, 0, 0);
  T_EQ(r.len, PC_STATUS_LEN); T_EQ(pc_get_u16(r.p + 30), 90);
  r = req(PC_CMD_GET_STATUS, 0, 0);
  T_TRUE(pc_get_u16(r.p + 30) < 90);
}

//----------------------------------------------------------------------------------------------------------------------------------
// Decimation filter (protocol 1.9, bitstream 0x1534, pc_decim.c)

//Independent reference for 255 * N^K < 2^48 (128-bit products, no overflow)
static int ref_exact(uint32_t n, int k)
{
  unsigned __int128 y = 255;
  int i;

  for(i=0;i<k;i++)
    y *= n;

  return y < ((unsigned __int128)1 << 48);
}

static int ref_bitlen(unsigned __int128 y)
{
  int b = 0;

  while(y) { b++; y >>= 1; }
  return b;
}

static void test_decim_math(void)
{
  //sample_rate_settings[0..17] (variables.c)
  static const uint32_t div[18] = { 0,1,3,9,19,39,99,199,399,999,1999,3999,9999,19999,39999,99999,199999,399999 };
  pc_decim_cfg c;
  uint32_t i, k;

  //N = 2 * (floor(D / 2) + 1): odd D gives D + 1 (same rate as the legacy table), even D rounds up
  T_EQ(pc_decim_n(0), 2); T_EQ(pc_decim_n(1), 2); T_EQ(pc_decim_n(2), 4); T_EQ(pc_decim_n(19), 20);
  T_EQ(pc_decim_n(399999), 400000);

  //Exactness limits from the FPGA brief
  T_TRUE(ref_exact(PC_DECIM_CIC2_MAX_N, 2)); T_TRUE(!ref_exact(PC_DECIM_CIC2_MAX_N + 1, 2));
  T_TRUE(ref_exact(PC_DECIM_CIC3_MAX_N, 3)); T_TRUE(!ref_exact(PC_DECIM_CIC3_MAX_N + 1, 3));

  for(i=0;i<18;i++)
  {
    uint32_t n = div[i] ? div[i] + 1 : 2;

    T_EQ(pc_decim_n(div[i]), n);

    for(k=1;k<=3;k++)
    {
      unsigned __int128 g;
      uint32_t kk, s_ref, j;

      pc_decim_config((uint8_t)k, 0, div[i], 3000, 1, &c);

      if(i == 0)
      {
        //200 MSa/s: legacy only
        T_EQ(c.k, 0); T_EQ(c.why, PC_DECIM_WHY_FULLRATE);
        continue;
      }

      //Effective K: the requested one while exact, else the next lower (K = 1 is always exact)
      kk = k;
      while((kk > 1) && !ref_exact(n, (int)kk))
        kk--;

      T_EQ(c.k, kk); T_EQ(c.n, n);
      T_TRUE(ref_exact(c.n, c.k));
      if(kk < k) T_TRUE((c.why == PC_DECIM_WHY_CIC3) || (c.why == PC_DECIM_WHY_CIC2));

      g = 1;
      for(j=0;j<kk;j++)
        g *= n;

      T_TRUE(c.gain == (uint64_t)g);
      s_ref = (uint32_t)((ref_bitlen(g * 255) > 16) ? ref_bitlen(g * 255) - 16 : 0);
      T_EQ(c.shift, s_ref);

      //Full scale fits 16 bits after the shift, and uses its top bit
      T_TRUE(((g * 255) >> c.shift) <= 65535);
      T_TRUE((c.shift == 0) || (((g * 255) >> c.shift) >= 32768));

      //L16 = round(v * N^K / 2^S); converted back to an 8-bit code it is v again, for every v
      for(j=0;j<256;j++)
      {
        uint16_t l = pc_decim_level16((uint8_t)j, c.gain, c.shift);
        unsigned __int128 ref = (unsigned __int128)j * g;

        if(c.shift)
          ref = (ref + ((unsigned __int128)1 << (c.shift - 1))) >> c.shift;

        if(ref > 65535)
          ref = 65535;

        T_EQ(l, (uint32_t)ref);
        T_EQ(pc_decim_to_code(l, c.scale_q24, 0), j);
      }

      //Constant inputs at full and mid scale give 255 and 128
      T_EQ(pc_decim_to_code((uint16_t)((g * 255) >> c.shift), c.scale_q24, 0), 255);
      T_EQ(pc_decim_to_code((uint16_t)((g * 128) >> c.shift), c.scale_q24, 0), 128);
      //Zero correction (1/16 code), clamped at the rails
      T_EQ(pc_decim_to_code((uint16_t)((g * 128) >> c.shift), c.scale_q24, 3 * 16), 131);
      T_EQ(pc_decim_to_code(0, c.scale_q24, -2 * 16), 0);

      //Rate: 200 MSa/s / N equals the legacy 200 / (D + 1) for these odd dividers; settle (K + 2) periods
      T_EQ(pc_decim_rate(&c, div[i]), 200000000u / (div[i] + 1));
      T_EQ(pc_decim_settle_us(&c), (uint32_t)(((uint64_t)(kk + 2) * n + 199) / 200));
    }
  }

  //Spot values: 10 MSa/s (D 19, N 20): K1 S 0, K2 gain 400 S 1, K3 gain 8000 S 5; slow rates CIC3 -> CIC2
  pc_decim_config(1, 0, 19, 3000, 1, &c); T_EQ(c.shift, 0); T_EQ(pc_decim_level16(128, c.gain, c.shift), 2560);
  pc_decim_config(2, 0, 19, 3000, 1, &c); T_EQ(c.gain, 400); T_EQ(c.shift, 1); T_EQ(pc_decim_status(&c), 0x82);
  pc_decim_config(3, 0, 19, 3000, 1, &c); T_EQ(c.gain, 8000); T_EQ(c.shift, 5); T_EQ(pc_decim_mode(&c), 0x03);
  T_EQ(pc_decim_status(&c), 0x83); T_EQ(pc_decim_level16(255, c.gain, c.shift), 63750);
  pc_decim_config(3, 0, 9999, 3000, 1, &c); T_EQ(c.k, 3); T_EQ(c.n, 10000);
  pc_decim_config(3, 0, 19999, 3000, 1, &c); T_EQ(c.k, 2); T_EQ(c.why, PC_DECIM_WHY_CIC3);
  pc_decim_config(3, 0, 399999, 3000, 1, &c); T_EQ(c.k, 2); T_EQ(c.shift, 30);
  pc_decim_config(2, 0, 2000000, 3000, 1, &c); T_EQ(c.k, 1); T_EQ(c.why, PC_DECIM_WHY_CIC2);

  //EXT latency (120 ns + K (N - 1) 2.5 ns) in output periods, rounded: N 2 K 1 12.25 -> 12, N 20 K 2 2.15 -> 2, K 3 2.6 -> 3,
  //N 400000 K 2 1.0 -> 1; legacy 0
  pc_decim_config(1, 0, 1, 3000, 1, &c);      T_EQ(pc_decim_ext_shift(&c), 12);
  pc_decim_config(2, 0, 19, 3000, 1, &c);     T_EQ(pc_decim_ext_shift(&c), 2);
  pc_decim_config(3, 0, 19, 3000, 1, &c);     T_EQ(pc_decim_ext_shift(&c), 3);       //(240 + 285) / 200 = 2.6
  pc_decim_config(2, 0, 399999, 3000, 1, &c); T_EQ(pc_decim_ext_shift(&c), 1);
  pc_decim_config(0, 0, 19, 3000, 1, &c);     T_EQ(pc_decim_ext_shift(&c), 0);
  //fw 0.2.72: legacy layout, the ADC pipeline in whole words (samples): 4 words, 2 at divider 0; K >= 1 unchanged
  T_EQ(pc_decim_ext_shift_at(&c, 19), 8); T_EQ(pc_decim_ext_shift_at(&c, 0), 4); T_EQ(pc_decim_ext_shift_at(&c, 399999), 8);
  pc_decim_config(2, 0, 19, 3000, 1, &c);     T_EQ(pc_decim_ext_shift_at(&c, 19), 2);

  //0x53 carries K alone: bits 4..2 (the core-order swap, the falling-edge capture up to 0x1539) are ignored by 0x153C
  //and written 0 (bits 3 / 4 since fw-one, bit 2 since fw-cruft)
  pc_decim_config(2, 0x18, 19, 3000, 1, &c);  T_EQ(pc_decim_mode(&c), 0x02); T_EQ(pc_decim_status(&c), 0x82);
  pc_decim_config(0, 0x1C, 19, 3000, 1, &c);  T_EQ(pc_decim_mode(&c), 0x00); T_EQ(pc_decim_status(&c), 0x00);
  pc_decim_config(2, 0x1C, 19, 3000, 0, &c);  T_EQ(pc_decim_mode(&c), 0);
  pc_decim_config(2, 0xA3, 19, 3000, 1, &c);  T_EQ(pc_decim_mode(&c), 0x02);     //bit 6 is PC_DECIM_SET_PEAK since C6

  //Off, no filter in the bitstream, too long for the 16-bit layout
  pc_decim_config(0, 0, 19, 3000, 1, &c);    T_EQ(c.k, 0); T_EQ(c.why, PC_DECIM_WHY_OFF); T_EQ(pc_decim_status(&c), 0);
  pc_decim_config(2, 0, 19, 3000, 0, &c);    T_EQ(c.k, 0); T_EQ(c.why, PC_DECIM_WHY_NOCAP);
  pc_decim_config(2, 0, 19, 8190, 1, &c);    T_EQ(c.k, 2);
  pc_decim_config(2, 0, 19, 9000, 1, &c);    T_EQ(c.k, 0); T_EQ(c.why, PC_DECIM_WHY_TOTAL);
  T_EQ(pc_decim_rate(&c, 19), 10000000);
}

static void test_decim_protocol(void)
{
  resp_t r;
  uint8_t p[24];
  uint32_t k;

  //Default off
  setup(PC_FW_FPGA_VERSION);
  r = req(PC_CMD_GET_INFO, 0, 0);
  T_EQ(pc_get_u32(r.p + 20) & PC_CAP_DECIM, PC_CAP_DECIM);
  r = req(PC_CMD_GET_DECIM, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.len, 36);
  T_EQ(r.p[0], 0); T_EQ(r.p[2], 0); T_EQ(r.p[24], 0xFF); T_EQ(pc_get_u16(r.p + 28), 8190); T_EQ(r.p[30], PC_DECIM_WHY_OFF);
  T_EQ(pc_get_u32(r.p + 16), 19); T_EQ(pc_get_u32(r.p + 20), 10000000);

  //Bad arguments (4 is peak detect since C6); the filter cannot go on while the total is over 8190
  memset(p, 0, 4); p[0] = 5;
  r = req(PC_CMD_SET_DECIM, p, 4);  T_EQ(r.h.status, PC_E_BAD_ARG);
  memset(p, 0, 4); p[1] = 0x10;
  r = req(PC_CMD_SET_DECIM, p, 4);  T_EQ(r.h.status, PC_E_BAD_ARG);
  set_trigger(0x30, 0, 0, 0, 0, 2000, 16000, 0, 0, &r);
  T_EQ(r.h.status, 0);
  memset(p, 0, 4); p[0] = 2;
  r = req(PC_CMD_SET_DECIM, p, 4);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(mock.decim_setting, 0);

  //6000 samples, 3000 pretrigger, CIC2: N 20, gain 400, S 1; settings_seq moves
  set_trigger(0x30, 0, 0, 0, 0, 3000, 6000, 0, 0, &r);
  T_EQ(r.h.status, 0);
  {
    uint32_t seq;

    r = status(); seq = pc_get_u32(r.p + 32);
    r = req(PC_CMD_SET_DECIM, p, 4);
    T_EQ(r.h.status, 0); T_EQ(mock.decim_setting, 2);
    T_EQ(r.p[0], 2); T_EQ(r.p[2], 0x82); T_EQ(r.p[3], 1); T_EQ(pc_get_u32(r.p + 4), 20); T_EQ(pc_get_u64(r.p + 8), 400);
    T_EQ(r.p[30], PC_DECIM_WHY_NONE);
    r = status(); T_TRUE(pc_get_u32(r.p + 32) != seq);
  }

  //GET_TRIGGER words: one sample per word now; a longer total is refused while the filter is on
  r = req(PC_CMD_GET_TRIGGER, 0, 0);
  T_EQ(pc_get_u16(r.p + 20), 3000); T_EQ(pc_get_u16(r.p + 22), 6000);
  set_trigger(0x20, 0, 0, 0, 0, 0, 9000, 0, 0, &r);
  T_EQ(r.h.status, PC_E_BAD_ARG);
  r = req(PC_CMD_GET_TIMEBASE, 0, 0);
  T_EQ(pc_get_u32(r.p + 8), 10000000); T_EQ(pc_get_u32(r.p + 12), 100000);

  //Host ARM: geometry in samples = words, the configuration goes to the HAL
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0);
  T_EQ(mock.decim_arms, 1); T_EQ(mock.arm_pre, 3000); T_EQ(mock.arm_total, 6000);
  T_EQ(mock.decim_cur.k, 2); T_EQ(mock.decim_cur.shift, 1);
  r = wait_done(100);
  T_EQ(r.p[1], PC_ACQ_DONE);
  T_EQ(mock.trace16_n[0], 6000);

  //GET_CAPTURE_INFO: 76 bytes with the filter; start = (0x14 - 3000 words) mod 8192
  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(r.len, PC_CAPTURE_INFO_LEN); T_EQ(r.p[68], 0x82); T_EQ(r.p[69], 1); T_EQ(pc_get_u32(r.p + 72), 20);
  T_EQ(pc_get_u16(r.p + 12), (100 + 8192 - 3000) % 8192);
  T_EQ(pc_get_u32(r.p + 28), 3000); T_EQ(pc_get_u32(r.p + 32), 6000);

  //GET_DECIM after the arm: written state and the FPGA read-back
  r = req(PC_CMD_GET_DECIM, 0, 0);
  T_EQ(r.p[24], 0x82); T_EQ(r.p[25], 1); T_EQ(r.p[26], 0x82); T_EQ(r.p[27], 1);

  //READ_TRACE WIDE: u16 per sample, as stored (core A low byte, core B high byte)
  memset(p, 0, 12); p[0] = 0x01; p[1] = 0x04; pc_put_u32(p + 4, 10); pc_put_u32(p + 8, 100);
  r = req(PC_CMD_READ_TRACE, p, 12);
  T_EQ(r.h.status, 0); T_EQ(r.len, 32 + 16 + 200);
  T_EQ(pc_get_u32(r.p + 4), 6000); T_EQ(pc_get_u32(r.p + 16), 3000); T_EQ(r.p[30], 0x82); T_EQ(r.p[31], 1);
  for(k=0;k<100;k+=33)
  {
    uint32_t a = (5292 + 10 + k) % 8192;
    T_EQ(pc_get_u16(r.p + 48 + 2 * k), mock.ring[0][a] | (mock.ring[1][a] << 8));
  }

  //Without WIDE: the 8-bit trace (converted), same header bytes 30/31
  p[1] = 0;
  r = req(PC_CMD_READ_TRACE, p, 12);
  T_EQ(r.h.status, 0); T_EQ(r.len, 32 + 16 + 100); T_EQ(r.p[30], 0x82);
  {
    uint32_t a = (5292 + 10) % 8192;
    uint16_t v = (uint16_t)(mock.ring[0][a] | (mock.ring[1][a] << 8));
    T_EQ(r.p[48], pc_decim_to_code(v, mock.decim_cur.scale_q24, (mock.ch[0].adc_a_comp + mock.ch[0].adc_b_comp) * 8));
  }

  //READ_RAW layout 2: u16 little-endian words of a channel (both cores required)
  memset(p, 0, 16); p[0] = 0x03; p[1] = 1; p[2] = 2; pc_put_u32(p + 8, 4);
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, 0); T_EQ(r.len, 16 + 8); T_EQ(r.p[13], 2);
  T_EQ(pc_get_u16(r.p + 16), mock.ring[0][5292] | (mock.ring[1][5292] << 8));
  T_EQ(pc_get_u16(r.p + 22), mock.ring[0][5295] | (mock.ring[1][5295] << 8));
  p[0] = 0x01;
  r = req(PC_CMD_READ_RAW, p, 16);  T_EQ(r.h.status, PC_E_BAD_ARG);
  p[0] = 0x03; p[2] = 3;
  r = req(PC_CMD_READ_RAW, p, 16);  T_EQ(r.h.status, PC_E_BAD_ARG);

  //200 MSa/s (raw divider 0): legacy path, two samples per word, WIDE ignored (8-bit trace)
  memset(p, 0, 8); p[0] = 1; pc_put_u32(p + 4, 0);
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  T_EQ(r.h.status, 0);
  r = req(PC_CMD_GET_DECIM, 0, 0);
  T_EQ(r.p[2], 0); T_EQ(r.p[30], PC_DECIM_WHY_FULLRATE);
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(mock.arm_pre, 1500); T_EQ(mock.arm_total, 3000); T_EQ(mock.decim_cur.k, 0);
  r = wait_done(100);
  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(r.p[68], 0); T_EQ(pc_get_u16(r.p + 12), (100 + 8192 - 1500) % 8192);
  memset(p, 0, 12); p[0] = 0x01; p[1] = 0x04;
  r = req(PC_CMD_READ_TRACE, p, 12);
  T_EQ(r.h.status, 0); T_EQ(r.len, 32 + 16 + 6000); T_EQ(r.p[30], 0);

  //SET_DECIM flags bits 0..2 (the core-order swap and the falling-edge capture, gone in 0x153C) are accepted and
  //dropped (bits 1 / 2 since fw-one, bit 0 since fw-cruft): the setting and the read-back show them 0
  memset(p, 0, 8); p[0] = 1; pc_put_u32(p + 4, 19);
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  memset(p, 0, 4); p[0] = 2; p[1] = 0x07;
  r = req(PC_CMD_SET_DECIM, p, 4);
  T_EQ(r.h.status, 0); T_EQ(mock.decim_setting, 0x02); T_EQ(r.p[1], 0x00); T_EQ(r.p[2], 0x82);

  //EXT trigger with the filter: 3 samples fewer pretrigger words (N 20, CIC2, + 40 ns of the capture stages), edge back
  //at sample 3000
  p[1] = 0;
  r = req(PC_CMD_SET_DECIM, p, 4);
  set_trigger(0x01, 2, 0, 0, 0, 0, 0, 0, 0, &r);
  T_EQ(r.h.status, 0);
  r = req(PC_CMD_GET_DECIM, 0, 0);
  T_EQ(r.p[31], 3);
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(mock.arm_pre, 2997); T_EQ(mock.arm_total, 6000);
  r = wait_done(100);
  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(pc_get_u16(r.p + 70), 3); T_EQ(pc_get_u16(r.p + 12), (100 + 8192 - 2997) % 8192);
  T_EQ(pc_get_u32(r.p + 28), 3000);
  set_trigger(0x01, 0, 0, 0, 0, 0, 0, 0, 0, &r);

  //Filter off again
  memset(p, 0, 4);
  r = req(PC_CMD_SET_DECIM, p, 4);
  T_EQ(r.h.status, 0); T_EQ(mock.decim_setting, 0);
}

//1.11: CIC compensation FIR (FPGA 0x1535): eligibility, (N/2)^K gain, S + 1, exactness at N/2, latency, settle
static void test_decim_fir_math(void)
{
  static const uint32_t div[18] = { 0,1,3,9,19,39,99,199,399,999,1999,3999,9999,19999,39999,99999,199999,399999 };
  pc_decim_cfg c;
  uint32_t i, k, d;

  for(i=0;i<18+200;i++)
  {
    d = (i < 18) ? div[i] : i - 18 + 1;

    for(k=1;k<=3;k++)
    {
      uint32_t n = pc_decim_n(d), m, kk, j, s_ref;
      int eligible = (d >= 14) && (((d & 3) == 2) || ((d & 3) == 3));
      unsigned __int128 g = 1;
      uint64_t lag4, per4;

      pc_decim_config((uint8_t)k, PC_DECIM_SET_FIR, d, 3000, PC_DECIM_HAS_FIR, &c);
      T_EQ(c.fir_en, 1);

      if(d == 0)
      {
        T_EQ(c.k, 0); T_EQ(c.fir, 0);
        continue;
      }

      //The divider rule from the FPGA brief equals the N rule
      T_EQ(c.fir, eligible); T_EQ(c.fir, (n >= 16) && (n % 4 == 0));
      m = c.fir ? n / 2 : n;

      kk = k;
      while((kk > 1) && !ref_exact(m, (int)kk))
        kk--;

      T_EQ(c.k, kk); T_EQ(c.n, n);

      for(j=0;j<kk;j++)
        g *= m;

      T_TRUE(c.gain == (uint64_t)g);
      s_ref = (uint32_t)((ref_bitlen(g * 255) > 16) ? ref_bitlen(g * 255) - 16 : 0) + (c.fir ? 1 : 0);
      T_EQ(c.shift, s_ref);

      //FIR: full scale at most half of 16 bit (the 1.21 worst-case FIR gain cannot saturate)
      if(c.fir)
        T_TRUE((((g * 255) >> c.shift) * 121) / 100 <= 65535);

      for(j=0;j<256;j+=5)
        T_EQ(pc_decim_to_code(pc_decim_level16((uint8_t)j, c.gain, c.shift), c.scale_q24, 0), j);

      //Status: bit 6 enable, bit 5 active
      T_EQ(pc_decim_status(&c), 0x80 | 0x40 | (c.fir ? 0x20 : 0) | kk);
      T_EQ(pc_decim_rate(&c, d), 200000000u / n);

      if(c.fir)
      {
        //Lag 250 ns + 17.5 N ns + 1.25 K (N - 2) ns, in 0.05 ns; settle (K + 10) N 5 ns + 1 us
        lag4 = 5000 + 350ull * n + 25ull * kk * (n - 2);
        per4 = 100ull * n;
        T_EQ(pc_decim_ext_shift(&c), (uint32_t)((2 * lag4 + per4) / (2 * per4)));
        T_EQ(pc_decim_settle_us(&c), (uint32_t)(((uint64_t)(kk + 10) * n * 5 + 999) / 1000 + 1));
      }
      else
        T_EQ(pc_decim_settle_us(&c), (uint32_t)(((uint64_t)(kk + 2) * n + 199) / 200));
    }
  }

  //Spot values, 10 MSa/s (D 19, N 20, M 10): K2 gain 100 S 1, K3 gain 1000 S 3; EXT shift 6 / 7; settle 3 us
  pc_decim_config(2, PC_DECIM_SET_FIR, 19, 3000, PC_DECIM_HAS_FIR, &c);
  T_EQ(c.gain, 100); T_EQ(c.shift, 1); T_EQ(pc_decim_status(&c), 0xE2); T_EQ(pc_decim_mode(&c), 0x02);
  T_EQ(pc_decim_level16(128, c.gain, c.shift), 6400); T_EQ(pc_decim_ext_shift(&c), 6); T_EQ(pc_decim_settle_us(&c), 3);
  T_EQ(c.scale_q24, 335544);
  pc_decim_config(3, PC_DECIM_SET_FIR, 19, 3000, PC_DECIM_HAS_FIR, &c);
  T_EQ(c.gain, 1000); T_EQ(c.shift, 3); T_EQ(pc_decim_level16(255, c.gain, c.shift), 31875); T_EQ(pc_decim_ext_shift(&c), 7);

  //CIC3 stays exact with the FIR to N/2 = 10334: D 19999 (N 20000) K3, D 20667 K3, D 20671 falls back to CIC2
  pc_decim_config(3, PC_DECIM_SET_FIR, 19999, 3000, PC_DECIM_HAS_FIR, &c); T_EQ(c.k, 3); T_EQ(c.fir, 1); T_EQ(c.shift, 33);
  pc_decim_config(3, PC_DECIM_SET_FIR, 20667, 3000, PC_DECIM_HAS_FIR, &c); T_EQ(c.k, 3); T_EQ(c.why, PC_DECIM_WHY_NONE);
  pc_decim_config(3, PC_DECIM_SET_FIR, 20671, 3000, PC_DECIM_HAS_FIR, &c); T_EQ(c.k, 2); T_EQ(c.why, PC_DECIM_WHY_CIC3);
  T_EQ(c.fir, 1);

  //Not eligible: 20 MSa/s (N 10) runs the 0x1534 path with the enable written
  pc_decim_config(2, PC_DECIM_SET_FIR, 9, 3000, PC_DECIM_HAS_FIR, &c);
  T_EQ(c.fir, 0); T_EQ(c.gain, 100); T_EQ(c.shift, 0); T_EQ(pc_decim_status(&c), 0xC2);

  //Filter off with the FIR requested: 0x56 = 1 is written, nothing active; 0x1534 never gets the enable; no filter at all
  pc_decim_config(0, PC_DECIM_SET_FIR, 19, 3000, PC_DECIM_HAS_FIR, &c);
  T_EQ(c.k, 0); T_EQ(c.fir_en, 1); T_EQ(c.fir, 0); T_EQ(pc_decim_status(&c), 0x40);
  pc_decim_config(2, PC_DECIM_SET_FIR, 19, 3000, PC_DECIM_HAS_CIC, &c);
  T_EQ(c.fir_en, 0); T_EQ(c.fir, 0); T_EQ(c.gain, 400); T_EQ(pc_decim_status(&c), 0x82);
  pc_decim_config(2, PC_DECIM_SET_FIR, 19, 3000, PC_DECIM_HAS_NONE, &c);
  T_EQ(c.fir_en, 0); T_EQ(pc_decim_status(&c), 0);

  //PC_DECIM_SET_FIR never reaches 0x53; neither do bits 4..2
  pc_decim_config(2, PC_DECIM_SET_FIR | 0x1C, 19, 3000, PC_DECIM_HAS_FIR, &c);
  T_EQ(pc_decim_mode(&c), 0x02);
}

static void test_decim_fir_protocol(void)
{
  resp_t r;
  uint8_t p[16];

  //Cap bit 16; CIC2 + FIR at 10 MSa/s, 6000 samples
  setup(PC_FW_FPGA_VERSION);
  r = req(PC_CMD_GET_INFO, 0, 0);
  T_EQ(pc_get_u32(r.p + 20) & (PC_CAP_DECIM | PC_CAP_FIR), PC_CAP_DECIM | PC_CAP_FIR);
  T_EQ(r.p[1], 42);
  set_trigger(0x30, 0, 0, 0, 0, 3000, 6000, 0, 0, &r);
  T_EQ(r.h.status, 0);
  memset(p, 0, 4); p[0] = 2; p[1] = 0x08;
  r = req(PC_CMD_SET_DECIM, p, 4);
  T_EQ(r.h.status, 0); T_EQ(mock.decim_setting, 0x22);
  T_EQ(r.p[0], 2); T_EQ(r.p[1], 0x08); T_EQ(r.p[2], 0xE2); T_EQ(r.p[3], 1); T_EQ(pc_get_u32(r.p + 4), 20);
  T_EQ(pc_get_u64(r.p + 8), 100); T_EQ(pc_get_u32(r.p + 20), 10000000);

  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0);
  T_EQ(mock.decim_cur.fir, 1); T_EQ(mock.decim_cur.shift, 1); T_EQ(mock.decim_cur.scale_q24, 335544);
  r = wait_done(100);
  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(r.p[68], 0xE2); T_EQ(r.p[69], 1); T_EQ(pc_get_u32(r.p + 72), 20);
  r = req(PC_CMD_GET_DECIM, 0, 0);
  T_EQ(r.p[24], 0xE2); T_EQ(r.p[26], 0xE2); T_EQ(r.p[27], 1);

  //The 8-bit trace uses the FIR-mode gain
  memset(p, 0, 12); p[0] = 0x01; pc_put_u32(p + 4, 10); pc_put_u32(p + 8, 1);
  r = req(PC_CMD_READ_TRACE, p, 12);
  T_EQ(r.h.status, 0);
  {
    uint32_t a = (5292 + 10) % 8192;
    uint16_t v = (uint16_t)(mock.ring[0][a] | (mock.ring[1][a] << 8));
    T_EQ(r.p[48], pc_decim_to_code(v, 335544, (mock.ch[0].adc_a_comp + mock.ch[0].adc_b_comp) * 8));
  }

  //EXT latency with the FIR: 7 samples at N 20, K 2 (6 plus the capture stages' 40 ns)
  set_trigger(0x01, 2, 0, 0, 0, 0, 0, 0, 0, &r);
  r = req(PC_CMD_GET_DECIM, 0, 0);
  T_EQ(r.p[31], 7);
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(mock.arm_pre, 2993);
  r = wait_done(100);
  set_trigger(0x01, 0, 0, 0, 0, 0, 0, 0, 0, &r);

  //20 MSa/s (raw divider 9, N 10): requested, not active
  memset(p, 0, 8); p[0] = 1; pc_put_u32(p + 4, 9);
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  T_EQ(r.h.status, 0);
  r = req(PC_CMD_GET_DECIM, 0, 0);
  T_EQ(r.p[1], 0x08); T_EQ(r.p[2], 0xC2); T_EQ(r.p[3], 0); T_EQ(pc_get_u64(r.p + 8), 100);

  //Flags bit 4 and above refused; bits 0..2 (the retired core-order swap and falling-edge capture) accepted and dropped:
  //the setting, GET_DECIM's flags and the 0x53 mode carry nothing of them; FIR off again
  memset(p, 0, 4); p[0] = 2; p[1] = 0x10;
  r = req(PC_CMD_SET_DECIM, p, 4);  T_EQ(r.h.status, PC_E_BAD_ARG);
  p[1] = 0x07;
  r = req(PC_CMD_SET_DECIM, p, 4);
  T_EQ(r.h.status, 0); T_EQ(mock.decim_setting, 0x02); T_EQ(r.p[1], 0); T_EQ(r.p[2], 0x82);
  memset(p, 0, 4); p[0] = 4; p[1] = 0x07;
  r = req(PC_CMD_SET_DECIM, p, 4);
  T_EQ(r.h.status, 0); T_EQ(mock.decim_setting, 0x42); T_EQ(r.p[1], 0); T_EQ(r.p[2], 0x81);
  p[0] = 2; p[1] = 0;
  r = req(PC_CMD_SET_DECIM, p, 4);
  T_EQ(r.h.status, 0); T_EQ(mock.decim_setting, 0x02); T_EQ(r.p[2], 0x82);
}

//----------------------------------------------------------------------------------------------------------------------------------
// 1.17: FPGA 0x1536 sequencer (segmented capture, hardware averaging), docs/protocol.md section 14 row 56

static resp_t set_seq(uint8_t mode, uint8_t flags, uint8_t m, uint16_t count, uint16_t n, uint32_t hold_ns)
{
  uint8_t p[16];

  memset(p, 0, sizeof(p));
  p[0] = mode; p[1] = flags; p[2] = m;
  pc_put_u16(p + 4, count); pc_put_u16(p + 6, n); pc_put_u32(p + 8, hold_ns);
  return req(PC_CMD_SET_SEQ, p, 16);
}

static resp_t read_seq(uint8_t what, uint8_t chm, uint8_t sh, uint16_t first, uint16_t count)
{
  uint8_t p[12];

  memset(p, 0, sizeof(p));
  p[0] = what; p[1] = chm; p[2] = sh;
  pc_put_u16(p + 4, first); pc_put_u16(p + 6, count);
  return req(PC_CMD_READ_SEQ, p, 12);
}

static resp_t read_raw3(uint8_t mask, uint8_t layout, uint32_t seg, uint32_t off, uint32_t count)
{
  uint8_t p[16];

  memset(p, 0, sizeof(p));
  p[0] = mask; p[1] = 3; p[2] = layout;
  pc_put_u32(p + 4, (seg << 16) | off); pc_put_u32(p + 8, count);
  return req(PC_CMD_READ_RAW, p, 16);
}

static void seq_status(uint8_t flags, uint32_t count, uint16_t untrig)
{
  mock.seq_status[0] = flags;
  mock.seq_status[1] = (uint8_t)(count >> 16); mock.seq_status[2] = (uint8_t)(count >> 8); mock.seq_status[3] = (uint8_t)count;
  mock.seq_status[4] = (uint8_t)(untrig >> 8); mock.seq_status[5] = (uint8_t)untrig;
  mock.seq_status[6] = 0x20; mock.seq_status[7] = 0x03;
}

static void test_seq_segments(void)
{
  resp_t r;
  uint32_t i, s;

  setup(PC_FW_FPGA_VERSION);
  r = req(PC_CMD_GET_INFO, 0, 0);
  T_EQ(pc_get_u32(r.p + 20) & PC_CAP_SEQ, PC_CAP_SEQ); T_EQ(r.p[1], 42);
  r = status();
  //features: bits 0-8 of 1.26, bit 9 PEAK (fw-c6), bit 10 COUNTER (fw-c7), bit 11 LOGGER (fw-d4); 12 / 13 reserved
  T_EQ(r.len, PC_STATUS_LEN); T_EQ(pc_get_u16(r.p + 44), 0x0FFF); T_EQ(r.p[46], 0); T_EQ(r.p[47], 0);
  mock.ui_avg_state = 2; mock.ui_avg_log2n = 6;
  r = status();
  T_EQ(r.p[46], 2); T_EQ(r.p[47], 6);
  r = req(PC_CMD_GET_DECIM, 0, 0);
  T_EQ(pc_get_u16(r.p + 32), 0x0FFF); T_EQ(r.p[34], 2); T_EQ(r.p[35], 6);

  //Default: off; the geometry the next arm writes (legacy: 1500 / 3000 samples = 750 / 1500 words)
  r = req(PC_CMD_GET_SEQ, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.len, 48); T_EQ(r.p[0], 0); T_EQ(r.p[16], 0); T_EQ(r.p[17], 0);
  T_EQ(pc_get_u16(r.p + 18), 750); T_EQ(pc_get_u16(r.p + 20), 1500); T_EQ(mock.seq_status_reads, 1);

  //Field checks
  r = set_seq(3, 0, 7, 4, 0, 0);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);
  r = set_seq(1, 2, 7, 4, 0, 0);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 1);
  r = set_seq(2, 1, 0, 1, 4, 0);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 1);   //circular averaging
  r = set_seq(1, 0, 4, 4, 0, 0);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);
  r = set_seq(1, 0, 13, 4, 0, 0); T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);
  r = set_seq(1, 0, 12, 0, 0, 0); T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);
  r = set_seq(1, 0, 12, 3, 0, 0); T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);   //8192 >> 12 = 2
  r = set_seq(1, 0, 7, 32, 0, 0); T_EQ(r.h.status, PC_E_STATE);   T_EQ(pc_get_u16(r.p), 5);   //1500 words > 126
  r = set_seq(2, 0, 0, 1, 300, 0); T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 6);  //legacy N > 257
  r = set_seq(2, 0, 0, 2, 16, 0); T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);   //2 x 1500 > 2048
  r = req(PC_CMD_GET_SEQ, 0, 0);
  T_EQ(r.p[0], 0);                                                //nothing taken

  //README bench check 2: 32 segments of m = 7, pre 16 / total 120 words, hold-off 1 us
  set_trigger(0x38, 0, 0, 0, 0, 32, 240, 0, 0, &r);
  T_EQ(r.h.status, 0);
  r = set_seq(1, 0, 7, 32, 0, 1001);
  T_EQ(r.h.status, 0); T_EQ(r.len, 48);
  T_EQ(r.p[0], 1); T_EQ(r.p[2], 7); T_EQ(pc_get_u16(r.p + 4), 32); T_EQ(pc_get_u32(r.p + 8), 1001);
  T_EQ(pc_get_u32(r.p + 12), 201); T_EQ(r.p[16], 0); T_EQ(pc_get_u16(r.p + 18), 16); T_EQ(pc_get_u16(r.p + 20), 120);
  T_EQ(pc_get_u16(r.p + 22), 64);

  //ARM: the run setting goes to the HAL; auto mode arms the FPGA's own time-out (no firmware forcing between segments)
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(mock.seq_arms, 1); T_EQ(mock.seq_cfg.mode, 1); T_EQ(mock.seq_cfg.count, 32);
  T_EQ(mock.seq_cfg.m, 7); T_EQ(mock.seq_cfg.holdoff_ns, 1001); T_EQ(mock.arm_pre, 16); T_EQ(mock.arm_total, 120);
  T_EQ(mock.arm_normal, 0);
  T_EQ(mock.arm_auto, 240);                                     //0x0E = the total samples (0x153B: no slot-word move)

  //Table: segment s triggered at s x 100 us (20000 x 5 ns), offset 7 s mod 128; segment 5 untriggered, 10 never written
  for(s=0;s<32;s++)
  {
    pc_seq_entry e;

    e.timestamp = 20000ull * s; e.offset = (uint16_t)((7 * s) % 128); e.triggered = (s != 5); e.valid = (s != 10);
    mock.acc[s] = pc_seq_entry_encode(&e);
  }
  seq_status(0x81, 32, 1);
  mock.polls_to_trigger = -1; mock.polls_to_done = 4;
  mock.now += 5000;                                               //well past any firmware auto deadline
  r = wait_done(1000);
  T_EQ(r.p[1], PC_ACQ_DONE); T_EQ(mock.forces, 0);
  T_EQ(r.p[2] & 0x05, 0x01);                                      //triggered (it holds triggered segments), no time-out
  T_EQ(mock.trace_builds, 0);                                     //no single record to show
  T_EQ(pc_get_u32(r.p + 24), 0); T_EQ(S.kept_state, PC_KEPT_NONE);  //1.30: a run is not kept as a single

  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(r.len, PC_CAPTURE_INFO_LEN); T_EQ(r.p[76], 1); T_EQ(r.p[77], 0); T_EQ(r.p[78], 7); T_EQ(r.p[79], 0);
  T_EQ(pc_get_u32(r.p + 80), 32); T_EQ(pc_get_u16(r.p + 84), 1); T_EQ(pc_get_u16(r.p + 86), 32);
  T_EQ(pc_get_u32(r.p + 92), 1001);

  //Table, little-endian u64 per entry
  r = read_seq(0, 0, 0, 0, 32);
  T_EQ(r.h.status, 0); T_EQ(r.len, 16 + 32 * 8);
  T_EQ(pc_get_u32(r.p), 1); T_EQ(pc_get_u16(r.p + 4), 0); T_EQ(pc_get_u16(r.p + 6), 32); T_EQ(r.p[8], 0);
  T_EQ(r.p[9], 0); T_EQ(r.p[10], 7); T_EQ(pc_get_u16(r.p + 12), 16); T_EQ(pc_get_u16(r.p + 14), 120);
  for(s=0;s<32;s++)
    T_EQ(pc_get_u64(r.p + 16 + 8 * s), mock.acc[s]);
  r = read_seq(0, 0, 0, 30, 2);   T_EQ(r.h.status, 0); T_EQ(pc_get_u64(r.p + 16), mock.acc[30]);
  r = read_seq(0, 0, 0, 32, 1);   T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);
  r = read_seq(0, 0, 0, 31, 2);   T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 6);
  r = read_seq(0, 0, 0, 0, 0);    T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 6);
  r = read_seq(1, 1, 0, 0, 1);    T_EQ(r.h.status, PC_E_STATE);   T_EQ(pc_get_u16(r.p), 2);
  r = read_seq(2, 0, 0, 0, 1);    T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);

  //Segment 3: offset 21, record start (21 - 16) mod 128 = 5 in slot 3 (absolute word 389)
  r = read_raw3(0x01, 0, 3, 0, 120);
  T_EQ(r.h.status, 0); T_EQ(r.len, 16 + 120);
  T_EQ(pc_get_u16(r.p + 4), 3 * 128 + 5); T_EQ(pc_get_u16(r.p + 6), 128); T_EQ(pc_get_u32(r.p + 8), 120);
  for(i=0;i<120;i++)
    T_EQ(r.p[16 + i], mock.ring[0][3 * 128 + ((5 + i) % 128)]);

  //Segment 31: offset 89 + 7 = 217 mod 128 = 89; start 73, wraps at the slot end after 55 words; layout 1, both cores
  r = read_raw3(0x03, 1, 31, 10, 100);
  T_EQ(r.h.status, 0); T_EQ(r.len, 16 + 200); T_EQ(pc_get_u16(r.p + 4), 31 * 128 + 83);
  for(i=0;i<100;i++)
  {
    uint32_t w = 31 * 128 + ((83 + i) % 128);

    T_EQ(r.p[16 + 2 * i], mock.ring[1][w]);                       //B before A (PC_INTERLEAVE_ORDER 0)
    T_EQ(r.p[16 + 2 * i + 1], mock.ring[0][w]);
  }

  r = read_raw3(0x01, 0, 10, 0, 10);  T_EQ(r.h.status, PC_E_STATE);   T_EQ(pc_get_u16(r.p), 5);   //not recorded
  r = read_raw3(0x01, 0, 32, 0, 10);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);
  r = read_raw3(0x01, 0, 0, 0, 129);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 8);

  //Ring-relative modes make no sense for a segment run; absolute still works; READ_TRACE has no record
  {
    uint8_t p[16];

    memset(p, 0, 16); p[0] = 1; p[1] = 1; pc_put_u32(p + 8, 10);
    r = req(PC_CMD_READ_RAW, p, 16);  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), 4);
    p[1] = 0;
    r = req(PC_CMD_READ_RAW, p, 16);  T_EQ(r.h.status, 0);
    memset(p, 0, 12); p[0] = 1;
    r = req(PC_CMD_READ_TRACE, p, 12); T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), 5);
  }

  r = req(PC_CMD_GET_SEQ, 0, 0);
  T_EQ(r.p[34], 1); T_EQ(pc_get_u32(r.p + 36), 1); T_EQ(pc_get_u32(r.p + 40), 32); T_EQ(pc_get_u16(r.p + 44), 1);
  T_EQ(r.p[46], 1);

  //A UI conversion overwrites the run
  ui_capture(200);
  r = read_seq(0, 0, 0, 0, 1);    T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), 0);
  r = read_raw3(0x01, 0, 0, 0, 1); T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), 4);

  //Circular run ended by STOP: completes as DONE (not aborted) with flags stopped + overflow, all 64 slots readable
  r = set_seq(1, 1, 7, 4, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.p[1], 1);
  mock.polls_to_done = -1;
  seq_status(0x64, 1000, 0);
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(mock.seq_cfg.flags, 1);
#if PC_DEBUG
  //fw-left: FORCE does not end a run (STOP does): no force, no stop
  {
    uint32_t f = mock.forces;

    r = req(PC_CMD_FORCE, 0, 0);
    T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), 0);
    T_EQ(mock.forces, f); T_EQ(mock.seq_stops, 0);
  }
#endif
  r = req(PC_CMD_STOP, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(mock.seq_stops, 1); T_EQ(r.p[1], PC_ACQ_ARMED);
  r = wait_done(100);
  T_EQ(r.h.status, 0); T_EQ(r.p[1], PC_ACQ_DONE);
  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(r.p[77], 0x07); T_EQ(pc_get_u32(r.p + 80), 1000);
  r = read_seq(0, 0, 0, 0, 64);   T_EQ(r.h.status, 0);
  r = read_seq(0, 0, 0, 0, 65);   T_EQ(r.h.status, PC_E_BAD_ARG);

  //The geometry changed after SET_SEQ: ARM refuses, nothing armed
  r = set_seq(1, 0, 7, 4, 0, 0);
  set_trigger(0x30, 0, 0, 0, 0, 32, 1000, 0, 0, &r);
  i = mock.arms;
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), 3); T_EQ(mock.arms, i);
  r = req(PC_CMD_GET_SEQ, 0, 0);
  T_EQ(r.p[16], PC_SEQ_FIT_TOTAL);

  //Off again: a plain capture, and the HAL is told mode 0 (it writes 0x57 = 0)
  r = set_seq(0, 0, 0, 0, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.p[0], 0);
  mock.polls_to_done = 3; mock.polls_to_trigger = 2;
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(mock.seq_cfg.mode, 0); T_EQ(mock.arm_normal, 1);    //a single auto capture: firmware auto
  r = wait_done(100);
  T_EQ(mock.trace_builds, 1);
  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(r.p[76], 0);
  r = read_seq(0, 0, 0, 0, 1);    T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), 0);
}

//----------------------------------------------------------------------------------------------------------------------------------
// fw 0.2.62 (protocol 1.19): every full-rate host capture is checked before READ_RAW (enc_heal.h): FPGA read 0x33 (bit 0
// = an encode check failed), or the B-against-A residual of the record after a rate write. A bad capture is
// discarded and re-armed with the same setting, at most EH_MAX_TRIES times.

//Raw divider (SET_TIMEBASE mode 1)
static void enc_divider(uint32_t d)
{
  uint8_t p[8];
  resp_t  r;

  memset(p, 0, 8); p[0] = 1; pc_put_u32(p + 4, d);
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  T_EQ(r.h.status, 0);
}

//ARM, then WAIT; returns the WAIT answer
static resp_t enc_capture(void)
{
  resp_t r = req(PC_CMD_ARM, 0, 0);

  T_EQ(r.h.status, 0);
  return wait_done(1000);
}

//After fw 0.3.3 (owner 2026-11-13, protocol row 73): a mode 1 divider that is one of the UI's rates becomes the UI's
//rate and time/div (the ACQ menu, the chip and the tap zoom kept 200 MSa/s while the FPGA ran the host's 500 kSa/s);
//any other divider runs raw
//AUTO_SET (1.31): the Scope's AUTO SET from the host; refused with a host capture pending and where the button is not
//the Scope's AUTO SET; a raw divider from before no longer holds; the Frequency response view closes first
static void test_auto_set(void)
{
  uint8_t p[8];
  resp_t  r;

  setup(PC_FW_FPGA_VERSION);

  //A raw divider (66.7 MSa/s) from the host, then AUTO SET: the UI's pair, GET_TIMEBASE reports its index
  mock.tb_adopt = 0;
  memset(p, 0, 8); p[0] = 1; pc_put_u32(p + 4, 2);
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  T_EQ(r.h.status, 0); T_EQ(S.tb_raw, 1);

  r = req(PC_CMD_AUTO_SET, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_STATUS_LEN); T_EQ(mock.autosets, 1); T_EQ(S.tb_raw, 0);
  r = req(PC_CMD_GET_TIMEBASE, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.p[0], 31); T_EQ(r.p[1], 0); T_EQ(pc_get_u32(r.p + 4), 0);

  //Where the button is not the Scope's AUTO SET: E_STATE with the reason, nothing run
  mock.autoset_rc = PC_AUTOSET_ROLL;
  r = req(PC_CMD_AUTO_SET, 0, 0);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_AUTOSET_ROLL);
  mock.autoset_rc = PC_AUTOSET_VIEW;
  r = req(PC_CMD_AUTO_SET, 0, 0);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_AUTOSET_VIEW);
  mock.autoset_rc = PC_AUTOSET_VIEWER;
  r = req(PC_CMD_AUTO_SET, 0, 0);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_AUTOSET_VIEWER);
  mock.autoset_rc = 0;
  T_EQ(mock.autosets, 1);

  //A host single pending: refused, the single stays armed
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(S.acq_state, PC_ACQ_ARMED);
  r = req(PC_CMD_AUTO_SET, 0, 0);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), 0); T_EQ(S.acq_state, PC_ACQ_ARMED); T_EQ(mock.autosets, 1);
  r = req(PC_CMD_STOP, 0, 0);
  T_EQ(r.h.status, 0);

  //The Frequency response view closes first
  mock.bode_view = 1;
  r = req(PC_CMD_AUTO_SET, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(mock.bode_view, 0); T_EQ(mock.autosets, 2);
}

//GET_MEASURES / SET_MEASURES (1.32): the Scope's measurement cards. The lists are taken per the mask and renumbered,
//bad arguments change nothing, and the acquisition is not touched (a host single stays armed, no settings_seq step)
static void test_measures(void)
{
  uint8_t p[28];
  resp_t  r;
  uint32_t seq;

  setup(PC_FW_FPGA_VERSION);

  //The defaults of the mock: nothing chosen
  r = req(PC_CMD_GET_MEASURES, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.len, 28); T_EQ(r.p[0], 0); T_EQ(r.p[1], 12); T_EQ(r.p[2], 0); T_EQ(r.p[3], 0);

  r = status();
  seq = pc_get_u32(r.p + 32);

  //CH1: Freq first, then Vpp, then Vmax (ranks 1, 2, 5 with a gap); CH2 given but not in the mask
  memset(p, 0, 28); p[1] = 12; p[2] = 0x01;
  p[4 + 6] = 1; p[4 + 4] = 2; p[4 + 0] = 5;
  p[16 + 3] = 1;
  r = req(PC_CMD_SET_MEASURES, p, 28);
  T_EQ(r.h.status, 0); T_EQ(r.len, 28); T_EQ(mock.measure_sets, 1);
  T_EQ(r.p[4 + 6], 1); T_EQ(r.p[4 + 4], 2); T_EQ(r.p[4 + 0], 3); T_EQ(r.p[4 + 1], 0);
  T_EQ(r.p[16 + 3], 0); T_EQ(r.p[0], 0);

  //CH2 and the flags; CH1 stays
  memset(p, 0, 28); p[0] = PC_MEAS_F_HIDE_CH1 | PC_MEAS_F_EXPANDED; p[1] = 12; p[2] = 0x06;
  p[16 + 11] = 1; p[16 + 10] = 1;                              //a tie: the lower item first
  r = req(PC_CMD_SET_MEASURES, p, 28);
  T_EQ(r.h.status, 0); T_EQ(r.p[0], PC_MEAS_F_HIDE_CH1 | PC_MEAS_F_EXPANDED);
  T_EQ(r.p[16 + 10], 1); T_EQ(r.p[16 + 11], 2); T_EQ(r.p[4 + 6], 1); T_EQ(r.p[4 + 0], 3);
  r = req(PC_CMD_GET_MEASURES, 0, 0);
  T_EQ(r.p[0], PC_MEAS_F_HIDE_CH1 | PC_MEAS_F_EXPANDED); T_EQ(r.p[16 + 11], 2); T_EQ(r.p[4 + 4], 2);

  //The screen's cards are not a capture setting
  r = status();
  T_EQ(pc_get_u32(r.p + 32), seq);

  //Bad arguments: nothing set
  memset(p, 0, 28); p[1] = 12; p[2] = 0x01; p[4] = 13;
  r = req(PC_CMD_SET_MEASURES, p, 28);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);
  memset(p, 0, 28); p[0] = 0x08; p[1] = 12; p[2] = 0x04;
  r = req(PC_CMD_SET_MEASURES, p, 28);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);
  memset(p, 0, 28); p[1] = 11; p[2] = 0x01;
  r = req(PC_CMD_SET_MEASURES, p, 28);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 1);
  memset(p, 0, 28); p[1] = 12; p[2] = 0x08;
  r = req(PC_CMD_SET_MEASURES, p, 28);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);
  r = req(PC_CMD_SET_MEASURES, p, 27);
  T_EQ(r.h.status, PC_E_BAD_LEN);
  T_EQ(mock.measure_sets, 2);

  //A host single pending: the cards change, the single stays armed
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(S.acq_state, PC_ACQ_ARMED);
  memset(p, 0, 28); p[1] = 12; p[2] = 0x04;
  r = req(PC_CMD_SET_MEASURES, p, 28);
  T_EQ(r.h.status, 0); T_EQ(r.p[0], 0); T_EQ(S.acq_state, PC_ACQ_ARMED); T_EQ(mock.measure_sets, 3);
  r = req(PC_CMD_STOP, 0, 0);
  T_EQ(r.h.status, 0);
}

//GET_VIEW / SET_VIEW (1.33, cap UI_CONTROL): the body, argument and state checks before anything changes, the mask
//applied, the effects reported, the roll time bases of SET_TIMEBASE, settings_seq only for time base changes
static resp_t view_set(uint32_t mask, const uint8_t *body)
{
  uint8_t p[PC_VIEW_LEN];

  memset(p, 0, sizeof(p));
  if(body)
    memcpy(p, body, PC_VIEW_LEN);
  pc_put_u32(p, mask);
  pc_put_u32(p + 4, 0);
  return req(PC_CMD_SET_VIEW, p, PC_VIEW_LEN);
}

static void test_view(void)
{
  extern uint8_t mock_display_mode;
  uint8_t  b[PC_VIEW_LEN], tp[8];
  resp_t   r;
  uint32_t seq;

  setup(PC_FW_FPGA_VERSION);
  mock_display_mode = 0;

  //The defaults: Scope, no roll, the boot values of phosphor.c and spectrum.c
  r = req(PC_CMD_GET_VIEW, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_VIEW_LEN);
  T_EQ(pc_get_u32(r.p), PC_VIEW_M_ALL); T_EQ(pc_get_u32(r.p + 4), 0);
  T_EQ(r.p[8], 0); T_EQ(r.p[9], 0); T_EQ(r.p[10], 24); T_EQ(r.p[11], 0); T_EQ(r.p[12], 0); T_EQ(r.p[13], 1);
  T_EQ(r.p[19], 1); T_EQ(r.p[20], 11); T_EQ(r.p[22], 1); T_EQ(r.p[23], 1); T_EQ(r.p[26], 23);
  T_EQ(pc_get_u64(r.p + 28), 12500000000ull); T_EQ(r.p[52], 3); T_EQ(r.p[53], 0); T_EQ(r.p[63], 0);
  memcpy(b, r.p, PC_VIEW_LEN);

  //Mask 0: nothing changes, the body comes back (a GET_VIEW body sent back is a valid request)
  r = view_set(0, b);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_VIEW_LEN); T_EQ(pc_get_u32(r.p + 4), 0); T_EQ(mock.view_sets, 1);

  //Arguments: refused before anything changes
  r = req(PC_CMD_SET_VIEW, b, 63);
  T_EQ(r.h.status, PC_E_BAD_LEN);
  r = view_set(0x00020000, b);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);
  memset(tp, 0, 8); memcpy(b + 4, "\x01\0\0\0", 4);
  r = req(PC_CMD_SET_VIEW, b, PC_VIEW_LEN);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);
  memset(b + 4, 0, 4);
  b[8] = 4;  r = view_set(PC_VIEW_M_MODE, b);    T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 8);
  b[8] = 5;  r = view_set(PC_VIEW_M_MODE, b);    T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 8);
  b[8] = 1; b[9] = 1; b[10] = 8;
  r = view_set(PC_VIEW_M_MODE | PC_VIEW_M_ROLL, b);     //roll with a Spectrum mode
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 9);
  b[9] = 2;  r = view_set(PC_VIEW_M_ROLL, b);    T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 9);
  b[9] = 1; b[10] = 9;
  r = view_set(PC_VIEW_M_ROLL, b);               T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 10);
  b[9] = 0; b[10] = 99;
  r = view_set(PC_VIEW_M_ROLL, b);               T_EQ(r.h.status, 0);                  //roll 0: timeperdiv ignored
  T_EQ(pc_get_u32(r.p + 4) & PC_VIEW_E_TIMEBASE_CHANGED, 0); T_EQ(r.p[10], 24);
  memcpy(b, r.p, PC_VIEW_LEN);
  b[11] = 2; r = view_set(PC_VIEW_M_XY, b);       T_EQ(pc_get_u16(r.p), 11); b[11] = 0;
  b[12] = 2; r = view_set(PC_VIEW_M_PHOSPHOR, b); T_EQ(pc_get_u16(r.p), 12); b[12] = 0;
  b[13] = 4; r = view_set(PC_VIEW_M_PERSIST, b);  T_EQ(pc_get_u16(r.p), 13); b[13] = 1;
  b[14] = 2; r = view_set(PC_VIEW_M_PALETTE, b);  T_EQ(pc_get_u16(r.p), 14); b[14] = 0;
  b[17] = 3; r = view_set(PC_VIEW_M_SPEC_CHANNEL, b); T_EQ(pc_get_u16(r.p), 17); b[17] = 0;
  b[18] = 2; r = view_set(PC_VIEW_M_SPEC_HISTORY, b); T_EQ(pc_get_u16(r.p), 18); b[18] = 0;
  b[19] = 3; r = view_set(PC_VIEW_M_SPEC_WINDOW, b);  T_EQ(pc_get_u16(r.p), 19); b[19] = 1;
  b[20] = 9; r = view_set(PC_VIEW_M_SPEC_FFT, b);     T_EQ(pc_get_u16(r.p), 20);
  b[20] = 13; r = view_set(PC_VIEW_M_SPEC_FFT, b);    T_EQ(pc_get_u16(r.p), 20); b[20] = 11;
  b[22] = 5; r = view_set(PC_VIEW_M_SPEC_AVERAGE, b); T_EQ(pc_get_u16(r.p), 22); b[22] = 1;
  b[23] = 3; r = view_set(PC_VIEW_M_SPEC_SCALE, b);   T_EQ(pc_get_u16(r.p), 23); b[23] = 1;
  pc_put_u16(b + 24, (uint16_t)-101); r = view_set(PC_VIEW_M_SPEC_REF, b); T_EQ(pc_get_u16(r.p), 24);
  pc_put_u16(b + 24, 61); r = view_set(PC_VIEW_M_SPEC_REF, b); T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 24);
  pc_put_u16(b + 24, 0);
  b[26] = 24; r = view_set(PC_VIEW_M_SPEC_SPAN, b);   T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 26);
  b[26] = 23;
  T_EQ(mock.view_sets, 2);

  //Span / centre need the spectrum shown
  r = view_set(PC_VIEW_M_SPEC_SPAN, b);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_VIEW_ST_SPEC);
  r = view_set(PC_VIEW_M_SPEC_CENTRE, b);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_VIEW_ST_SPEC);
  T_EQ(mock.view_sets, 2);

  //A channel that is off: Analyse both, the history channel
  mock.ch[1].enable = 0;
  b[17] = 2; r = view_set(PC_VIEW_M_SPEC_CHANNEL, b);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_VIEW_ST_CH_OFF);
  b[18] = 1; r = view_set(PC_VIEW_M_SPEC_HISTORY, b);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_VIEW_ST_CH_OFF);
  b[17] = 1; r = view_set(PC_VIEW_M_SPEC_CHANNEL, b);
  T_EQ(r.h.status, PC_E_STATE);
  mock.ch[0].enable = 0;                                        //both off: CH1 / CH2 accepted (the touch rule)
  r = view_set(PC_VIEW_M_SPEC_CHANNEL, b);
  T_EQ(r.h.status, 0); T_EQ(r.p[17], 1); T_EQ(r.p[52], 0);
  mock.ch[0].enable = mock.ch[1].enable = 1;
  b[17] = 0; b[18] = 0;
  r = status();
  seq = pc_get_u32(r.p + 32);

  //Spectrum (Waterfall) with the analysis settings in one request: the view's fields are not capture settings
  b[8] = 2; b[19] = 2; b[20] = 12; b[22] = 4; b[23] = 2; pc_put_u16(b + 24, (uint16_t)-40); b[26] = 10;
  pc_put_u64(b + 28, 1000000000ull);
  r = view_set(PC_VIEW_M_MODE | PC_VIEW_M_SPEC_WINDOW | PC_VIEW_M_SPEC_FFT | PC_VIEW_M_SPEC_AVERAGE | PC_VIEW_M_SPEC_SCALE |
               PC_VIEW_M_SPEC_REF | PC_VIEW_M_SPEC_SPAN | PC_VIEW_M_SPEC_CENTRE, b);
  T_EQ(r.h.status, 0); T_EQ(r.p[8], 2); T_EQ(r.p[16], 1); T_EQ(r.p[19], 2); T_EQ(r.p[20], 12); T_EQ(r.p[21], 11);
  T_EQ(r.p[22], 4); T_EQ(r.p[23], 2); T_EQ((int16_t)pc_get_u16(r.p + 24), -40); T_EQ(r.p[26], 10);
  T_EQ(pc_get_u64(r.p + 28), 1000000000ull);
  T_EQ(pc_get_u32(r.p + 4), PC_VIEW_E_FFT_LIMITED);
  T_EQ(mock_display_mode, 2);
  r = status();
  T_EQ(r.p[43], 2); T_EQ(pc_get_u32(r.p + 32), seq);

  //The span stops at the ladder's end, the centre is clamped; both reported
  b[26] = 0; pc_put_u64(b + 28, 30000000000ull);
  r = view_set(PC_VIEW_M_SPEC_SPAN | PC_VIEW_M_SPEC_CENTRE, b);
  T_EQ(r.h.status, 0); T_EQ(r.p[26], 3); T_EQ(pc_get_u64(r.p + 28), 25000000000ull);
  T_EQ(pc_get_u32(r.p + 4) & (PC_VIEW_E_SPAN_LIMITED | PC_VIEW_E_CENTRE_CLAMPED), PC_VIEW_E_SPAN_LIMITED | PC_VIEW_E_CENTRE_CLAMPED);

  //Roll on from the spectrum: the spectrum ends, the time base moves (settings_seq steps), SET_TIMEBASE reads it
  memcpy(b, r.p, PC_VIEW_LEN);
  b[9] = 1; b[10] = 4;
  r = view_set(PC_VIEW_M_ROLL, b);
  T_EQ(r.h.status, 0); T_EQ(r.p[8], 0); T_EQ(r.p[9], 1); T_EQ(r.p[10], 4);
  T_EQ(pc_get_u32(r.p + 4), PC_VIEW_E_SPECTRUM_ENDED | PC_VIEW_E_TIMEBASE_CHANGED | PC_VIEW_E_FFT_LIMITED);
  r = status();
  T_TRUE(pc_get_u32(r.p + 32) != seq); seq = pc_get_u32(r.p + 32);
  r = req(PC_CMD_GET_TIMEBASE, 0, 0);
  T_EQ(r.p[0], 4); T_EQ(r.p[1], 24);

  //Phosphor on while rolling: kept, not drawn (SUSPENDED); persistence and palette
  memcpy(b, r.p, 0); r = req(PC_CMD_GET_VIEW, 0, 0); memcpy(b, r.p, PC_VIEW_LEN);
  b[12] = 1; b[13] = 3; b[14] = 1;
  r = view_set(PC_VIEW_M_PHOSPHOR | PC_VIEW_M_PERSIST | PC_VIEW_M_PALETTE, b);
  T_EQ(r.h.status, 0); T_EQ(r.p[12], 1); T_EQ(r.p[13], 3); T_EQ(r.p[14], 1); T_EQ(r.p[15], 0); T_EQ(r.p[8], 0);
  T_EQ(pc_get_u32(r.p + 4), PC_VIEW_E_PHOSPHOR_CLEARED | PC_VIEW_E_PHOSPHOR_SUSPENDED | PC_VIEW_E_FFT_LIMITED);

  //Spectrum from roll: roll forced off at time base 20 (as the main menu), reported
  memcpy(b, r.p, PC_VIEW_LEN);
  b[8] = 1;
  r = view_set(PC_VIEW_M_MODE, b);
  T_EQ(r.h.status, 0); T_EQ(r.p[8], 1); T_EQ(r.p[9], 0); T_EQ(r.p[10], PC_VIEW_ROLL_OFF_TB);
  T_EQ(pc_get_u32(r.p + 4), PC_VIEW_E_ROLL_FORCED_OFF | PC_VIEW_E_TIMEBASE_CHANGED | PC_VIEW_E_PHOSPHOR_SUSPENDED |
                            PC_VIEW_E_FFT_LIMITED);

  //Scope again: the phosphor picture comes back (the switch stayed on), X-Y
  memcpy(b, r.p, PC_VIEW_LEN);
  b[8] = 0; b[11] = 1;
  r = view_set(PC_VIEW_M_MODE | PC_VIEW_M_XY, b);
  T_EQ(r.h.status, 0); T_EQ(r.p[8], 4); T_EQ(r.p[11], 1); T_EQ(r.p[15], 3);
  T_EQ(pc_get_u32(r.p + 4), PC_VIEW_E_PHOSPHOR_CLEARED | PC_VIEW_E_FFT_LIMITED);    //FFT_LIMITED: the state after
  r = status();
  T_EQ(r.p[43], 4);

  //SET_TIMEBASE 0..8: roll at that time base (1.33), any index; 11..34 leaves it as before
  memset(tp, 0, 8); pc_put_u32(tp + 4, 0);
  r = req(PC_CMD_SET_TIMEBASE, tp, 8);
  T_EQ(r.h.status, 0); T_EQ(r.p[0], 0); T_EQ(r.p[1], 28); T_EQ(mock.long_mode, 1); T_EQ(mock.view_mask, PC_VIEW_M_ROLL);
  pc_put_u32(tp + 4, 21);
  r = req(PC_CMD_SET_TIMEBASE, tp, 8);
  T_EQ(r.h.status, 0); T_EQ(r.p[0], 21); T_EQ(mock.long_mode, 0);

  //A host single pending: nothing that moves the time base (roll, span, a spectrum mode from roll); the rest is fine
  r = req(PC_CMD_GET_VIEW, 0, 0); memcpy(b, r.p, PC_VIEW_LEN);
  mock.polls_to_trigger = 100; mock.polls_to_done = 200;      //the single stays pending through the refusals
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(S.acq_state, PC_ACQ_ARMED);
  b[9] = 1; b[10] = 8;
  r = view_set(PC_VIEW_M_ROLL, b);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_VIEW_ST_HOST); T_EQ(mock.long_mode, 0);
  pc_put_u32(tp + 4, 8);
  r = req(PC_CMD_SET_TIMEBASE, tp, 8);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_VIEW_ST_HOST); T_EQ(mock.long_mode, 0);
  b[11] = 0;
  r = view_set(PC_VIEW_M_XY, b);
  T_EQ(r.h.status, 0); T_EQ(r.p[11], 0); T_EQ(S.acq_state, PC_ACQ_ARMED);
  r = req(PC_CMD_STOP, 0, 0);
  T_EQ(r.h.status, 0);

  //The Frequency response view: SET_VIEW does not close it by itself (not F_SCOPE); MODE in the request does
  mock.bode_view = 1;
  r = req(PC_CMD_GET_VIEW, 0, 0);
  T_EQ(r.p[8], 5); memcpy(b, r.p, PC_VIEW_LEN);
  b[12] = 0;
  r = view_set(PC_VIEW_M_PHOSPHOR, b);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_VIEW_ST_BODE); T_EQ(mock.bode_view, 1);
  b[19] = 0;
  r = view_set(PC_VIEW_M_SPEC_WINDOW, b);                       //a spectrum setting is kept for later: allowed
  T_EQ(r.h.status, 0); T_EQ(r.p[19], 0); T_EQ(mock.bode_view, 1);
  b[8] = 0;
  r = view_set(PC_VIEW_M_MODE | PC_VIEW_M_PHOSPHOR, b);
  T_EQ(r.h.status, 0); T_EQ(mock.bode_view, 0); T_EQ(r.p[8], 0); T_EQ(r.p[12], 0);
  T_TRUE(pc_get_u32(r.p + 4) & PC_VIEW_E_BODE_CLOSED);
  pc_put_u32(b, PC_VIEW_M_MODE | PC_VIEW_M_PHOSPHOR);
  pc_put_u32(b + 4, 0);

  //Read-only GET_VIEW is answered inside a menu, a SET_VIEW closes it first (the generic 1.23 rules)
  {
    uint16_t sq;

    mock.ui_modal = 1;
    mock.ui_cancels = 0;
    ui_run_modal(PC_MODAL_MS + 5);
    mock_clear_resps();
    sq = next_seq++;
    push_frame(PC_CMD_GET_VIEW, sq, 0, 0);
    ui_run_modal(5);
    T_TRUE(find_resp(sq, &r)); T_EQ(r.h.status, 0); T_EQ(r.len, PC_VIEW_LEN);
    T_EQ(mock.ui_modal, 1); T_EQ(mock.ui_cancels, 0);

    mock_clear_resps();
    sq = next_seq++;
    push_frame(PC_CMD_SET_VIEW, sq, b, PC_VIEW_LEN);            //b's mask: MODE | PHOSPHOR, as above
    ui_run_modal(20);
    pc_poll(&S, PC_CTX_MAIN);
    T_TRUE(find_resp(sq, &r)); T_EQ(r.h.status, 0); T_EQ(mock.ui_modal, 0); T_EQ(mock.ui_cancels, 1);
  }

  mock_display_mode = 0;
}

//GET_DISPLAY / SET_DISPLAY, GET_CARDS / SET_CARDS (1.34, cap UI_DISPLAY): the body, the argument and state checks before
//anything changes, the mask applied, the effects, settings_seq only for the trigger fields the fingerprint holds
static resp_t disp_set(uint32_t mask, const uint8_t *body)
{
  uint8_t p[PC_DISPLAY_LEN];

  memset(p, 0, sizeof(p));
  if(body)
    memcpy(p, body, PC_DISPLAY_LEN);
  pc_put_u32(p, mask);
  pc_put_u32(p + 4, 0);
  return req(PC_CMD_SET_DISPLAY, p, PC_DISPLAY_LEN);
}

static void test_display(void)
{
  extern uint8_t mock_display_mode;
  uint8_t  b[PC_DISPLAY_LEN];
  resp_t   r;
  uint32_t seq;

  setup(PC_FW_FPGA_VERSION);
  mock_display_mode = 0;

  //The defaults (scope_reset_config_data), RUN, both channels on
  r = req(PC_CMD_GET_DISPLAY, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_DISPLAY_LEN);
  T_EQ(pc_get_u32(r.p), PC_DISP_M_ALL); T_EQ(pc_get_u32(r.p + 4), 0);
  T_EQ(r.p[8], 1); T_EQ(r.p[9], 0); T_EQ(r.p[10], 25); T_EQ(r.p[11], 20); T_EQ(r.p[12], 0); T_EQ(r.p[15], 0);
  T_EQ(r.p[16], 1); T_EQ(r.p[19], 1); T_EQ(pc_get_u16(r.p + 20), 183); T_EQ(pc_get_u16(r.p + 22), 547);
  T_EQ(pc_get_u16(r.p + 24), 167); T_EQ(pc_get_u16(r.p + 26), 328); T_EQ(r.p[36], 0); T_EQ(r.p[37], 1);
  T_EQ(r.p[38], PC_DISP_S_RUN | PC_DISP_S_TRACE_OK | PC_DISP_S_AVG_OK); T_EQ(r.p[39], 3);
  T_EQ(pc_get_u16(r.p + 40), 1500); T_EQ(pc_get_u16(r.p + 42), 3000); T_EQ(r.p[46], 0); T_EQ(r.p[63], 0);
  memcpy(b, r.p, PC_DISPLAY_LEN);

  //Byte 45 in the protocol's order (as GET_TRIGGER byte 3): UI 1 single -> 2, UI 2 normal -> 1
  mock.trg.ui_mode = 1; r = req(PC_CMD_GET_DISPLAY, 0, 0); T_EQ(r.p[45], 2);
  mock.trg.ui_mode = 2; r = req(PC_CMD_GET_DISPLAY, 0, 0); T_EQ(r.p[45], 1);
  mock.trg.ui_mode = 0; r = req(PC_CMD_GET_DISPLAY, 0, 0); T_EQ(r.p[45], 0);

  //Mask 0: a read through SET (a GET body sent back is a valid request)
  r = disp_set(0, b);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_DISPLAY_LEN); T_EQ(pc_get_u32(r.p + 4), 0); T_EQ(mock.display_sets, 1);

  //Arguments, refused before anything changes
  r = req(PC_CMD_SET_DISPLAY, b, 63);           T_EQ(r.h.status, PC_E_BAD_LEN);
  r = disp_set(0x00080000, b);                   T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);
  b[4] = 1; r = req(PC_CMD_SET_DISPLAY, b, PC_DISPLAY_LEN); T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);
  b[4] = 0;
  b[8] = 2;   r = disp_set(PC_DISP_M_GRID, b);          T_EQ(pc_get_u16(r.p), 8);  b[8] = 1;
  b[9] = 3;   r = disp_set(PC_DISP_M_TRACE, b);         T_EQ(pc_get_u16(r.p), 9);  b[9] = 0;
  b[10] = 101; r = disp_set(PC_DISP_M_GRID_BRIGHT, b);  T_EQ(pc_get_u16(r.p), 10); b[10] = 25;
  b[11] = 101; r = disp_set(PC_DISP_M_SCREEN_BRIGHT, b); T_EQ(pc_get_u16(r.p), 11); b[11] = 20;
  b[12] = 2;  r = disp_set(PC_DISP_M_AVERAGE, b);       T_EQ(pc_get_u16(r.p), 12); b[12] = 0;
  b[15] = 2;  r = disp_set(PC_DISP_M_ALWAYS50, b);      T_EQ(pc_get_u16(r.p), 15); b[15] = 0;
  b[16] = 3;  r = disp_set(PC_DISP_M_TRIG_POSITION, b); T_EQ(pc_get_u16(r.p), 16); b[16] = 1;
  b[17] = 2;  r = disp_set(PC_DISP_M_TCURSOR, b);       T_EQ(pc_get_u16(r.p), 17); b[17] = 0;
  b[18] = 2;  r = disp_set(PC_DISP_M_VCURSOR, b);       T_EQ(pc_get_u16(r.p), 18); b[18] = 0;
  b[19] = 2;  r = disp_set(PC_DISP_M_CURSOR_LOCK, b);   T_EQ(pc_get_u16(r.p), 19); b[19] = 1;
  pc_put_u16(b + 20, 2);   r = disp_set(PC_DISP_M_TCURSOR_POS, b); T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 20);
  pc_put_u16(b + 20, 300); pc_put_u16(b + 22, 300);
  r = disp_set(PC_DISP_M_TCURSOR_POS, b);  T_EQ(pc_get_u16(r.p), 20);   //t1 = t2
  pc_put_u16(b + 22, 727); r = disp_set(PC_DISP_M_TCURSOR_POS, b);  T_EQ(pc_get_u16(r.p), 20);
  pc_put_u16(b + 24, 48);  r = disp_set(PC_DISP_M_VCURSOR_POS, b);  T_EQ(pc_get_u16(r.p), 24);
  pc_put_u16(b + 24, 200); pc_put_u16(b + 26, 450); r = disp_set(PC_DISP_M_VCURSOR_POS, b); T_EQ(pc_get_u16(r.p), 24);
  b[32] = 4;  r = disp_set(PC_DISP_M_REF_CLEAR, b);     T_EQ(pc_get_u16(r.p), 32); b[32] = 0;
  b[35] = 5;  r = disp_set(PC_DISP_M_MATH_MODE, b);     T_EQ(pc_get_u16(r.p), 35); b[35] = 0;
  b[36] = 4;  r = disp_set(PC_DISP_M_MATH_SOURCES, b);  T_EQ(pc_get_u16(r.p), 36); b[36] = 0;
  b[37] = 4;  r = disp_set(PC_DISP_M_MATH_SOURCES, b);  T_EQ(pc_get_u16(r.p), 37); b[37] = 1;
  T_EQ(mock.display_sets, 1);

  //G6 / G10 / G11 fields together: display state only, settings_seq stays
  r = status();
  seq = pc_get_u32(r.p + 32);
  b[8] = 0; b[9] = 1; b[10] = 60; b[11] = 70; b[17] = 1; b[18] = 1; b[19] = 0;
  pc_put_u16(b + 20, 100); pc_put_u16(b + 22, 600); pc_put_u16(b + 24, 100); pc_put_u16(b + 26, 400);
  pc_put_u32(b + 28, (uint32_t)-500); b[34] = 0x11; b[35] = 2; b[36] = 1; b[37] = 2;
  r = disp_set(PC_DISP_M_GRID | PC_DISP_M_TRACE | PC_DISP_M_GRID_BRIGHT | PC_DISP_M_SCREEN_BRIGHT | PC_DISP_M_TCURSOR |
               PC_DISP_M_VCURSOR | PC_DISP_M_CURSOR_LOCK | PC_DISP_M_TCURSOR_POS | PC_DISP_M_VCURSOR_POS |
               PC_DISP_M_HPOS | PC_DISP_M_REF_ENABLE | PC_DISP_M_MATH_MODE | PC_DISP_M_MATH_SOURCES, b);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p + 4), 0);
  T_EQ(r.p[8], 0); T_EQ(r.p[9], 1); T_EQ(r.p[10], 60); T_EQ(r.p[11], 70); T_EQ(r.p[17], 1); T_EQ(r.p[18], 1);
  T_EQ(r.p[19], 0); T_EQ(pc_get_u16(r.p + 20), 100); T_EQ(pc_get_u16(r.p + 22), 600); T_EQ(pc_get_u16(r.p + 26), 400);
  T_EQ((int32_t)pc_get_u32(r.p + 28), -500); T_EQ(r.p[34], 0x11); T_EQ(r.p[35], 2); T_EQ(r.p[36], 1); T_EQ(r.p[37], 2);
  T_EQ(r.p[32], 0); T_EQ(r.p[33], 0);
  r = status();
  T_EQ(pc_get_u32(r.p + 32), seq);

  //The record position clamped; REF clear before copy before enable (bit order); copy from an off channel refused
  r = req(PC_CMD_GET_DISPLAY, 0, 0); memcpy(b, r.p, PC_DISPLAY_LEN);
  pc_put_u32(b + 28, 99999);
  r = disp_set(PC_DISP_M_HPOS, b);
  T_EQ(r.h.status, 0); T_EQ((int32_t)pc_get_u32(r.p + 28), 2000); T_EQ(pc_get_u32(r.p + 4), PC_DISP_E_HPOS_CLAMPED);
  b[32] = 0x03; b[33] = 0x22;
  r = disp_set(PC_DISP_M_REF_CLEAR | PC_DISP_M_REF_COPY, b);
  T_EQ(r.h.status, 0); T_EQ(r.p[34], 0x22); T_EQ(mock.ref_copies, 0x22);
  mock.ch[1].enable = 0;
  b[33] = 0x10;
  r = disp_set(PC_DISP_M_REF_COPY, b);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_DISP_ST_CH_OFF); T_EQ(mock.ref_copies, 0x22);
  b[33] = 0x01;
  r = disp_set(PC_DISP_M_REF_COPY, b);
  T_EQ(r.h.status, 0); T_EQ(mock.ref_copies, 0x23);
  mock.ch[1].enable = 1;

  //Greyed controls: Trace style in X-Y / Sample Peak, Average in roll / Peak, the record position in roll / X-Y
  mock.view.xy = 1;
  r = disp_set(PC_DISP_M_TRACE, b);  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_DISP_ST_TRACE);
  r = disp_set(PC_DISP_M_HPOS, b);   T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_DISP_ST_HPOS);
  mock.view.xy = 0;
  mock.decim_setting = PC_DECIM_SET_PEAK;
  r = disp_set(PC_DISP_M_TRACE, b);   T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_DISP_ST_TRACE);
  b[12] = 1;
  r = disp_set(PC_DISP_M_AVERAGE, b); T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_DISP_ST_AVG);
  mock.decim_setting = 0;
  mock.long_mode = 1;
  r = disp_set(PC_DISP_M_AVERAGE, b); T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_DISP_ST_AVG);
  r = disp_set(PC_DISP_M_HPOS, b);    T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_DISP_ST_HPOS);
  mock.long_mode = 0;
  r = status();
  seq = pc_get_u32(r.p + 32);                                   //the mock's own changes above stepped it

  //UI Average on: reported not applied while the averaging does not run, then the state it runs in
  mock.ui_avg_state = 0;
  r = disp_set(PC_DISP_M_AVERAGE, b);
  T_EQ(r.h.status, 0); T_EQ(r.p[12], 1); T_EQ(r.p[13], 0); T_EQ(pc_get_u32(r.p + 4), PC_DISP_E_AVERAGE_NOT_APPLIED);
  mock.ui_avg_state = 2; mock.ui_avg_log2n = 4;
  r = req(PC_CMD_GET_DISPLAY, 0, 0);
  T_EQ(r.p[13], 2); T_EQ(r.p[14], 4);
  r = status();
  T_EQ(r.p[46], 2); T_EQ(pc_get_u32(r.p + 32), seq);
  mock.ui_avg_state = 0; mock.ui_avg_log2n = 0;
  b[12] = 0;
  r = disp_set(PC_DISP_M_AVERAGE, b);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p + 4), 0);

  //Always 50 % is in the fingerprint: settings_seq steps
  b[15] = 1;
  r = disp_set(PC_DISP_M_ALWAYS50, b);
  T_EQ(r.h.status, 0); T_EQ(r.p[15], 1);
  r = status();
  T_TRUE(pc_get_u32(r.p + 32) != seq); seq = pc_get_u32(r.p + 32);
  b[15] = 0;
  r = disp_set(PC_DISP_M_ALWAYS50, b);
  r = status(); seq = pc_get_u32(r.p + 32);

  //The 50 % level: the level moves (settings_seq steps); refused in STOP, a Spectrum view, EXT, roll with Auto
  mock.trg.level = 90;
  r = disp_set(PC_DISP_M_TRIG50, b);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p + 4), PC_DISP_E_LEVEL_CHANGED); T_EQ(mock.trg.level, 128); T_EQ(mock.trig50s, 1);
  r = status();
  T_TRUE(pc_get_u32(r.p + 32) != seq); seq = pc_get_u32(r.p + 32);
  mock.ui_run = 0;
  r = disp_set(PC_DISP_M_TRIG50, b); T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_DISP_ST_TRIG50);
  mock.ui_run = 1; mock_display_mode = 1;
  r = disp_set(PC_DISP_M_TRIG50, b); T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_DISP_ST_TRIG50);
  mock_display_mode = 0; mock.trg.source = 2;
  r = disp_set(PC_DISP_M_TRIG50, b); T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_DISP_ST_TRIG50);
  mock.trg.source = 0; mock.long_mode = 1;
  r = disp_set(PC_DISP_M_TRIG50, b); T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_DISP_ST_TRIG50);
  mock.trg.ui_mode = 2;                                         //roll with Normal: the channel menu's rule allows it
  r = disp_set(PC_DISP_M_TRIG50, b); T_EQ(r.h.status, 0);
  mock.long_mode = 0; mock.trg.ui_mode = 0;
  T_EQ(mock.trig50s, 2);

  //Position presets: the pretrigger (settings_seq steps); 75 % needs a record over 1000 samples
  b[16] = 0;
  r = disp_set(PC_DISP_M_TRIG_POSITION, b);
  T_EQ(r.h.status, 0); T_EQ(r.p[16], 0); T_EQ(pc_get_u16(r.p + 40), 750); T_EQ(pc_get_u32(r.p + 4), PC_DISP_E_PRETRIGGER_CHANGED);
  b[16] = 2;
  r = disp_set(PC_DISP_M_TRIG_POSITION, b);
  T_EQ(r.h.status, 0); T_EQ(r.p[16], 2); T_EQ(pc_get_u16(r.p + 40), 2000);
  r = status();
  T_TRUE(pc_get_u32(r.p + 32) != seq);
  r = req(PC_CMD_GET_TRIGGER, 0, 0);
  T_EQ(pc_get_u32(r.p + 4), 2000);
  mock.disp.samplecount = 1000;
  r = disp_set(PC_DISP_M_TRIG_POSITION, b); T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_DISP_ST_RECORD);
  mock.disp.samplecount = 3000;

  //A host single pending: no 50 % and no Position; the display fields are fine
  mock.polls_to_trigger = 100; mock.polls_to_done = 200;
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(S.acq_state, PC_ACQ_ARMED);
  r = disp_set(PC_DISP_M_TRIG50, b);         T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_DISP_ST_HOST);
  r = disp_set(PC_DISP_M_TRIG_POSITION, b);  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_DISP_ST_HOST);
  b[8] = 1;
  r = disp_set(PC_DISP_M_GRID, b);           T_EQ(r.h.status, 0); T_EQ(S.acq_state, PC_ACQ_ARMED);
  r = req(PC_CMD_STOP, 0, 0);
  T_EQ(r.h.status, 0);

  //The Frequency response view stays open (not F_SCOPE); the trigger fields and the record position are refused
  mock.bode_view = 1; mock.ui_run = 1;
  r = disp_set(PC_DISP_M_TRIG_POSITION, b); T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_DISP_ST_BODE);
  r = disp_set(PC_DISP_M_HPOS, b);          T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_DISP_ST_BODE);
  b[8] = 0;
  r = disp_set(PC_DISP_M_GRID, b);
  T_EQ(r.h.status, 0); T_EQ(r.p[8], 0); T_EQ(mock.bode_view, 1); T_TRUE(r.p[38] & PC_DISP_S_BODE);
  mock.bode_view = 0;

  //Read-only GET_DISPLAY inside a menu leaves it open; a SET_DISPLAY closes it first
  {
    uint16_t sq;

    mock.ui_modal = 1;
    mock.ui_cancels = 0;
    ui_run_modal(PC_MODAL_MS + 5);
    mock_clear_resps();
    sq = next_seq++;
    push_frame(PC_CMD_GET_DISPLAY, sq, 0, 0);
    ui_run_modal(5);
    T_TRUE(find_resp(sq, &r)); T_EQ(r.h.status, 0); T_EQ(r.len, PC_DISPLAY_LEN);
    T_EQ(mock.ui_modal, 1); T_EQ(mock.ui_cancels, 0);

    mock_clear_resps();
    sq = next_seq++;
    pc_put_u32(b, PC_DISP_M_GRID); pc_put_u32(b + 4, 0); b[8] = 1;
    push_frame(PC_CMD_SET_DISPLAY, sq, b, PC_DISPLAY_LEN);
    ui_run_modal(20);
    pc_poll(&S, PC_CTX_MAIN);
    T_TRUE(find_resp(sq, &r)); T_EQ(r.h.status, 0); T_EQ(r.p[8], 1); T_EQ(mock.ui_modal, 0); T_EQ(mock.ui_cancels, 1);
  }

  //Allowed while logging? GET yes (F_MODAL), SET no: covered by the generic dispatch (test_logger)
  T_EQ(mock.under_screen, 0);
}

static void test_cards(void)
{
  uint8_t b[PC_CARDS_LEN];
  resp_t  r;
  uint32_t seq;

  setup(PC_FW_FPGA_VERSION);

  //The defaults: spectrum CH1 Peak, Level, THD; CH2 Peak, Level; RBW, Time, Capture; Bode Level 4, -3dB 1, Peak 2, Q 3
  r = req(PC_CMD_GET_CARDS, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_CARDS_LEN);
  T_EQ(r.p[0], PC_CARDS_M_ALL); T_EQ(r.p[1], 4); T_EQ(r.p[2], 5); T_EQ(r.p[3], 10);
  T_EQ(r.p[4], 1); T_EQ(r.p[6], 3); T_EQ(r.p[9], 2); T_EQ(r.p[12], 1); T_EQ(r.p[16], 3);
  T_EQ(r.p[17], 4); T_EQ(r.p[18], 1); T_EQ(r.p[21], 3); T_EQ(r.p[27], 0); T_EQ(r.p[29], 0);
  memcpy(b, r.p, PC_CARDS_LEN);

  //Errors before anything changes
  r = req(PC_CMD_SET_CARDS, b, 31);  T_EQ(r.h.status, PC_E_BAD_LEN);
  b[0] = 0x20; r = req(PC_CMD_SET_CARDS, b, PC_CARDS_LEN); T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);
  b[0] = 0x1F;
  b[1] = 5; r = req(PC_CMD_SET_CARDS, b, PC_CARDS_LEN); T_EQ(pc_get_u16(r.p), 1); b[1] = 4;
  b[2] = 4; r = req(PC_CMD_SET_CARDS, b, PC_CARDS_LEN); T_EQ(pc_get_u16(r.p), 2); b[2] = 5;
  b[3] = 12; r = req(PC_CMD_SET_CARDS, b, PC_CARDS_LEN); T_EQ(pc_get_u16(r.p), 3); b[3] = 10;
  b[7] = 5; r = req(PC_CMD_SET_CARDS, b, PC_CARDS_LEN); T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 7); b[7] = 0;
  b[16] = 6; r = req(PC_CMD_SET_CARDS, b, PC_CARDS_LEN); T_EQ(pc_get_u16(r.p), 16); b[16] = 3;
  b[26] = 11; r = req(PC_CMD_SET_CARDS, b, PC_CARDS_LEN); T_EQ(pc_get_u16(r.p), 26); b[26] = 0;
  b[28] = 5; r = req(PC_CMD_SET_CARDS, b, PC_CARDS_LEN); T_EQ(pc_get_u16(r.p), 28); b[28] = 0;
  T_EQ(mock.cards_sets, 0);

  //Masked lists renumbered (ties by item index), unmasked ones kept; no settings_seq step
  r = status(); seq = pc_get_u32(r.p + 32);
  b[0] = PC_CARDS_M_SPEC_CH2 | PC_CARDS_M_BODE | PC_CARDS_M_SOURCES;
  b[4] = 0; b[5] = 0; b[6] = 0; b[7] = 0;                       //CH1's list is not masked: kept
  b[8] = 3; b[9] = 3; b[10] = 0; b[11] = 1;                     //-> 2, 3, 0, 1
  memset(b + 17, 0, 10); b[17 + 9] = 7; b[17 + 4] = 2;          //Thru, Q -> Q 1, Thru 2
  b[27] = 2; b[28] = 4;
  r = req(PC_CMD_SET_CARDS, b, PC_CARDS_LEN);
  T_EQ(r.h.status, 0);
  T_EQ(r.p[4], 1); T_EQ(r.p[5], 2); T_EQ(r.p[6], 3);
  T_EQ(r.p[8], 2); T_EQ(r.p[9], 3); T_EQ(r.p[10], 0); T_EQ(r.p[11], 1);
  T_EQ(r.p[17], 0); T_EQ(r.p[21], 1); T_EQ(r.p[26], 2); T_EQ(r.p[27], 2); T_EQ(r.p[28], 4);
  r = status();
  T_EQ(pc_get_u32(r.p + 32), seq);

  //The expanded flag is SET_MEASURES' (read only here)
  {
    uint8_t m[28];

    r = req(PC_CMD_GET_MEASURES, 0, 0); memcpy(m, r.p, 28);
    m[0] = PC_MEAS_F_EXPANDED; m[2] = 0x04;
    r = req(PC_CMD_SET_MEASURES, m, 28);
    T_EQ(r.h.status, 0);
    r = req(PC_CMD_GET_CARDS, 0, 0);
    T_EQ(r.p[29], 1);
  }
}

//The shared vectors (docs/protocol-vectors.json, written by mcp/src/fnirsi1013d/vectors.py): the payload of frame 0 of
//vector `name`, hex in the file. Returns its length, -1 when the vector is not there
static char *vec_text;

static int vec_payload(const char *name, uint8_t *out, int max)
{
  char key[96], *p, *q;
  int  n;

  snprintf(key, sizeof(key), "\"%s\"", name);
  if(!vec_text || !(p = strstr(vec_text, key)) || !(p = strstr(p, "\"payload\": \"")))
    return -1;

  p += strlen("\"payload\": \"");
  if(!(q = strchr(p, '"')))
    return -1;

  *q = 0;
  n = unhex(p, out, max);
  *q = '"';
  return n;
}

//1.34 and 1.36: the host vectors of the MCP side against this firmware: the boot bodies byte for byte, a request
//accepted, a refusal's payload (detail and text); REBOOT's request, answer and refusal
static void test_display_vectors(const char *path)
{
  FILE   *f = fopen(path, "rb");
  long    size;
  uint8_t v[512];
  int     n;
  resp_t  r;

  T_TRUE(f != NULL);
  if(!f)
    return;

  fseek(f, 0, SEEK_END);
  size = ftell(f);
  fseek(f, 0, SEEK_SET);
  vec_text = calloc((size_t)size + 1, 1);
  T_EQ(fread(vec_text, 1, (size_t)size, f), size);
  fclose(f);

  setup(PC_FW_FPGA_VERSION);
  n = vec_payload("host_resp_display_1_34", v, sizeof(v));
  T_EQ(n, PC_DISPLAY_LEN);
  r = req(PC_CMD_GET_DISPLAY, 0, 0);
  if(n == PC_DISPLAY_LEN)
    T_MEM(r.p, v, PC_DISPLAY_LEN);

  n = vec_payload("host_resp_cards_1_34", v, sizeof(v));
  T_EQ(n, PC_CARDS_LEN);
  r = req(PC_CMD_GET_CARDS, 0, 0);
  if(n == PC_CARDS_LEN)
    T_MEM(r.p, v, PC_CARDS_LEN);

  T_EQ(vec_payload("host_req_get_display", v, sizeof(v)), 0);
  T_EQ(vec_payload("host_req_get_cards", v, sizeof(v)), 0);

  n = vec_payload("host_req_set_display_grid", v, sizeof(v));
  T_EQ(n, PC_DISPLAY_LEN);
  if(n == PC_DISPLAY_LEN)
  {
    r = req(PC_CMD_SET_DISPLAY, v, (uint32_t)n);
    T_EQ(r.h.status, 0); T_EQ(r.p[8], 0); T_EQ(pc_get_u32(r.p + 4), 0);
  }

  //STOP, then 50 %: the refusal exactly as the vector has it
  r = req(PC_CMD_STOP, 0, 0);
  T_EQ(r.h.status, 0);
  {
    uint8_t p[PC_DISPLAY_LEN];

    memset(p, 0, sizeof(p));
    pc_put_u32(p, PC_DISP_M_TRIG50);
    r = req(PC_CMD_SET_DISPLAY, p, PC_DISPLAY_LEN);
  }
  n = vec_payload("host_resp_set_display_e_state_trig50", v, sizeof(v));
  T_EQ(r.h.status, PC_E_STATE); T_EQ(n, (int)r.len);
  if(n == (int)r.len)
    T_MEM(r.p, v, r.len);

  //1.36 REBOOT (merged with 1.34): the MCP side's request accepted, the answer byte for byte (card boot mode 4, save
  //allowed), the reset once the answer has left; the refusal of a wrong magic as the vector has it
  setup(PC_FW_FPGA_VERSION);
  mock.sd[PC_REBOOT_BOOT_SECTOR * 512 + 31] = 4;
  {
    uint8_t q[PC_REBOOT_REQ_LEN];

    n = vec_payload("host_req_reboot_save", q, sizeof(q));
    T_EQ(n, PC_REBOOT_REQ_LEN);
    if(n == PC_REBOOT_REQ_LEN)
    {
      r = req(PC_CMD_REBOOT, q, (uint32_t)n);
      n = vec_payload("host_resp_reboot_menu", v, sizeof(v));
      T_EQ(r.h.status, 0); T_EQ(n, PC_REBOOT_LEN); T_EQ(r.len, PC_REBOOT_LEN);
      if(n == PC_REBOOT_LEN)
        T_MEM(r.p, v, PC_REBOOT_LEN);
      mock_tx_release();
      pc_poll(&S, PC_CTX_MAIN);
      T_EQ(mock.reboots, 1); T_EQ(mock.reboot_save, 1); T_EQ(mock.reboot_delay, 250);
    }

    setup(PC_FW_FPGA_VERSION);
    memset(q, 0, sizeof(q));
    pc_put_u32(q, PC_FEL_MAGIC);
    r = req(PC_CMD_REBOOT, q, PC_REBOOT_REQ_LEN);
    n = vec_payload("host_resp_reboot_e_bad_arg_magic", v, sizeof(v));
    T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(n, (int)r.len);
    if(n == (int)r.len)
      T_MEM(r.p, v, r.len);
    T_EQ(mock.reboots, 0);
  }

  free(vec_text);
  vec_text = NULL;
}

static void test_timebase_adopt(void)
{
  uint8_t  p[8];
  resp_t   r;
  uint32_t seq0;

  setup(PC_FW_FPGA_VERSION);

  //The UI at 200 MSa/s (1us/div, index 29)
  memset(p, 0, 8); pc_put_u32(p + 4, 29);
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  T_EQ(r.h.status, 0); T_EQ(mock.tb.samplerate, 0);
  r = req(PC_CMD_GET_STATUS, 0, 0);
  seq0 = pc_get_u32(r.p + 32);

  //500 kSa/s by divider: the UI's pair takes it, GET_TIMEBASE reports the index, no raw divider
  p[0] = 1; pc_put_u32(p + 4, 399);
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  T_EQ(r.h.status, 0);
  T_EQ(mock.tb_adopted, 1); T_EQ(S.tb_raw, 0);
  T_EQ(mock.tb.samplerate, 8); T_EQ(mock.tb.timeperdiv, 20); T_EQ(mock.fpga_divider, 399);
  T_EQ(r.p[0], 20); T_EQ(r.p[1], 8); T_EQ(pc_get_u32(r.p + 4), 399); T_EQ(pc_get_u32(r.p + 8), 500000);
  r = req(PC_CMD_GET_STATUS, 0, 0);
  T_TRUE(pc_get_u32(r.p + 32) != seq0);

  //A host capture there is at the UI's own rate: nothing foreign on screen
  r = enc_capture();
  T_FALSE(disp_rate_foreign(mock_sr_div(mock.tb.samplerate)));

  //A divider no UI rate has stays raw: the UI's pair is kept, GET_TIMEBASE says 0xFF
  p[0] = 1; pc_put_u32(p + 4, 4);
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  T_EQ(r.h.status, 0); T_EQ(mock.tb_adopted, 1); T_EQ(S.tb_raw, 1);
  T_EQ(r.p[0], 0xFF); T_EQ(pc_get_u32(r.p + 4), 4); T_EQ(mock.tb.samplerate, 8);

  //The last short-mode rate (500 Sa/s) is adopted too
  p[0] = 1; pc_put_u32(p + 4, mock_sr_div(17));
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  T_EQ(r.h.status, 0); T_EQ(mock.tb_adopted, 2); T_EQ(S.tb_raw, 0); T_EQ(mock.tb.samplerate, 17);
}

//fw 0.2.87 (firmware/AGENTS.md section 57, fpga/al3/AGENTS.md "First-record saturation"): the host's raw divider 4095,
//then a UI time/div snap that writes no 0x0D (acq_view_fit), then a host ARM with CIC2 + FIR: the arm computes N and the
//shift from the divider the FPGA holds (N 4096, S 15), not from the UI table (D 199: S 7, every word 0xFFFF on the
//bench). GET_DECIM and GET_CAPTURE_INFO report that divider, and since battery finding 3 (2026-11-06) GET_TIMEBASE too:
//the snap does not end the raw divider, a capture's index stays 0xFF and the UI's own write of the rate ends it.
static void test_decim_held_divider(void)
{
  resp_t  r;
  uint8_t p[8];

  setup(PC_FW_FPGA_VERSION);
  set_trigger(0x30, 0, 0, 0, 0, 0, 4096, 0, 0, &r);
  T_EQ(r.h.status, 0);
  memset(p, 0, 4); p[0] = 2; p[1] = 0x08;
  r = req(PC_CMD_SET_DECIM, p, 4);
  T_EQ(r.h.status, 0);

  enc_divider(4095);
  r = req(PC_CMD_GET_DECIM, 0, 0);
  T_EQ(pc_get_u32(r.p + 16), 4095); T_EQ(pc_get_u32(r.p + 4), 4096); T_EQ(r.p[3], 15);

  //The snap: the UI's time/div and its table divider change, the FPGA keeps 4095
  mock.tb.timeperdiv = (uint8_t)(mock.tb.timeperdiv + 1);
  mock.tb.divider    = 199;
  r = req(PC_CMD_GET_STATUS, 0, 0);
  r = req(PC_CMD_GET_TIMEBASE, 0, 0);
  T_EQ(r.p[0], 0xFF); T_EQ(r.p[1], 0xFF); T_EQ(S.tb_raw, 1);    //the snap wrote no 0x0D: the raw divider still runs
  T_EQ(pc_get_u32(r.p + 4), 4095); T_EQ(pc_get_u32(r.p + 8), 200000000u / 4096);
  r = req(PC_CMD_GET_DECIM, 0, 0);
  T_EQ(pc_get_u32(r.p + 16), 4095); T_EQ(pc_get_u32(r.p + 4), 4096); T_EQ(r.p[3], 15);
  T_EQ(pc_get_u32(r.p + 20), 200000000u / 4096);

  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0);
  T_EQ(mock.decim_cur.k, 2); T_EQ(mock.decim_cur.n, 4096); T_EQ(mock.decim_cur.shift, 15);
  r = wait_done(1000);
  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(pc_get_u32(r.p + 16), 4095); T_EQ(r.p[69], 15); T_EQ(pc_get_u32(r.p + 72), 4096);
  T_EQ(r.p[20], 0xFF);

  //The UI selects a rate: the table's divider reaches the FPGA, the UI's pair is the truth again
  mock.fpga_divider = 199;
  r = req(PC_CMD_GET_STATUS, 0, 0);
  r = req(PC_CMD_GET_TIMEBASE, 0, 0);
  T_EQ(r.p[0], mock.tb.timeperdiv); T_EQ(pc_get_u32(r.p + 4), 199); T_EQ(S.tb_raw, 0);
}

//fw-hostdt (firmware/AGENTS.md section 103; bench report 2026-11-12): the screen's time scale under a host's raw
//divider. The UI at 200 us/div, 500 kSa/s (index 20, divider 399); the host's divider 9, then 0. The record each readout
//puts into the trace buffers carries the period it ran at (disp_rate.h; mock_hal's trace build notes it as
//pc_glue_decim_read does), so what the screen computes from it (scope_functions.c, menu.c, spectrum.c) is the record's:
//5 us and 500 ns per division of the trace drawn with the UI's pair. GET_TIMEBASE and the saved UI words are untouched.
static void dr_tdiv(const char *want)
{
  char t[32];

  disp_rate_tdiv_text(t, disp_rate_scale_ps(1000000000000ull / 5000, 399));     //the UI's 200 us/div
  T_STR(t, want);
}

static void dr_rate(const char *want)
{
  char t[32];

  disp_rate_rate_text(t);
  T_STR(t, want);
}

//The UI pair's divider, as the device's scope_ui_divider reads it (sample_rate_settings[scopesettings.samplerate]; the
//mock's tb.divider follows a raw write, the device's table index does not)
static uint32_t dr_ui(void)
{
  return mock_sr_div(mock.tb.samplerate);
}

static void test_screen_raw_divider(void)
{
  resp_t  r;
  uint8_t p[8];

  setup(PC_FW_FPGA_VERSION);
  //The raw path with the UI table's dividers (9, 0, 19), adoption off: since row 73 SET_TIMEBASE adopts those
  //(test_timebase_adopt), the screen's scale serves the other dividers
  mock.tb_adopt = 0;
  memset(p, 0, 8); pc_put_u32(p + 4, 20);
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  T_EQ(r.h.status, 0); T_EQ(dr_ui(), 399);

  //A host capture at the UI's own rate: nothing foreign, the 1.00o5 table paths
  r = enc_capture();
  T_EQ(disp_rate_divider(0), 399);
  T_FALSE(disp_rate_foreign(dr_ui()));

  //The raw divider 9 (20 MSa/s): the UI's pair and GET_TIMEBASE's 0xFF / 0xFF as before
  enc_divider(9);
  r = req(PC_CMD_GET_TIMEBASE, 0, 0);
  T_EQ(r.p[0], 0xFF); T_EQ(r.p[1], 0xFF); T_EQ(pc_get_u32(r.p + 4), 9);
  T_EQ(mock.tb.timeperdiv, 20); T_EQ(mock.tb.samplerate, 8); T_EQ(dr_ui(), 399);
  //Not captured yet: the screen still shows the 500 kSa/s record
  T_FALSE(disp_rate_foreign(dr_ui()));

  r = enc_capture();
  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(pc_get_u32(r.p + 16), 9); T_EQ(r.p[20], 0xFF);
  T_TRUE(disp_rate_foreign(dr_ui()));
  T_EQ(disp_rate_divider(dr_ui()), 9);                             //the spectrum's fs and READ_SPECTRUM's divider
  dr_tdiv("5us/div");
  dr_rate("20MSa/s");
  {
    char t[32];
    //A 483 kHz signal: 41.41 samples per period (Q16) is 2.071 us and 483.0 kHz, not 82.8 us (2 us per sample)
    ui_fmt_ps(t, disp_rate_samples_ps(2713846u));  T_STR(t, "2.071us");
    ui_fmt_mhz(t, disp_rate_freq_mhz(2713846u));   T_STR(t, "483.0kHz");
  }

  //The UI's own captures in RUN while the raw divider runs: a UI arm writes no 0x0D, the readout sees the raw divider
  ui_capture(100);
  disp_rate_note(pc_hal_divider_now(), 0);                         //what pc_glue_decim_read notes for that readout
  T_TRUE(disp_rate_foreign(dr_ui()));
  dr_tdiv("5us/div");

  //Divider 0 (200 MSa/s)
  enc_divider(0);
  r = enc_capture();
  dr_tdiv("500ns/div");
  dr_rate("200MSa/s");
  r = req(PC_CMD_GET_TIMEBASE, 0, 0);
  T_EQ(r.p[0], 0xFF); T_EQ(r.p[1], 0xFF);

  //A raw divider set while the 200 MSa/s record is on screen (STOP): the screen keeps that record's scale until a
  //capture at the new divider is read out
  enc_divider(19);
  dr_rate("200MSa/s");
  r = enc_capture();
  dr_rate("10MSa/s");
  dr_tdiv("10us/div");

  //The decimation filter at an even raw divider: the record's period is N x 5 ns, N = 2 (floor(D / 2) + 1) = 6
  set_trigger(0x30, 0, 0, 0, 0, 0, 4096, 0, 0, &r);
  T_EQ(r.h.status, 0);
  memset(p, 0, 4); p[0] = 2; p[1] = 0x08;
  r = req(PC_CMD_SET_DECIM, p, 4);
  T_EQ(r.h.status, 0);
  enc_divider(4);
  r = enc_capture();
  T_EQ(mock.decim_cur.k, 2); T_EQ(mock.decim_cur.n, 6);
  T_EQ(disp_rate_p5(), 6);
  dr_rate("33.3MSa/s");
  dr_tdiv("3us/div");

  //The UI selects its time base again (mode 0, as a time/div tap writes the table's divider): the next record is the
  //UI pair's and every table path is back
  memset(p, 0, 8); pc_put_u32(p + 4, 20);
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  T_EQ(r.h.status, 0);
  r = enc_capture();
  T_FALSE(disp_rate_foreign(dr_ui()));
  T_EQ(disp_rate_divider(dr_ui()), 399);
}

//fw 0.2.79 (protocol 1.24): the capture stages: caps bit 19 and features bit 7, the EXT shifts 4 / 3 words later, 0x53
//bits 3 / 4 kept 0, GET_HEALTH 104..123, GET_CAL 356..363, 0x36 read after full-rate host captures
static void test_capture_stages(void)
{
  resp_t       r;
  pc_decim_cfg c;
  int          has;

  setup(PC_FW_FPGA_VERSION);
  r = req(PC_CMD_GET_INFO, 0, 0);
  T_EQ(pc_get_u32(r.p + 20) & PC_CAP_CAPTURE_STAGES, PC_CAP_CAPTURE_STAGES);
  T_EQ(pc_get_u32(r.p + 20) & PC_CAP_ENC_CHECK, PC_CAP_ENC_CHECK);
  r = req(PC_CMD_GET_STATUS, 0, 0);
  T_EQ(pc_get_u16(r.p + 44), 0x0FFF);
  r = req(PC_CMD_GET_HEALTH, 0, 0);
  T_EQ(r.len, PC_HEALTH_LEN); T_EQ(r.p[0], 3);
  T_EQ(pc_get_u16(r.p + 104), CS_PO); T_EQ(r.p[106], PC_CAPF_HAS); T_EQ(pc_get_u32(r.p + 116), 0);
  mock.polls_to_trigger = 1; mock.polls_to_done = 1;
  enc_divider(0);
  enc_capture();
  T_EQ(mock.cap_checks, 1);
  mock.cap.cnt[2] = 37; mock.cap.flagged = 0x04; mock.cap.flags |= PC_CAPF_FLAGGED; mock.cap.flagged_n = 1;
  r = req(PC_CMD_GET_HEALTH, 0, 0);
  T_EQ(r.p[106], PC_CAPF_HAS | PC_CAPF_READ | PC_CAPF_FLAGGED); T_EQ(r.p[107], 0x04);
  T_EQ(pc_get_u16(r.p + 112), 37); T_EQ(pc_get_u32(r.p + 116), 1); T_EQ(pc_get_u32(r.p + 120), 1);

  //GET_CAL: the stored trailer and the value in effect
  mock.cap.trailer = CS_T_VALID; mock.cap.stored = 0x0924; mock.cap.stored_fpga = 0x153A; mock.cap.value = 0x0924;
  mock.cap.flags |= PC_CAPF_TRAINED;
  r = req(PC_CMD_GET_CAL, (const uint8_t *)"\x01", 1);
  T_EQ(r.len, 480); T_EQ(r.p[356], CS_T_VALID); T_EQ(r.p[357], PC_CAPF_HAS | PC_CAPF_TRAINED);
  T_EQ(pc_get_u16(r.p + 358), 0x0924); T_EQ(pc_get_u16(r.p + 360), 0x153A); T_EQ(pc_get_u16(r.p + 362), 0x0924);

  //EXT shifts: legacy 12 samples at dividers 0..3 (fw-153f, 0x153F: core A one word earlier at 1..3) and 14 from 4 up
  //(0x1539: 4 / 8); K >= 1 40 ns more
  has = pc_decim_has();
  T_EQ(has, PC_DECIM_HAS_FIR | PC_DECIM_HAS_CAPSTAGES);
  T_EQ(has, PC_DECIM_HAS_FIR | PC_DECIM_HAS_CAPSTAGES);
  pc_decim_config(0, 0x1C, 19, 3000, has, &c);
  T_EQ(c.cap, 1); T_EQ(pc_decim_mode(&c), 0);                   //0x53 bits 4..2 select nothing: written 0
  T_EQ(pc_decim_ext_shift_at(&c, 19), 14); T_EQ(pc_decim_ext_shift_at(&c, 0), 12); T_EQ(pc_decim_ext_shift_at(&c, 1999), 14);
  T_EQ(pc_decim_ext_shift_at(&c, 1), 12); T_EQ(pc_decim_ext_shift_at(&c, 3), 12); T_EQ(pc_decim_ext_shift_at(&c, 4), 14);
  pc_decim_config(1, 0, 1, 3000, has, &c);   T_EQ(pc_decim_ext_shift(&c), 16);       //(240 + 5 + 80) / 20 = 16.25 (0x1539: 12)
  pc_decim_config(2, 0, 19, 3000, has, &c);  T_EQ(pc_decim_ext_shift(&c), 3);        //(240 + 95 + 80) / 200 = 2.08
  pc_decim_config(0, 0x08, 19, 3000, PC_DECIM_HAS_FIR, &c);
  T_EQ(c.cap, 0); T_EQ(pc_decim_ext_shift_at(&c, 19), 8);
}

static void test_enc_check(void)
{
  resp_t   r;
  uint32_t arms, reads;
  uint8_t  p[16];

  //caps ENC_CHECK, features bit 5
  setup(PC_FW_FPGA_VERSION);
  r = req(PC_CMD_GET_INFO, 0, 0);
  T_EQ(pc_get_u32(r.p + 20) & PC_CAP_ENC_CHECK, PC_CAP_ENC_CHECK);
  T_EQ(r.p[35], 0);                                             //interleave order: B first
  r = req(PC_CMD_GET_STATUS, 0, 0);
  T_EQ(pc_get_u16(r.p + 44), 0x0FFF);

  //fw 0.2.72, core order: verified (caps bit 12 clear) only when the bitstream reported convention 1 at boot
  r = req(PC_CMD_GET_INFO, 0, 0);
  T_EQ(pc_get_u32(r.p + 20) & PC_CAP_INTERLEAVE_UNVERIFIED, 0);
  T_EQ(pc_get_u32(r.p + 20) & PC_CAP_READ_LAG_UNVERIFIED, PC_CAP_READ_LAG_UNVERIFIED);   //T3 still open
  //A boot 0x33 with another convention (enc_heal_hw.c: flag, data check): unverified, captures judged by data
  mock_reset(PC_FW_FPGA_VERSION);
  mock.enc.boot33 = 0xF2; mock.enc.flags = PC_ENCF_CONV_BAD; mock.enc.mode = EH_MODE_DATA;
  pc_session_init(&S);
  pc_poll(&S, PC_CTX_MAIN);
  r = req(PC_CMD_GET_INFO, 0, 0);
  T_EQ(pc_get_u32(r.p + 20) & PC_CAP_INTERLEAVE_UNVERIFIED, PC_CAP_INTERLEAVE_UNVERIFIED);
  mock.polls_to_trigger = 1; mock.polls_to_done = 1;
  enc_divider(0);
  r = enc_capture();
  T_EQ(r.p[1], PC_ACQ_DONE); T_EQ(mock.enc_status_reads, 0); T_EQ(mock.enc_last_why, EH_WHY_DATA);
  //...and the session never decides from the version alone: a bad boot byte without the flag
  mock_reset(PC_FW_FPGA_VERSION);
  mock.enc.boot33 = 0xF2;
  pc_session_init(&S);
  T_EQ(S.var.caps & PC_CAP_INTERLEAVE_UNVERIFIED, PC_CAP_INTERLEAVE_UNVERIFIED);

  //Divided rate (divider 19, Filter Off: the encodes gated by the divider): the FPGA's prediction includes the divider's
  //enable, so the 0x33 check covers this capture too: one bad capture, re-armed once with the same geometry, recovered
  setup(PC_FW_FPGA_VERSION);
  mock.polls_to_trigger = 1; mock.polls_to_done = 1;
  mock.enc_bad_arms = 1;
  reads = mock.read_calls;
  r = enc_capture();
  T_EQ(r.h.status, 0); T_EQ(r.p[1], PC_ACQ_DONE);
  T_EQ(mock.arms, 2); T_EQ(mock.enc_status_reads, 2); T_EQ(mock.read_calls, reads);
  T_EQ(mock.enc_last_why, EH_WHY_FLAG); T_EQ(mock.enc_last_note.ok, 1); T_EQ(mock.enc_last_note.tries, 1);

  //...but the data check (a rate write after the sampling reset) is for divider 0 only: its core A neighbours are
  //(D + 1) x 10 ns apart here, so nothing is checked and the ring is not read
  setup(PC_FW_FPGA_VERSION);
  mock.polls_to_trigger = 1; mock.polls_to_done = 1;
  mock.enc_bad_arms = -1;
  r = req(PC_CMD_ARM, 0, 0);
  mock.enc_written = 1;                                         //a rate write while the capture runs
  reads = mock.read_calls;
  r = wait_done(100);
  T_EQ(r.h.status, 0); T_EQ(r.p[1], PC_ACQ_DONE);
  T_EQ(mock.arms, 1); T_EQ(mock.enc_status_reads, 0); T_EQ(mock.enc_notes, 0); T_EQ(mock.read_calls, reads);
  mock.enc_written = 0;
  mock.enc_bad_arms = 0;

  //200 MSa/s, good: one 0x33 read, no ring read for the check, accepted
  setup(PC_FW_FPGA_VERSION);
  mock.polls_to_trigger = 1; mock.polls_to_done = 1;
  enc_divider(0);
  reads = mock.read_calls;
  r = enc_capture();
  T_EQ(r.p[1], PC_ACQ_DONE);
  T_EQ(mock.arms, 1); T_EQ(mock.enc_status_reads, 1); T_EQ(mock.read_calls, reads);
  T_EQ(mock.enc_notes, 1); T_EQ(mock.enc_last_note.bad, 0); T_EQ(mock.enc_events, 0);
  T_EQ(mock.enc_last_why, EH_WHY_FLAG);

  //Two bad captures, then good: re-armed twice with the same geometry, recovered, one event with the first 0x33
  mock.enc_bad_arms = 2;
  r = enc_capture();
  T_EQ(r.p[1], PC_ACQ_DONE);
  T_EQ(mock.arms, 1 + 3); T_EQ(mock.enc_status_reads, 1 + 3);
  T_EQ(mock.arm_pre, 750); T_EQ(mock.arm_total, 1500);
  T_EQ(mock.enc_last_note.done, 1); T_EQ(mock.enc_last_note.ok, 1); T_EQ(mock.enc_last_note.tries, 2);
  T_EQ(mock.enc_last_note.value, 0x77);
  T_EQ(mock.enc.bad, 1); T_EQ(mock.enc.recovered, 1); T_EQ(mock.enc_events, 1);
  //READ_RAW reads the good capture (the last arm's ring, record start 0x14 - 750 words)
  T_EQ(mock.enc_cur_bad, 0);
  memset(p, 0, 16); p[0] = 0x04; pc_put_u32(p + 4, (100 + 8192 - 750) % 8192); pc_put_u32(p + 8, 4);
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, 0); T_EQ(r.p[16], mock.ring[2][(100 + 8192 - 750) % 8192]);

  //GET_LINK_STATS 62-63 and GET_HEALTH 88..103
  r = req(PC_CMD_GET_LINK_STATS, 0, 0);
  T_EQ(pc_get_u32(r.p + 4 + 4 * 62), 1); T_EQ(pc_get_u32(r.p + 4 + 4 * 63), 1);
  r = req(PC_CMD_GET_HEALTH, 0, 0);
  T_EQ(r.len, PC_HEALTH_LEN); T_EQ(pc_get_u16(r.p + 2), PC_HEALTH_LEN); T_EQ(r.p[0], 3);
  T_EQ(r.p[88], EH_MODE_FLAG); T_EQ(r.p[89], EH_33_GOOD); T_EQ(r.p[90], PC_ENCF_READ); T_EQ(r.p[91], EH_33_GOOD);
  T_EQ(pc_get_u32(r.p + 92), 1); T_EQ(pc_get_u32(r.p + 96), 1); T_EQ(pc_get_u32(r.p + 100), 1 + 3);

  //Never good: EH_MAX_TRIES re-arms, then the capture is accepted and flagged
  mock.enc_bad_arms = -1;
  arms = mock.arms;
  r = enc_capture();
  T_EQ(r.p[1], PC_ACQ_DONE);
  T_EQ(mock.arms - arms, 1 + EH_MAX_TRIES);
  T_EQ(mock.enc_last_note.done, 1); T_EQ(mock.enc_last_note.ok, 0); T_EQ(mock.enc_last_note.tries, EH_MAX_TRIES);
  T_EQ(mock.enc.bad, 2); T_EQ(mock.enc.recovered, 1);
  r = req(PC_CMD_GET_HEALTH, 0, 0);
  T_EQ(r.p[89], 0x77); T_EQ(r.p[90], PC_ENCF_READ | PC_ENCF_GARBLED);

  //The next good capture clears the flag; a new ARM starts its own count
  mock.enc_bad_arms = 0;
  r = enc_capture();
  T_EQ(mock.enc_last_note.bad, 0);
  r = req(PC_CMD_GET_HEALTH, 0, 0);
  T_EQ(r.p[90], PC_ENCF_READ);

  //A failed re-arm (0x05 never ready) aborts the capture
  mock.enc_bad_arms = 1;
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0);
  mock.arm_fail = 1;
  r = wait_done(1000);
  r = req(PC_CMD_GET_STATUS, 0, 0);
  T_EQ(r.p[1], PC_ACQ_ABORTED);
  mock.arm_fail = 0;

  //fw 0.2.72: a rate write after the sampling reset (the UI or another host command while the capture runs): 0x33 bit 0
  //would be set by the write alone (bench 0x1538: 112 of 5798 re-armed), so the capture is judged by its data
  setup(PC_FW_FPGA_VERSION);
  mock.polls_to_trigger = 1; mock.polls_to_done = 1;
  enc_divider(0);
  T_EQ(mock.enc_written, 1);                                    //SET_TIMEBASE wrote 0x0D...
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(mock.enc_written, 0);                                    //...the arm's reset cleared it
  mock.enc_written = 1;                                         //a rate write while the capture runs
  reads = mock.read_calls;
  r = wait_done(100);
  T_EQ(r.p[1], PC_ACQ_DONE);
  T_EQ(mock.arms, 1); T_EQ(mock.enc_status_reads, 0); T_EQ(mock.read_calls - reads, 4);
  T_EQ(mock.enc_last_why, EH_WHY_DATA); T_EQ(mock.enc_last_note.bad, 0);
  T_EQ(mock.enc.checked, 1); T_EQ(mock.enc.bad, 0); T_EQ(mock.enc.replaced, 1);
  //...and a garbled one is still caught by the data and re-armed (the re-arm's capture: 0x33 again, good)
  mock.enc_bad_arms = 1;
  r = req(PC_CMD_ARM, 0, 0);
  mock.enc_written = 1;
  r = wait_done(100);
  T_EQ(r.p[1], PC_ACQ_DONE);
  T_EQ(mock.arms, 3); T_EQ(mock.enc_status_reads, 1); T_EQ(mock.enc.bad, 1); T_EQ(mock.enc.recovered, 1);
  T_EQ(mock.enc.replaced, 2); T_EQ(mock.enc_last_why, EH_WHY_FLAG);
  //Without a write the 0x33 path as before
  r = enc_capture();
  T_EQ(mock.enc_status_reads, 2); T_EQ(mock.enc.replaced, 2);
  //GET_LINK_STATS 64-67 (1.22): rate writes, filter writes, sampling resets, captures judged by their data
  r = req(PC_CMD_GET_LINK_STATS, 0, 0);
  T_EQ(pc_get_u16(r.p), 70); T_EQ(r.len, 4 + 4 * 70);
  T_EQ(pc_get_u32(r.p + 4 + 4 * 64), mock.fpga_rate_writes); T_TRUE(mock.fpga_rate_writes >= 1);
  T_EQ(pc_get_u32(r.p + 4 + 4 * 65), mock.fpga_filter_writes);
  T_EQ(pc_get_u32(r.p + 4 + 4 * 66), mock.arms); T_EQ(pc_get_u32(r.p + 4 + 4 * 67), 2);
}

static void test_seq_average(void)
{
  resp_t r;
  uint32_t i, s;

  //Legacy: 2 positions x 500 words (pre 50), N 16
  setup(PC_FW_FPGA_VERSION);
  set_trigger(0x38, 0, 0, 0, 1, 100, 1000, 0, 0, &r);
  r = set_seq(2, 0, 0, 2, 16, 0);
  T_EQ(r.h.status, 0); T_EQ(r.p[0], 2); T_EQ(pc_get_u16(r.p + 6), 16); T_EQ(pc_get_u16(r.p + 22), 4);
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(mock.seq_cfg.n, 16); T_EQ(mock.seq_cfg.count, 2); T_EQ(mock.arm_normal, 1);
  T_EQ(mock.seq_fmt16, 0);

  for(i=0;i<1000;i++)
    mock.acc[i] = ((uint64_t)(16 * 200 + i) << 48) | ((uint64_t)(16 * 150) << 32) | ((uint64_t)(16 * 100 + i) << 16) |
                  (uint64_t)(16 * 50);
  seq_status(0x82, 32, 3);
  r = wait_done(100);
  T_EQ(r.p[1], PC_ACQ_DONE); T_EQ(r.p[2] & 0x01, 0x01);
  T_EQ(mock.trace_builds, 1);                                     //the last raw record, as a normal capture
  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(r.p[76], 2); T_EQ(pc_get_u32(r.p + 80), 32); T_EQ(pc_get_u16(r.p + 84), 3); T_EQ(pc_get_u32(r.p + 88), 16);

  //S = 4 gives the mean; core A block then core B block per channel, CH1 then CH2
  r = read_seq(1, 3, 4, 0, 1000);
  T_EQ(r.h.status, 0); T_EQ(r.len, 16 + 2 * 1000 * 4);
  T_EQ(r.p[8], 1); T_EQ(r.p[9], 0); T_EQ(r.p[10], 4); T_EQ(r.p[11], 3);
  T_EQ(pc_get_u16(r.p + 12), 50); T_EQ(pc_get_u16(r.p + 14), 500);
  T_EQ(mock.seq_57, 0x02); T_EQ(mock.seq_shift, 4);
  for(i=0;i<1000;i+=37)
  {
    T_EQ(pc_get_u16(r.p + 16 + 2 * i), 50);
    T_EQ(pc_get_u16(r.p + 16 + 2000 + 2 * i), (16 * 100 + i) >> 4);
    T_EQ(pc_get_u16(r.p + 16 + 4000 + 2 * i), 150);
    T_EQ(pc_get_u16(r.p + 16 + 6000 + 2 * i), (16 * 200 + i) >> 4);
  }

  //The sums (0xFF on legacy = S 0), CH2 only, a window
  r = read_seq(1, 2, 0xFF, 500, 10);
  T_EQ(r.h.status, 0); T_EQ(r.len, 16 + 40); T_EQ(r.p[9], 0); T_EQ(r.p[10], 0); T_EQ(mock.seq_shift, 0);
  T_EQ(pc_get_u16(r.p + 16), 16 * 150); T_EQ(pc_get_u16(r.p + 36), 16 * 200 + 500);
  r = read_seq(1, 1, 0, 999, 2);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 6);
  r = read_seq(1, 0, 0, 0, 1);    T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 1);
  r = read_seq(1, 1, 32, 0, 1);   T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);
  r = read_seq(0, 0, 0, 0, 1);    T_EQ(r.h.status, PC_E_STATE);   T_EQ(pc_get_u16(r.p), 2);

  //16-bit records (CIC2 at 10 MSa/s): N up to 65536, 32-bit sums
  setup(PC_FW_FPGA_VERSION);
  mock.decim_setting = 2;
  set_trigger(0x38, 0, 0, 0, 1, 100, 1000, 0, 0, &r);
  r = set_seq(2, 0, 0, 2, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.p[17], 1); T_EQ(pc_get_u16(r.p + 6), 0); T_EQ(pc_get_u16(r.p + 18), 100);
  T_EQ(pc_get_u16(r.p + 20), 1000);
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(mock.seq_cfg.n, 65536); T_EQ(mock.seq_fmt16, 1);
  for(s=0;s<2000;s++)
    mock.acc[s] = ((uint64_t)(40000ull * 65536 + s) << 32) | (uint64_t)(1000ull * 65536 + s);
  seq_status(0x92, 131072, 0);
  r = wait_done(100);
  T_EQ(r.p[1], PC_ACQ_DONE);

  r = read_seq(1, 3, 0xFF, 0, 2000);
  T_EQ(r.h.status, 0); T_EQ(r.len, 16 + 2 * 2000 * 4); T_EQ(r.p[9], 0x03); T_EQ(r.p[10], 0xFF);
  T_EQ(mock.seq_57, 0x0A);
  T_EQ(pc_get_u32(r.p + 16 + 4 * 7), 1000u * 65536 + 7);
  T_EQ(pc_get_u32(r.p + 16 + 8000 + 4 * 1999), 40000u * 65536 + 1999);

  r = read_seq(1, 3, 16, 0, 2000);
  T_EQ(r.h.status, 0); T_EQ(r.len, 16 + 2 * 2000 * 2); T_EQ(r.p[9], 0x01); T_EQ(mock.seq_57, 0x02);
  T_EQ(pc_get_u16(r.p + 16 + 2 * 5), 1000); T_EQ(pc_get_u16(r.p + 16 + 4000 + 2 * 5), 40000);
  r = read_seq(1, 1, 0, 0, 1);
  T_EQ(pc_get_u16(r.p + 16), 0xFFFF);                              //clamped at S 0
}

//1.16 (row 55): GET_HEALTH in every poll context, CLEAR_RESTART, SD_INFO IDENT, SAVE_REPORT on the wire
static void test_diag_wire(void)
{
  resp_t r;

  setup(PC_FW_FPGA_VERSION);
  mock.life.rst.valid = 1;
  mock.life.rst.type  = 4;

  r = req_ctx(PC_CMD_GET_HEALTH, 0, 0, PC_CTX_ISR);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_HEALTH_LEN); T_EQ(r.p[4], PC_USB_CONFIGURED); T_EQ(r.p[44], 1);
  T_EQ(pc_get_u32(r.p + 16), 0x0005107Du);
  r = req_ctx(PC_CMD_GET_HEALTH, "\x01", 1, PC_CTX_BUSY);
  T_EQ(r.h.status, 0); T_EQ(r.p[44], 1); T_EQ(r.p[45], 4);       //the answer still shows the record ...
  T_EQ(mock.life_clears, 1); T_EQ(mock.life.rst.valid, 0);     //... then it is cleared
  r = req(PC_CMD_GET_HEALTH, "\x02", 1);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(mock.life_clears, 1);
  r = req(PC_CMD_GET_HEALTH, "\x80", 1);
#if PC_DEBUG
  T_EQ(r.h.status, 0);
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock.restart_tests, 1);
#else
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(mock.restart_tests, 0);
#endif

  r = req(PC_CMD_SD_INFO, "\x02", 1);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_SD_INFO_LEN); T_EQ(r.p[64], PC_ID_UNKNOWN); T_EQ(pc_get_u32(r.p + 96), 750 * 512);

  r = req(PC_CMD_SAVE_REPORT, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.len, 56); T_EQ(pc_get_u32(r.p), mock.report_len); T_EQ(pc_get_u16(r.p + 6), 27);
  T_EQ(memcmp(r.p + 8, "reports/report-00012-00.txt", 28), 0);
  mock.report_fail = 8;
  r = req(PC_CMD_SAVE_REPORT, 0, 0);
  T_EQ(r.h.status, PC_E_IO); T_EQ(pc_get_u16(r.p), 8);
  mock.sd_sectors = 0;
  r = req(PC_CMD_SAVE_REPORT, 0, 0);
  T_EQ(r.h.status, PC_E_IO); T_EQ(pc_get_u16(r.p), 0);
}

//1.37 (row 80): SAVE_PICTURE, MENU > Save picture from the host: the answer, every error path, no SD sector command
//behind it, a modal screen closed first, answered with a bitstream mismatch (F_BASIC)
static void test_save_picture(void)
{
  static const char *texts[] = { 0, "failed to create file", 0, "failed to write to file (card full?)",
                                 "failed to read the thumbnail file", 0, 0, "failed to create directory",
                                 "file system failure", "corrupt thumbnail file", "thumbnail file is full (1000 pictures)" };
  uint32_t reads, writes, i;
  uint16_t seq;
  resp_t   r;

  setup(PC_FW_FPGA_VERSION);
  reads  = mock.sd_reads;
  writes = mock.sd_writes;

  r = req(PC_CMD_SAVE_PICTURE, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_SAVE_PIC_LEN); T_EQ(pc_get_u32(r.p), 768070u); T_EQ(pc_get_u16(r.p + 4), 0);
  T_EQ(pc_get_u16(r.p + 6), 14); T_EQ(memcmp(r.p + 8, "pictures/1.bmp", 15), 0);
  for(i=8 + 14;i<PC_SAVE_PIC_LEN;i++)
    T_EQ(r.p[i], 0);

  //A save that went through after a message (the thumbnail list was corrupt and reset): the notice says so
  mock.pic_notice = PC_PIC_THUMB_CORRUPT;
  r = req(PC_CMD_SAVE_PICTURE, "\x55\x66", 2);                    //extra bytes ignored
  T_EQ(r.h.status, 0); T_EQ(pc_get_u16(r.p + 4), PC_PIC_THUMB_CORRUPT); T_EQ(memcmp(r.p + 8, "pictures/2.bmp", 15), 0);
  mock.pic_notice = 0;

  //Failures: E_IO with the scope's message as detail and text, nothing saved
  for(i=1;i<sizeof(texts) / sizeof(texts[0]);i++)
  {
    if(!texts[i])
      continue;

    mock.pic_fail = (int)i;
    r = req(PC_CMD_SAVE_PICTURE, 0, 0);
    T_EQ(r.h.status, PC_E_IO); T_EQ(pc_get_u16(r.p), i);
    T_EQ(r.len, 2 + strlen(texts[i])); T_EQ(memcmp(r.p + 2, texts[i], strlen(texts[i])), 0);
  }
  mock.pic_fail = 0;
  T_EQ(mock.pic_saves, 2);

  //The viewer open: E_STATE 0, nothing written
  mock.pic_viewer = 1;
  r = req(PC_CMD_SAVE_PICTURE, 0, 0);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), 0); T_EQ(mock.pic_saves, 2);
  mock.pic_viewer = 0;

  //The save is FatFs only: no SD sector read or write by the command
  T_EQ(mock.sd_reads, reads); T_EQ(mock.sd_writes, writes);

  //A menu open: it closes (1.23), then the main loop saves
  mock.ui_modal   = 1;
  mock.ui_cancels = 0;
  mock.now       += PC_MODAL_MS + 1;
  mock_clear_resps();
  seq = next_seq++;
  push_frame(PC_CMD_SAVE_PICTURE, seq, 0, 0);
  ui_run_modal(50);
  T_EQ(mock.ui_modal, 0); T_EQ(mock.ui_cancels, 1); T_EQ(mock.pic_saves, 2);
  pc_poll(&S, PC_CTX_MAIN);
  T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, 0); T_EQ(mock.pic_saves, 3);
  T_EQ(memcmp(r.p + 8, "pictures/3.bmp", 15), 0);

  //Not from the timer or a busy poll (main loop only)
  {
    uint32_t calls = mock.pic_calls;

    mock_clear_resps();
    seq = next_seq++;
    push_frame(PC_CMD_SAVE_PICTURE, seq, 0, 0);
    pc_poll(&S, PC_CTX_ISR);
    pc_poll(&S, PC_CTX_BUSY);
    T_EQ(mock.pic_calls, calls);
    pc_poll(&S, PC_CTX_MAIN);
    T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, 0); T_EQ(mock.pic_calls, calls + 1);
  }

  //No card: E_IO 0, the save not tried
  {
    uint32_t calls = mock.pic_calls;

    mock.sd_sectors = 0;
    r = req(PC_CMD_SAVE_PICTURE, 0, 0);
    T_EQ(r.h.status, PC_E_IO); T_EQ(pc_get_u16(r.p), 0); T_EQ(mock.pic_calls, calls);
  }

  //Another bitstream: still answered (F_BASIC, the screen is the firmware's)
  setup(0x153C);
  T_EQ(S.var.mismatch, 1);
  r = req(PC_CMD_SAVE_PICTURE, 0, 0);
  T_EQ(r.h.status, 0);

  //GET_INFO: proto 1.38 and the card cap the command is gated on
  setup(PC_FW_FPGA_VERSION);
  r = req(PC_CMD_GET_INFO, 0, 0);
  T_EQ(r.p[1], 42); T_EQ(pc_get_u32(r.p + 20) & PC_CAP_SD_SECTORS, PC_CAP_SD_SECTORS);
}

//fw 0.2.66 Bode plot (protocol 1.20, row 60): both commands need the decimation filter (0x1534+); BODE_CTRL passes the
//request through and turns the HAL's status into the reply; READ_BODE caps the rows to what fits; features bit 5
static void test_bode(void)
{
  extern int      mock_bode_status;
  extern uint16_t mock_bode_detail;
  extern uint8_t  mock_bode_req[16];
  extern uint32_t mock_bode_rows, mock_bode_first, mock_bode_max;
  uint8_t p[16];
  resp_t  r;

  setup(PC_FW_FPGA_VERSION);
  memset(p, 0, sizeof(p));
  r = req(PC_CMD_GET_STATUS, 0, 0);
  T_EQ(pc_get_u16(r.p + 44) & PC_FEAT_W_BODE, PC_FEAT_W_BODE);

  //Run 100 Hz .. 1 MHz, 50 points, Normal, Auto
  p[0] = 1; p[1] = 1; p[2] = 1; p[3] = 0;
  pc_put_u32(p + 4, 10000); pc_put_u32(p + 8, 100000000); pc_put_u16(p + 12, 50);
  mock_bode_status = PC_OK;
  r = req(PC_CMD_BODE_CTRL, p, 16);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_BODE_CTRL_RESP); T_EQ(pc_get_u32(r.p + 32), 1234);
  T_EQ(PC_BODE_CTRL_RESP, 58);                  //fw 0.2.93: 48..49 planned switches; 0.2.94: 50..57 AUTO SET CH2
  T_MEM(mock_bode_req, p, 16);

  //A short request is zero-extended (action only)
  r = req(PC_CMD_BODE_CTRL, p, 1);
  T_EQ(r.h.status, 0); T_EQ(mock_bode_req[1], 0); T_EQ(pc_get_u32(mock_bode_req + 4), 0);

  mock_bode_status = PC_E_BAD_ARG; mock_bode_detail = 4;
  r = req(PC_CMD_BODE_CTRL, p, 16);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);
  mock_bode_status = PC_E_STATE; mock_bode_detail = 2;
  r = req(PC_CMD_BODE_CTRL, p, 16);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), 2);
  mock_bode_status = PC_OK; mock_bode_detail = 0;

  //READ_BODE: all rows, a window, past the end
  mock_bode_rows = 50;
  memset(p, 0, sizeof(p));
  r = req(PC_CMD_READ_BODE, p, 8);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_BODE_HDR + 50 * PC_BODE_ROW); T_EQ(mock_bode_max, (PC_MAX_RESPONSE_PAYLOAD - 32) / 20);
  T_EQ(pc_get_u32(r.p + PC_BODE_HDR + 49 * PC_BODE_ROW), 1049);
  pc_put_u16(p, 45); pc_put_u16(p + 2, 3);
  r = req(PC_CMD_READ_BODE, p, 8);
  T_EQ(r.len, PC_BODE_HDR + 3 * PC_BODE_ROW); T_EQ(mock_bode_first, 45); T_EQ(pc_get_u32(r.p + PC_BODE_HDR), 1045);
  pc_put_u16(p, 60); pc_put_u16(p + 2, 0);
  r = req(PC_CMD_READ_BODE, p, 8);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_BODE_HDR);
  mock_bode_rows = 0;
}

//C6 peak detect (0x153C, protocol 1.26, docs/plans/fpga-0x153c.md section 4): the configuration and the mean-core maths
static void test_peak_math(void)
{
  pc_decim_cfg c;
  uint32_t g;
  int32_t  o;
  int      v;

  //K 1 to 0x53, no filter maths, the window N, the FIR request dropped; the filter's divider / total rules
  pc_decim_config(2, PC_DECIM_SET_PEAK | PC_DECIM_SET_FIR, 19, 3000, PC_DECIM_HAS_FIR | PC_DECIM_HAS_CAPSTAGES, &c);
  T_EQ(c.peak, 1); T_EQ(c.k, 1); T_EQ(c.n, 20); T_EQ(c.gain, 1); T_EQ(c.shift, 0); T_EQ(c.scale_q24, 0);
  T_EQ(c.fir_en, 0); T_EQ(c.fir, 0); T_EQ(c.why, PC_DECIM_WHY_NONE); T_TRUE(pc_decim_wide(&c));
  T_EQ(pc_decim_status(&c), 0x81); T_EQ(pc_decim_shift_byte(&c), 0xC0); T_EQ(pc_decim_cmd56(&c), 0x02);
  T_EQ(pc_decim_mode(&c), 0x01);
  T_EQ(pc_decim_rate(&c, 19), 10000000);
  T_EQ(pc_decim_ext_shift(&c), 2);                //the K = 1 boxcar's latency: (240 + 19 x 5 + 80 + 100) / 200
  T_EQ(pc_decim_ext_shift_at(&c, 19), 2);
  T_EQ(pc_decim_settle_us(&c), 3);                //(11 x 20 + 199) / 200 + 1
  pc_decim_config(0, PC_DECIM_SET_PEAK, 199, 3000, PC_DECIM_HAS_FIR, &c);
  T_EQ(c.peak, 1); T_EQ(c.k, 1); T_EQ(c.n, 200); T_EQ(pc_decim_rate(&c, 199), 1000000);
  T_EQ(pc_decim_ext_shift(&c), 1); T_EQ(pc_decim_settle_us(&c), 12);
  pc_decim_config(2, PC_DECIM_SET_PEAK, 0, 3000, PC_DECIM_HAS_FIR, &c);
  T_EQ(c.peak, 0); T_EQ(c.k, 0); T_EQ(c.why, PC_DECIM_WHY_FULLRATE); T_EQ(pc_decim_status(&c), 0);
  T_EQ(pc_decim_shift_byte(&c), 0); T_EQ(pc_decim_cmd56(&c), 0); T_FALSE(pc_decim_wide(&c));
  pc_decim_config(2, PC_DECIM_SET_PEAK, 19, 8192, PC_DECIM_HAS_FIR, &c);
  T_EQ(c.peak, 0); T_EQ(c.why, PC_DECIM_WHY_TOTAL);
  pc_decim_config(2, PC_DECIM_SET_PEAK, 19, 8190, PC_DECIM_HAS_FIR, &c);
  T_EQ(c.peak, 1);
  pc_decim_config(2, PC_DECIM_SET_PEAK, 19, 3000, PC_DECIM_HAS_NONE, &c);
  T_EQ(c.peak, 0); T_EQ(c.why, PC_DECIM_WHY_NOCAP);
  pc_decim_config(0, PC_DECIM_SET_PEAK | 0x04, 19, 3000, PC_DECIM_HAS_FIR, &c);
  T_EQ(pc_decim_mode(&c), 0x01); T_EQ(pc_decim_status(&c), 0x81);
  //The FIR's own flag without peak is unchanged
  pc_decim_config(2, PC_DECIM_SET_FIR, 199, 3000, PC_DECIM_HAS_FIR, &c);
  T_EQ(c.peak, 0); T_EQ(c.fir, 1); T_EQ(pc_decim_cmd56(&c), 0x01); T_EQ(pc_decim_shift_byte(&c), c.shift);

  //The mean-core correction: gains 1.02 / 0.98 (Q16 66846 / 64225), offsets -3.5 / +1.5 codes
  g = pc_peak_gain(66846, 64225);                          T_EQ(g, 65536);
  o = pc_peak_off(-3 * 65536 - 32768, 65536 + 32768);      T_EQ(o, -65536);
  T_EQ(pc_peak_code(128, g, o), 127); T_EQ(pc_peak_code(0, g, o), 0); T_EQ(pc_peak_code(255, g, o), 254);
  T_EQ(pc_peak_code(200, 70000, 0), 214);                  //213.6
  T_EQ(pc_peak_code(250, 70000, 0), 255);                  //clamped
  T_EQ(pc_peak_mid(100, 140, 65536, 0), 120); T_EQ(pc_peak_mid(100, 141, 65536, 0), 121);   //120.5 rounds up
  T_EQ(pc_peak_mid(100, 140, g, o), 119);
  T_EQ(pc_peak_mid(0, 255, 65536, 0), 128); T_EQ(pc_peak_mid(255, 255, 70000, 0), 255);

  //The trigger inverse round-trips every code within one raw step
  for(v=0;v<256;v++)
  {
    uint8_t raw  = pc_peak_level((uint8_t)v, 70000, -200000);
    int32_t back = pc_peak_code(raw, 70000, -200000);

    T_TRUE(((back - v <= 1) && (v - back <= 1)) || (raw == 0) || (raw == 255));
  }
  T_EQ(pc_peak_level(128, 65536, 0), 128); T_EQ(pc_peak_level(0, 65536, 65536), 0);
  T_EQ(pc_peak_level(255, 60000, 0), 255); T_EQ(pc_peak_level(100, 0, 0), 0);

  //Overload: either byte at a rail (ADoverload's layout)
  T_EQ(pc_peak_overload(0, 100), 0x01); T_EQ(pc_peak_overload(10, 255), 0xFE); T_EQ(pc_peak_overload(0, 255), 0xFF);
  T_EQ(pc_peak_overload(1, 254), 0);
}

//C6 peak detect on the wire: SET_DECIM filter 4, GET_DECIM, the refusals (FIR, averaging E_STATE 7, the total), a host
//capture (geometry, GET_CAPTURE_INFO 68 / 69 / 79, READ_RAW layout 3 and the layout 2 refusal, READ_TRACE midpoint and
//WIDE pairs, the overload rule), the way back and the legacy fallback at 200 MSa/s
static void test_peak_protocol(void)
{
  resp_t r;
  uint8_t p[24];
  uint32_t k, seq, start;

  setup(PC_FW_FPGA_VERSION);
  r = req(PC_CMD_GET_INFO, 0, 0);
  T_EQ(pc_get_u32(r.p + 20) & PC_CAP_PEAK_DETECT, PC_CAP_PEAK_DETECT);
  r = status();
  T_EQ(pc_get_u16(r.p + 44) & PC_FEAT_W_PEAK, PC_FEAT_W_PEAK);
  set_trigger(0x30, 0, 0, 0, 0, 1000, 2000, 0, 0, &r);                  //2000 words: an averaging run would fit
  T_EQ(r.h.status, 0);

  //The Filter CIC2, then Sample Peak: the filter is kept behind it, the next record is peak words; settings_seq moves
  memset(p, 0, 4); p[0] = 2;
  r = req(PC_CMD_SET_DECIM, p, 4);  T_EQ(r.h.status, 0);
  r = status(); seq = pc_get_u32(r.p + 32);
  memset(p, 0, 4); p[0] = 4;
  r = req(PC_CMD_SET_DECIM, p, 4);
  T_EQ(r.h.status, 0); T_EQ(r.len, 36); T_EQ(mock.decim_setting, 0x42);
  T_EQ(r.p[0], 4); T_EQ(r.p[1], 0); T_EQ(r.p[2], 0x81); T_EQ(r.p[3], 0xC0); T_EQ(pc_get_u32(r.p + 4), 20);
  T_EQ(pc_get_u64(r.p + 8), 1); T_EQ(pc_get_u32(r.p + 16), 19); T_EQ(pc_get_u32(r.p + 20), 10000000);
  T_EQ(r.p[24], 0xFF); T_EQ(r.p[30], PC_DECIM_WHY_NONE); T_EQ(r.p[31], 0);
  T_EQ(pc_get_u16(r.p + 32) & PC_FEAT_W_PEAK, PC_FEAT_W_PEAK);
  r = status(); T_TRUE(pc_get_u32(r.p + 32) != seq);
  r = req(PC_CMD_GET_TRIGGER, 0, 0);
  T_EQ(pc_get_u16(r.p + 20), 1000); T_EQ(pc_get_u16(r.p + 22), 2000);                 //words = samples

  //Refusals: the FIR with peak (nothing changes), filter 5, averaging with peak (E_STATE 7; segments fit), a longer total
  memset(p, 0, 4); p[0] = 4; p[1] = 0x08;
  r = req(PC_CMD_SET_DECIM, p, 4);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 1); T_EQ(mock.decim_setting, 0x42);
  memset(p, 0, 4); p[0] = 5;
  r = req(PC_CMD_SET_DECIM, p, 4);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);
  memset(p, 0, 16); p[0] = 2; pc_put_u16(p + 4, 1); pc_put_u16(p + 6, 4);
  r = req(PC_CMD_SET_SEQ, p, 16);   T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), 7);
  memset(p, 0, 16); p[0] = 1; p[2] = 12; pc_put_u16(p + 4, 2);
  r = req(PC_CMD_SET_SEQ, p, 16);   T_EQ(r.h.status, 0); T_EQ(r.p[16], 0); T_EQ(r.p[17], 1);
  memset(p, 0, 16);
  r = req(PC_CMD_SET_SEQ, p, 16);   T_EQ(r.h.status, 0);
  set_trigger(0x20, 0, 0, 0, 0, 0, 9000, 0, 0, &r);
  T_EQ(r.h.status, PC_E_BAD_ARG);

  //An averaging setting made before Sample Peak no longer fits: GET_SEQ 16 = 9, ARM E_STATE 3
  memset(p, 0, 4); p[0] = 2;
  r = req(PC_CMD_SET_DECIM, p, 4);  T_EQ(r.h.status, 0); T_EQ(r.p[0], 2); T_EQ(mock.decim_setting, 2);
  memset(p, 0, 16); p[0] = 2; pc_put_u16(p + 4, 1); pc_put_u16(p + 6, 4);
  r = req(PC_CMD_SET_SEQ, p, 16);   T_EQ(r.h.status, 0);
  memset(p, 0, 4); p[0] = 4;
  r = req(PC_CMD_SET_DECIM, p, 4);  T_EQ(r.h.status, 0);
  r = req(PC_CMD_GET_SEQ, 0, 0);    T_EQ(r.p[16], PC_SEQ_FIT_PEAK);
  r = req(PC_CMD_ARM, 0, 0);        T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), 3);
  memset(p, 0, 16);
  r = req(PC_CMD_SET_SEQ, p, 16);   T_EQ(r.h.status, 0);

  //Host ARM: 16-bit geometry (words = samples), the configuration to the HAL. Two rail bytes planted in the ring before
  //the readout at DONE: the overload rule flags CH1
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0);
  T_EQ(mock.arm_pre, 1000); T_EQ(mock.arm_total, 2000); T_EQ(mock.decim_cur.peak, 1); T_EQ(mock.decim_cur.k, 1);
  start = (100 + 8192 - 1000) % 8192;
  mock.ring[0][(start + 5) % 8192] = 0;
  mock.ring[1][(start + 9) % 8192] = 255;
  r = wait_done(100);
  T_EQ(r.p[1], PC_ACQ_DONE); T_EQ(mock.trace16_n[0], 2000);
  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(r.len, PC_CAPTURE_INFO_LEN); T_EQ(r.p[68], 0x81); T_EQ(r.p[69], 0xC0); T_EQ(pc_get_u16(r.p + 70), 0);
  T_EQ(pc_get_u32(r.p + 72), 20); T_EQ(r.p[76], 0); T_EQ(r.p[79], 0x03); T_EQ(r.p[9] & 0x0C, 0x04);
  T_EQ(pc_get_u16(r.p + 12), start); T_EQ(pc_get_u32(r.p + 28), 1000); T_EQ(pc_get_u32(r.p + 32), 2000);
  r = req(PC_CMD_GET_DECIM, 0, 0);
  T_EQ(r.p[24], 0x81); T_EQ(r.p[25], 0xC0); T_EQ(r.p[26], 0x81); T_EQ(r.p[27], 0xC0);
  r = status();
  T_EQ(r.p[2] & 0xC0, 0x40);                                                            //CH1 overload of the readout

  //READ_RAW layout 3: CH1 minima then maxima; layout 2 refused for a peak record; both cores needed; all four lanes
  memset(p, 0, 16); p[0] = 0x03; p[1] = 1; p[2] = 3; pc_put_u32(p + 8, 4);
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, 0); T_EQ(r.len, 16 + 8); T_EQ(r.p[13], 3); T_EQ(pc_get_u16(r.p + 4), start);
  for(k=0;k<4;k++)
  {
    T_EQ(r.p[16 + k], mock.ring[0][(start + k) % 8192]);
    T_EQ(r.p[20 + k], mock.ring[1][(start + k) % 8192]);
  }
  p[2] = 2;
  r = req(PC_CMD_READ_RAW, p, 16);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);
  p[2] = 3; p[0] = 0x01;
  r = req(PC_CMD_READ_RAW, p, 16);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);
  p[0] = 0x0F; pc_put_u32(p + 8, 2);
  r = req(PC_CMD_READ_RAW, p, 16);
  T_EQ(r.h.status, 0); T_EQ(r.len, 16 + 8);
  T_EQ(r.p[16], mock.ring[0][start]); T_EQ(r.p[18], mock.ring[1][start]);
  T_EQ(r.p[20], mock.ring[2][start]); T_EQ(r.p[22], mock.ring[3][start]);
  p[2] = 0; pc_put_u32(p + 8, 4);
  r = req(PC_CMD_READ_RAW, p, 16);  T_EQ(r.h.status, 0); T_EQ(r.len, 16 + 16);

  //READ_TRACE: the corrected midpoint (the mock's 1.00o5 compensations 2 / -1: gain 1, offset + 0.5 code), header 30 /
  //31 the mode and shift bytes, the meta overload bits; WIDE gives the pairs (min low, max high)
  memset(p, 0, 12); p[0] = 0x01; pc_put_u32(p + 4, 0); pc_put_u32(p + 8, 100);
  r = req(PC_CMD_READ_TRACE, p, 12);
  T_EQ(r.h.status, 0); T_EQ(r.len, 32 + 16 + 100); T_EQ(r.p[30], 0x81); T_EQ(r.p[31], 0xC0);
  T_EQ(r.p[48 + 3], pc_peak_mid(mock.ring[0][start + 3], mock.ring[1][start + 3], 65536, 32768));
  T_EQ(r.p[48 + 5], pc_peak_mid(0, mock.ring[1][start + 5], 65536, 32768));
  T_EQ(r.p[48 + 9], pc_peak_mid(mock.ring[0][start + 9], 255, 65536, 32768));
  T_EQ(r.p[32 + 3] & 0x06, 0x06);
  p[1] = 0x04;
  r = req(PC_CMD_READ_TRACE, p, 12);
  T_EQ(r.h.status, 0); T_EQ(r.len, 32 + 16 + 200);
  T_EQ(pc_get_u16(r.p + 48 + 2 * 9), mock.ring[0][start + 9] | (255 << 8));
  T_EQ(pc_get_u16(r.p + 48 + 2 * 5), mock.ring[1][start + 5] << 8);

  //Sample Normal again: the kept filter (CIC2) is the next record; until then layout 3 still reads the peak record
  memset(p, 0, 4); p[0] = 2;
  r = req(PC_CMD_SET_DECIM, p, 4);
  T_EQ(r.h.status, 0); T_EQ(r.p[0], 2); T_EQ(r.p[2], 0x82); T_EQ(r.p[3], 1); T_EQ(mock.decim_setting, 2);
  memset(p, 0, 16); p[0] = 0x03; p[1] = 1; p[2] = 3; pc_put_u32(p + 8, 4);
  r = req(PC_CMD_READ_RAW, p, 16);  T_EQ(r.h.status, 0);
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(mock.decim_cur.peak, 0); T_EQ(mock.decim_cur.k, 2);
  r = wait_done(100);
  r = req(PC_CMD_READ_RAW, p, 16);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);
  p[2] = 2;
  r = req(PC_CMD_READ_RAW, p, 16);  T_EQ(r.h.status, 0);
  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(r.p[68], 0x82); T_EQ(r.p[69], 1); T_EQ(r.p[79], 0x01);

  //Peak at 200 MSa/s: the setting stays Peak, the record is legacy (why 2), byte 79 = 0
  memset(p, 0, 4); p[0] = 4;
  r = req(PC_CMD_SET_DECIM, p, 4);  T_EQ(r.h.status, 0);
  memset(p, 0, 8); p[0] = 1; pc_put_u32(p + 4, 0);
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  T_EQ(r.h.status, 0);
  r = req(PC_CMD_GET_DECIM, 0, 0);
  T_EQ(r.p[0], 4); T_EQ(r.p[2], 0); T_EQ(r.p[3], 0); T_EQ(r.p[30], PC_DECIM_WHY_FULLRATE);
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(mock.decim_cur.peak, 0); T_EQ(mock.decim_cur.k, 0); T_EQ(mock.arm_total, 1000);
  r = wait_done(100);
  r = req(PC_CMD_GET_CAPTURE_INFO, 0, 0);
  T_EQ(r.p[68], 0); T_EQ(r.p[69], 0); T_EQ(r.p[79], 0);
  memset(p, 0, 16); p[0] = 0x03; p[1] = 1; p[2] = 3; pc_put_u32(p + 8, 4);
  r = req(PC_CMD_READ_RAW, p, 16);  T_EQ(r.h.status, PC_E_BAD_ARG);
  memset(p, 0, 8); p[0] = 1; pc_put_u32(p + 4, 19);
  r = req(PC_CMD_SET_TIMEBASE, p, 8);

  //Off
  memset(p, 0, 4);
  r = req(PC_CMD_SET_DECIM, p, 4);
  T_EQ(r.h.status, 0); T_EQ(mock.decim_setting, 0); T_EQ(r.p[0], 0);
}

//----------------------------------------------------------------------------------------------------------------------------------
//C7 counter (fw-c7, protocol 1.26 row 66): GET_COUNTER 0x0213 (cap COUNTER, features bit 10): the 24-byte body from
//the HAL's held result, byte-exact with the mcp's host vector, the NEW bit per GET_COUNTER, VALID from E / current, the
//source bits, a configuration (what = 1) handed to the HAL and echoed, the refusals with their details and no write,
//the answer inside a modal screen (memory only), E_UNSUPPORTED on a mismatched bitstream

static resp_t get_counter(uint8_t what, uint8_t gate, uint8_t src, uint8_t lvl, uint8_t hys)
{
  uint8_t p[8] = { what, gate, src, lvl, hys, 0, 0, 0 };

  return req(PC_CMD_GET_COUNTER, p, 8);
}

static void test_counter(void)
{
  resp_t   r;
  uint8_t  want[24], q[8];
  uint16_t seq;
  uint32_t sseq;

  setup(PC_FW_FPGA_VERSION);

  r = req(PC_CMD_GET_INFO, 0, 0);
  T_EQ(pc_get_u32(r.p + 20) & PC_CAP_COUNTER, PC_CAP_COUNTER);
  r = status();
  T_EQ(pc_get_u16(r.p + 44) & PC_FEAT_W_COUNTER, PC_FEAT_W_COUNTER);
  sseq = pc_get_u32(r.p + 32);

  //No result yet (boot): 24 bytes, no flags, the boot configuration, freq 0; an empty request reads too
  r = req(PC_CMD_GET_COUNTER, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_COUNTER_LEN);
  T_EQ(r.p[0], 0); T_EQ(r.p[1], 0); T_EQ(r.p[2], 2); T_EQ(r.p[3], 0); T_EQ(pc_get_u32(r.p + 4), 0);
  T_EQ(r.p[16], 255); T_EQ(r.p[17], 0); T_EQ(r.p[18], 128); T_EQ(r.p[19], 6); T_EQ(pc_get_u32(r.p + 20), 0);
  r = get_counter(0, 9, 9, 9, 9);                                              //what 0: the other fields are ignored
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_COUNTER_LEN); T_EQ(r.p[0], 0); T_EQ(mock.cnt_configs, 0);

  //The mcp's host vector (host_resp_get_counter): seq 17, CH1, gate 2, E 1000, T 2e7, W 4e6, min 112, max 147, 128 / 6,
  //10 kHz: NEW | VALID and the exact bytes
  mock.cnt.held = 1; mock.cnt.current = 1; mock.cnt.has_period = 1; mock.cnt.seq = 17; mock.cnt.res_src = 0;
  mock.cnt.res_gate = 2; mock.cnt.e = 1000; mock.cnt.t = 20000000; mock.cnt.w = 4000000; mock.cnt.min = 112; mock.cnt.max = 147;
  r = get_counter(0, 0, 0, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_COUNTER_LEN);
  T_EQ(unhex("03110200e8030000002d310100093d007093800680969800", want, 24), 24);
  T_MEM(r.p, want, 24);
  //Read again: the same result is not NEW
  r = get_counter(0, 0, 0, 0, 0);
  T_EQ(r.p[0], 0x02); T_EQ(pc_get_u32(r.p + 20), 10000000);
  //A new gate: NEW again; CH2 and EXT results set their bits
  mock.cnt.seq = 18; mock.cnt.res_src = 1;
  r = get_counter(0, 0, 0, 0, 0);
  T_EQ(r.p[0], 0x0B); T_EQ(r.p[1], 18);
  mock.cnt.seq = 19; mock.cnt.res_src = 2; mock.cnt.min = 255; mock.cnt.max = 0;
  r = get_counter(0, 0, 0, 0, 0);
  T_EQ(r.p[0], 0x07); T_EQ(r.p[16], 255); T_EQ(r.p[17], 0);
  //Not current (the gate off or the result stale), or no period: VALID clear and freq_mHz 0, the raw counts still given
  mock.cnt.res_src = 0; mock.cnt.current = 0;
  r = get_counter(0, 0, 0, 0, 0);
  T_EQ(r.p[0], 0x00); T_EQ(pc_get_u32(r.p + 4), 1000); T_EQ(pc_get_u32(r.p + 20), 0);
  mock.cnt.current = 1; mock.cnt.has_period = 0; mock.cnt.e = 0; mock.cnt.t = 0; mock.cnt.w = 0;
  r = get_counter(0, 0, 0, 0, 0);
  T_EQ(r.p[0], 0x00); T_EQ(pc_get_u32(r.p + 20), 0);
  //fw-ctrauto: a misfit result (auto thresholds being retuned, or no signal) is not VALID either
  mock.cnt.has_period = 1; mock.cnt.e = 1000; mock.cnt.t = 20000000; mock.cnt.w = 4000000; mock.cnt.misfit = 1;
  r = get_counter(0, 0, 0, 0, 0);
  T_EQ(r.p[0], 0x00); T_EQ(pc_get_u32(r.p + 4), 1000); T_EQ(pc_get_u32(r.p + 20), 0);
  mock.cnt.misfit = 0;
  //fw-gated, fw-031: a result counted on the gated encodes (Filter Off at a divided rate): flags bit 4, VALID inside the
  //limits (fpga_counter.h), E / T / W kept and no frequency outside them
  mock.cnt.gated = 1; mock.cnt.seq = 21;
  r = get_counter(0, 0, 0, 0, 0);
  T_EQ(r.p[0], 0x13); T_EQ(pc_get_u32(r.p + 4), 1000); T_EQ(pc_get_u32(r.p + 20), 10000000);
  mock.cnt.coarse = 1;
  r = get_counter(0, 0, 0, 0, 0);
  T_EQ(r.p[0], 0x10); T_EQ(pc_get_u32(r.p + 4), 1000); T_EQ(pc_get_u32(r.p + 20), 0);
  mock.cnt.gated = 0; mock.cnt.coarse = 0;
  r = get_counter(0, 0, 0, 0, 0);
  T_EQ(r.p[0], 0x02);
  //freq_mHz: round half up, saturating above 4294967.295 Hz (1 MHz, 30 MHz, 100 MHz)
  mock.cnt.has_period = 1; mock.cnt.e = 100000; mock.cnt.t = 20000000; mock.cnt.w = 10000000; mock.cnt.seq = 20;
  r = get_counter(0, 0, 0, 0, 0);
  T_EQ(pc_get_u32(r.p + 20), 1000000000);
  mock.cnt.e = 3000000; mock.cnt.t = 20000000;
  r = get_counter(0, 0, 0, 0, 0);
  T_EQ(pc_get_u32(r.p + 20), 0xFFFFFFFF);
  mock.cnt.e = 3; mock.cnt.t = 10;                                             //60 MHz: saturated too
  r = get_counter(0, 0, 0, 0, 0);
  T_EQ(pc_get_u32(r.p + 20), 0xFFFFFFFF);
  mock.cnt.e = 1; mock.cnt.t = 199999999;                                      //1.000000005 Hz -> 1000 mHz
  r = get_counter(0, 0, 0, 0, 0);
  T_EQ(pc_get_u32(r.p + 20), 1000);
  mock.cnt.e = 7; mock.cnt.t = 60000000;                                       //23.3333... Hz -> 23333 mHz
  r = get_counter(0, 0, 0, 0, 0);
  T_EQ(pc_get_u32(r.p + 20), 23333);
  mock.cnt.e = 7; mock.cnt.t = 20000000;                                       //70 Hz exactly
  r = get_counter(0, 0, 0, 0, 0);
  T_EQ(pc_get_u32(r.p + 20), 70000);

  //Configuration: what 1 = the mcp's host_req_get_counter_config (gate 3, CH2, level 140, hysteresis 6): handed to the
  //HAL, echoed; settings_seq does not move (not a capture setting)
  r = get_counter(1, 3, 2, 140, 6);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_COUNTER_LEN);
  T_EQ(mock.cnt_configs, 1); T_EQ(mock.cnt_cfg[0], 3); T_EQ(mock.cnt_cfg[1], 2); T_EQ(mock.cnt_cfg[2], 140); T_EQ(mock.cnt_cfg[3], 6);
  T_EQ(r.p[2], 3); T_EQ(r.p[3], 2); T_EQ(r.p[18], 140); T_EQ(r.p[19], 6);
  //Level 0 = auto again, any hysteresis: accepted; the level in effect stays until a gate retunes it
  r = get_counter(1, 2, 0, 0, 6);
  T_EQ(r.h.status, 0); T_EQ(mock.cnt_configs, 2); T_EQ(mock.cnt_cfg[2], 0); T_EQ(r.p[2], 2); T_EQ(r.p[3], 0);
  T_EQ(r.p[18], 140);
  r = get_counter(1, 0, 3, 0, 0);                                              //gate off on EXT, both auto
  T_EQ(r.h.status, 0); T_EQ(mock.cnt_configs, 3); T_EQ(r.p[2], 0); T_EQ(r.p[3], 3); T_EQ(mock.cnt_cfg[3], 0);
  T_EQ(r.p[19], 6);
  r = status();
  T_EQ(pc_get_u32(r.p + 32), sseq);

  //Refusals: E_BAD_ARG with the field's byte offset as detail, nothing handed to the HAL
  r = get_counter(2, 0, 0, 0, 0);     T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);
  r = get_counter(0xFF, 0, 0, 0, 0);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);
  r = get_counter(1, 4, 0, 0, 0);     T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 1);
  r = get_counter(1, 2, 4, 0, 0);     T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);
  r = get_counter(1, 2, 0, 100, 101); T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);
  q[0] = 1;
  r = req(PC_CMD_GET_COUNTER, q, 1);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);
  T_EQ(mock.cnt_configs, 3);

  //Inside a modal screen: answered there (memory only), nothing closes
  mock.ui_modal = 2;
  mock.ui_cancels = 0;
  ui_run_modal(PC_MODAL_MS + 5);
  mock_clear_resps();
  seq = next_seq++;
  push_frame(PC_CMD_GET_COUNTER, seq, 0, 0);
  ui_run_modal(5);
  T_EQ(mock.ui_modal, 2); T_EQ(mock.ui_cancels, 0);
  T_TRUE(find_resp(seq, &r)); T_EQ(r.h.status, 0); T_EQ(r.len, PC_COUNTER_LEN);
  mock.ui_modal = 0;

  //A mismatched bitstream: the basic set only
  setup(0x153B);
  r = get_counter(0, 0, 0, 0, 0);
  T_EQ(r.h.status, PC_E_UNSUPPORTED); T_EQ(pc_get_u16(r.p), PC_UNSUP_FPGA_MISMATCH);
}

//----------------------------------------------------------------------------------------------------------------------------------
//D4 logger (fw-d4, protocol 1.27 row 67): LOG_START / LOG_READ / LOG_STOP against the mock's log (mock_hal.c mock_log)

static resp_t log_start(uint8_t ch, uint8_t fmt, uint32_t div, uint32_t dur_ms)
{
  uint8_t p[16];

  memset(p, 0, sizeof(p));
  p[0] = ch; p[1] = fmt;
  pc_put_u32(p + 4, div);
  pc_put_u32(p + 8, dur_ms);
  return req(PC_CMD_LOG_START, p, 16);
}

static resp_t log_read(uint32_t max)
{
  uint8_t p[8];

  memset(p, 0, sizeof(p));
  pc_put_u32(p, max);
  return req(PC_CMD_LOG_READ, p, 8);
}

static void test_logger(void)
{
  static const uint8_t ch_req[12] = { 0, PC_CH_ENABLE, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
  resp_t   r;
  uint32_t i, bad;

  setup(PC_FW_FPGA_VERSION);

  r = req(PC_CMD_GET_INFO, 0, 0);
  T_EQ(pc_get_u32(r.p + 20) & PC_CAP_LOGGER, PC_CAP_LOGGER);
  T_EQ(r.p[1], 42);
  r = status();
  T_EQ(pc_get_u16(r.p + 44) & PC_FEAT_W_LOGGER, PC_FEAT_W_LOGGER);

  //Nothing logged yet
  r = log_read(1024);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), 0);
  r = req(PC_CMD_LOG_STOP, 0, 0);                                     //idle: the summary, nothing stopped
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_LOG_LEN); T_EQ(r.p[0], 0); T_EQ(mock_log.stops, 0);

  //Refusals, nothing started: channels, format, divider, the filter per format, the rate tiers
  mock.decim_setting = 0;
  r = log_start(0, 0, 399, 0);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);
  r = log_start(4, 0, 399, 0);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);
  r = log_start(1, 4, 399, 0);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);
  r = log_start(1, 0, 0x100000, 0); T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);
  r = log_start(1, 1, 399, 0);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);   //filter off
  r = log_start(1, 3, 799, 0);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);   //no peak
  r = log_start(1, 0, 398, 0);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 1);   //501 kS/s
  r = log_start(3, 0, 798, 0);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 1);   //2 ch at 250.3 kS/s
  r = log_start(1, 0, 0, 0);    T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 1);   //200 MS/s
  mock.decim_setting = PC_DECIM_CIC2;
  r = log_start(1, 0, 399, 0);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);   //filter on
  r = log_start(1, 3, 799, 0);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);
  r = log_start(1, 2, 0, 0);    T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);   //divider 0: legacy
  r = log_start(1, 1, 396, 0);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 1);   //N 398
  r = log_start(1, 2, 796, 0);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 1);   //16-bit at 250.6 kS/s
  r = log_start(3, 1, 796, 0);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 1);   //2 ch 8-bit
  r = log_start(3, 2, 1596, 0); T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 1);   //2 ch 16-bit at 125.3 kS/s
  mock.decim_setting = PC_DECIM_CIC2 | PC_DECIM_SET_PEAK;
  r = log_start(1, 3, 796, 0);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 1);   //peak at 250.6 kS/s
  r = log_start(1, 1, 799, 0);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);   //peak, not a filter
  T_EQ(mock_log.starts, 0);
  T_EQ(status().p[1], PC_ACQ_IDLE);

  //Outside the Scope view, in the long time base
  mock.decim_setting = 0;
  {
    extern uint8_t mock_display_mode;

    mock_display_mode = 5;
    r = log_start(1, 0, 399, 0); T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_STATE_LOG_VIEW);
    mock_display_mode = 1;
    r = log_start(1, 0, 399, 0); T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_STATE_LOG_VIEW);
    mock_display_mode = 0;
  }
  T_EQ(mock_log.starts, 0);

  //The FPGA never became ready
  mock_log.start_rc = -1;
  r = log_start(1, 0, 399, 0); T_EQ(r.h.status, PC_E_FPGA); T_EQ(pc_get_u16(r.p), 0);
  T_EQ(status().p[1], PC_ACQ_IDLE);
  mock_log.start_rc = 0;

  //Start: 1 ch legacy 500 kS/s for 100 ms = 25,000 words of 2 samples; the UI's RUN stops; the 48-byte LOG. fw-roll: the
  //UI rolls (long time base): the log takes precedence as over the UI's conversions
  mock.ui_run = 1;
  mock.long_mode = 1;
  r = log_start(1, 0, 399, 100);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_LOG_LEN);
  T_EQ(r.p[0], 1); T_EQ(r.p[1], 1); T_EQ(r.p[2], 0); T_EQ(r.p[3], 0);
  T_EQ(pc_get_u32(r.p + 4), 399); T_EQ(pc_get_u32(r.p + 8), 100); T_EQ(pc_get_u32(r.p + 12), 400);
  T_EQ(pc_get_u32(r.p + 16), 0); T_EQ(pc_get_u32(r.p + 24), 0); T_EQ(pc_get_u32(r.p + 32), 0);
  T_EQ(pc_get_u32(r.p + 36), PC_LOG_RING_BYTES); T_EQ(pc_get_u32(r.p + 44), 0);
  T_EQ(mock_log.limit, 25000); T_EQ(mock_log.divider, 399); T_EQ(mock_log.dc.k, 0);
  {
    uint8_t want[48];                                                 //vector resp_log_start_1_27

    T_EQ(unhex("010100008f01000064000000900100000000000000000000000000000000000000000000000080000000000000000000",
               want, 48), 48);
    T_MEM(r.p, want, 48);
  }
  T_EQ(mock.ui_run, 0);
  mock.long_mode = 0;
  r = status();
  T_EQ(r.p[1], PC_ACQ_LOGGING);

  //While logging: LOG_START and every acquisition command E_STATE 9; the read-only sets answer
  r = log_start(1, 0, 399, 0);           T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_STATE_LOGGING);
  r = req(PC_CMD_SET_CHANNEL, ch_req, 12); T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_STATE_LOGGING);
  r = req(PC_CMD_ARM, 0, 0);             T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_STATE_LOGGING);
  r = req(PC_CMD_SD_INFO, 0, 0);         T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), PC_STATE_LOGGING);
  r = req(PC_CMD_GET_HEALTH, 0, 0);      T_EQ(r.h.status, 0);
  r = req(PC_CMD_GET_CHANNEL, 0, 0);     T_EQ(r.h.status, 0);
  r = req(PC_CMD_GET_LINK_STATS, 0, 0);  T_EQ(r.h.status, 0);
  r = req(PC_CMD_PING, 0, 0);            T_EQ(r.h.status, 0);
  T_EQ(mock_log.starts, 2);                                    //the FPGA refusal and this one

  //LOG_READ: max_bytes 1..65536
  r = log_read(0);      T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);
  r = log_read(65537);  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);

  //Nothing yet: 16 bytes, seq 0, RUNNING
  r = log_read(65536);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_LOG_HDR);
  T_EQ(pc_get_u32(r.p), 0); T_EQ(pc_get_u32(r.p + 4), 0); T_EQ(pc_get_u32(r.p + 8), 0); T_EQ(r.p[12], PC_LOG_CF_RUNNING);
  T_EQ(r.p[13], 0); T_EQ(pc_get_u16(r.p + 14), 0);

  //100 words: whole words only (2 bytes each), the counter of the first word, the bytes as fed
  mock_log_feed(100, 0, 0);
  r = log_read(3);
  T_EQ(r.len, PC_LOG_HDR + 2); T_EQ(pc_get_u32(r.p), 1); T_EQ(pc_get_u32(r.p + 4), 0); T_EQ(pc_get_u32(r.p + 8), 2);
  r = log_read(65536);
  T_EQ(r.len, PC_LOG_HDR + 198); T_EQ(pc_get_u32(r.p), 2); T_EQ(pc_get_u32(r.p + 4), 1); T_EQ(pc_get_u32(r.p + 8), 198);
  T_EQ(r.p[12], PC_LOG_CF_RUNNING);
  for(i=0, bad=0;i<99;i++)
    bad += (r.p[16 + 2 * i] != (uint8_t)((1 + i) * 7)) + (r.p[17 + 2 * i] != (uint8_t)((1 + i) * 7 + 1));
  T_EQ(bad, 0);
  r = log_read(65536);
  T_EQ(pc_get_u32(r.p), 2); T_EQ(pc_get_u32(r.p + 8), 0);                //an empty read keeps the sequence

  //A lap: 50 words lost, then 10: GAP on the chunk, the counter jumps; a gap of the full ring adds HOST
  mock_log_feed(10, 50, 0);
  mock_log_feed(5, 5, PC_LOG_CF_HOST);
  r = log_read(65536);
  T_EQ(pc_get_u32(r.p + 4), 150); T_EQ(pc_get_u32(r.p + 8), 20); T_EQ(r.p[12], PC_LOG_CF_RUNNING | PC_LOG_CF_GAP);
  {
    uint8_t want[36];                                                 //vector resp_log_read_1_27_gap

    T_EQ(unhex("030000009600000014000000030000001a1b212228292f3036373d3e44454b4c5253595a", want, 36), 36);
    T_EQ(r.len, 36); T_MEM(r.p, want, 36);
  }
  r = log_read(65536);
  T_EQ(pc_get_u32(r.p + 4), 165); T_EQ(pc_get_u32(r.p + 8), 10);
  T_EQ(r.p[12], PC_LOG_CF_RUNNING | PC_LOG_CF_GAP | PC_LOG_CF_HOST);
  T_EQ(pc_get_u32(r.p), 4);

  //LOG_STOP: state 3, acq_state back to idle, the unread bytes still readable; ENDED with the last of them
  mock_log_feed(30, 0, 0);
  mock.now += 250;
  r = req(PC_CMD_LOG_STOP, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.len, PC_LOG_LEN);
  T_EQ(r.p[0], FPGA_LOG_STOPPED); T_EQ(r.p[3], FPGA_LOG_FL_LAP); T_EQ(pc_get_u32(r.p + 32), 2);
  T_EQ(pc_get_u32(r.p + 16), 290); T_EQ(pc_get_u32(r.p + 24), 230); T_TRUE(pc_get_u32(r.p + 40) >= 250);
  T_EQ(mock_log.stop_state, FPGA_LOG_STOPPED);
  T_EQ(status().p[1], PC_ACQ_IDLE);
  r = log_read(40);
  T_EQ(pc_get_u32(r.p + 8), 40); T_EQ(r.p[12], 0);
  r = log_read(40);
  T_EQ(pc_get_u32(r.p + 8), 20); T_EQ(r.p[12], PC_LOG_CF_ENDED); T_EQ(pc_get_u32(r.p + 4), 190);
  r = log_read(40);
  T_EQ(pc_get_u32(r.p + 8), 0); T_EQ(r.p[12], PC_LOG_CF_ENDED);
  r = req(PC_CMD_SET_CHANNEL, ch_req, 12);
  T_EQ(r.h.status, 0);
  r = req(PC_CMD_LOG_STOP, 0, 0);                                     //again: no second stop
  T_EQ(r.p[0], FPGA_LOG_STOPPED); T_EQ(mock_log.stops, 1);

  //The duration ends it (the drain): acq_state follows at the next poll, ENDED once read
  mock.decim_setting = PC_DECIM_CIC2;
  r = log_start(3, 2, 1599, 10);                                      //2 ch 16-bit 125 kS/s, 10 ms = 1250 words
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p + 12), 1600); T_EQ(mock_log.limit, 1250); T_EQ(mock_log.dc.k, 2);
  mock_log_feed(1250, 0, 0);
  mock_log.state = FPGA_LOG_ENDED;
  r = status();
  T_EQ(r.p[1], PC_ACQ_IDLE);
  r = log_read(65536);
  T_EQ(pc_get_u32(r.p + 8), 5000); T_EQ(r.p[12], PC_LOG_CF_ENDED); T_EQ(r.p[13], 2);

  //The host goes away: no LOG_READ for 10 s, or DTR drops: stopped with state 4 at the next MAIN poll
  mock.decim_setting = 0;
  r = log_start(2, 0, 799, 0);
  T_EQ(r.h.status, 0);
  mock.now += PC_LOG_HOST_MS - 10;
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock_log.state, FPGA_LOG_RUNNING);
  mock.now += 10;
  pc_poll(&S, PC_CTX_ISR);                                            //only MAIN stops it
  T_EQ(mock_log.state, FPGA_LOG_RUNNING);
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock_log.state, FPGA_LOG_ERROR); T_EQ(mock_log.stop_state, FPGA_LOG_ERROR);
  T_EQ(status().p[1], PC_ACQ_IDLE);
  r = log_start(2, 0, 799, 0);
  T_EQ(r.h.status, 0);
  mock.link_events = PC_LINK_DTR_DOWN;
  pc_poll(&S, PC_CTX_MAIN);
  T_EQ(mock_log.state, FPGA_LOG_ERROR);
  T_EQ(status().p[1], PC_ACQ_IDLE);
  r = req(PC_CMD_LOG_STOP, 0, 0);
  T_EQ(r.p[0], FPGA_LOG_ERROR);
}

//fw-relay (bench soak 2026-10-22: the relays clicked on every cycle with the Frequency response view left open by a
//device sweep): a host capture + RUN restore cycle with unchanged settings writes no relay and starts no Bode sweep;
//ARM and SET_ACQ_STATE RUN close the view first; a range change writes the relay once
static void test_relay_cycle(void)
{
  uint8_t run[4] = { 1, 0, 0, 0 }, p[16];
  resp_t  r;
  int     i;

  setup(PC_FW_FPGA_VERSION);
  r = req(PC_CMD_SET_CHANNEL, "\0\x06\0\x03\0", 5);                 //CH1 range 3, DC: the boot state, written once
  T_EQ(r.h.status, 0);
  r = req(PC_CMD_SET_CHANNEL, "\1\x06\0\x04\0", 5);
  T_EQ(r.h.status, 0);
  T_EQ(mock.relay_writes, 4);

  //The view open (a device sweep left it), the UI in RUN when it opened
  mock.bode_saved_run = 1; mock.bode_leaves = 0; mock.bode_sweeps = 0;
  mock.ui_run = 0;
  mock.relay_writes = 0;

  for(i=0;i<3;i++)
  {
    mock.bode_view = 1;
    r = req(PC_CMD_ARM, 0, 0);
    T_EQ(r.h.status, 0); T_EQ(r.p[1], PC_ACQ_ARMED);
    T_EQ(mock.bode_view, 0); T_EQ(mock.ui_run, 0);
    mock.polls_to_done = 3;
    r = wait_done(1000);
    T_EQ(r.p[1], PC_ACQ_DONE);
    memset(p, 0, 16); p[0] = 0x0F; p[1] = 1; pc_put_u32(p + 8, 512);
    r = req(PC_CMD_READ_RAW, p, 16);
    T_EQ(r.h.status, 0);
    r = req(PC_CMD_SET_ACQ_STATE, run, 4);
    T_EQ(r.h.status, 0); T_EQ(mock.ui_run, 1);
    r = status();
    T_EQ(r.h.status, 0);

    //The soak's order the other way round: RUN with the view open again closes it too
    mock.bode_view = 1;
    r = req(PC_CMD_SET_ACQ_STATE, run, 4);
    T_EQ(r.h.status, 0); T_EQ(mock.bode_view, 0); T_EQ(mock.ui_run, 1);
  }

  T_EQ(mock.bode_leaves, 6); T_EQ(mock.bode_sweeps, 0);
  T_EQ(mock.relay_writes, 0);

  //STOP and the reads leave the view open (STOP stops the view's sweep)
  mock.bode_view = 1;
  run[0] = 0;
  r = req(PC_CMD_SET_ACQ_STATE, run, 4);
  T_EQ(r.h.status, 0); T_EQ(mock.bode_view, 1);
  r = req(PC_CMD_GET_CHANNEL, "\0", 1);
  T_EQ(r.h.status, 0); T_EQ(mock.bode_view, 1);

  //A setting for the scope's acquisition closes it first (F_SCOPE): the request applies to the settings given back
  r = req(PC_CMD_SET_TIMEBASE, p, 8);
  T_EQ(mock.bode_view, 0); T_EQ(mock.bode_leaves, 7);

  //Same range again: nothing; another range: one write
  r = req(PC_CMD_SET_CHANNEL, "\0\x02\0\x03", 4);
  T_EQ(r.h.status, 0); T_EQ(mock.relay_writes, 0);
  r = req(PC_CMD_SET_CHANNEL, "\0\x02\0\x02", 4);
  T_EQ(r.h.status, 0); T_EQ(mock.relay_writes, 1);
}

//1.35 (canfd-p4, cap CANFD_EYE): EYE_* on the real eye_core.c behind the mock's state
static void test_eye_cmds(void)
{
  extern uint8_t mock_display_mode;
  uint8_t  b[EYE_CFG_LEN], q[8];
  resp_t   r;
  eye_cfg  c;

  setup(PC_FW_FPGA_VERSION);
  mock_display_mode = 0;

  //GET_CFG: the defaults, the accepted mask; answered inside a menu (F_MODAL)
  r = req(PC_CMD_EYE_GET_CFG, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.len, EYE_CFG_LEN);
  T_EQ(pc_get_u32(r.p), EYE_M_ALL); T_EQ(pc_get_u32(r.p + 4), 0);
  T_EQ(pc_get_u32(r.p + 8), 500000); T_EQ(pc_get_u16(r.p + 20), 700);
  r = req_ctx(PC_CMD_EYE_GET_CFG, 0, 0, PC_CTX_MODAL);
  T_EQ(r.h.status, 0);
  memcpy(b, r.p, EYE_CFG_LEN);

  //SET_CFG errors: length, mask, effects, a field of the merged result; nothing applied
  r = req(PC_CMD_EYE_SET_CFG, b, 63);
  T_EQ(r.h.status, PC_E_BAD_LEN);
  pc_put_u32(b, 0x2000);
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);
  pc_put_u32(b, EYE_M_PERSIST); pc_put_u32(b + 4, 1);
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);
  pc_put_u32(b + 4, 0);
  pc_put_u32(b, EYE_M_LEVELS); pc_put_u16(b + 26, 400);              //band_hi below band_lo
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 26);
  T_EQ(mock_eye_sets, 0);

  //Data phase at 5 Mb/s: map and counters cleared
  pc_put_u16(b + 26, 900);
  pc_put_u32(b, EYE_M_RATES | EYE_M_PHASE); pc_put_u32(b + 12, 5000000); b[16] = 1;
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p + 4), EYE_E_MAP_CLEARED | EYE_E_COUNTS_CLEARED);
  T_EQ(pc_get_u32(r.p + 12), 5000000); T_EQ(r.p[16], 1); T_EQ(mock_eye_sets, 1);
  pc_hal_eye_cfg_get(&c);
  T_EQ(c.data_bps, 5000000); T_EQ(c.phase, 1);

  //CTRL: start shows the view (display_mode 6 in GET_STATUS and GET_VIEW), pause, exit; bad action
  memset(q, 0, sizeof(q));
  q[0] = 5;
  r = req(PC_CMD_EYE_CTRL, q, 4);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);
  q[0] = EYE_A_START;
  r = req(PC_CMD_EYE_CTRL, q, 4);
  T_EQ(r.h.status, 0); T_EQ(r.len, EYE_RESULT_LEN); T_EQ(r.p[0], EYE_ST_RUNNING); T_EQ(r.p[2], 1);
  T_EQ(pc_get_u16(r.p + 84), EYE_W); T_EQ(pc_get_u16(r.p + 86), EYE_H);
  r = req(PC_CMD_GET_STATUS, 0, 0);
  T_EQ(r.p[43], 6);
  r = req(PC_CMD_GET_VIEW, 0, 0);
  T_EQ(r.p[8], 6);
  q[0] = EYE_A_PAUSE;
  r = req(PC_CMD_EYE_CTRL, q, 4);
  T_EQ(r.p[0], EYE_ST_PAUSED);
  r = req_ctx(PC_CMD_EYE_GET_RESULT, 0, 0, PC_CTX_MODAL);
  T_EQ(r.h.status, 0); T_EQ(r.p[0], EYE_ST_PAUSED);

  //A folded record shows in READ_MAP (header, rows from first_row, at most 91 per request) and the column statistics
  mock_eye()->map[5 * EYE_W + 7] = 9;
  mock_eye()->map_max = 9;
  mock_eye()->cols[3].min_hi = 1234;
  mock_eye()->cols[3].total  = 77;
  memset(q, 0, sizeof(q));
  pc_put_u16(q + 2, 5); pc_put_u16(q + 4, 0);
  r = req(PC_CMD_EYE_READ_MAP, q, 8);
  T_EQ(r.h.status, 0); T_EQ(r.len, 16 + 91 * EYE_W * 2);
  T_EQ(pc_get_u16(r.p), EYE_W); T_EQ(pc_get_u16(r.p + 2), EYE_H); T_EQ(pc_get_u16(r.p + 4), 5);
  T_EQ(pc_get_u16(r.p + 6), 91); T_EQ(pc_get_u32(r.p + 8), 9); T_EQ(pc_get_u16(r.p + 16 + 14), 9);
  pc_put_u16(q + 2, 150); pc_put_u16(q + 4, 91);
  r = req_ctx(PC_CMD_EYE_READ_MAP, q, 8, PC_CTX_MODAL);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u16(r.p + 6), 50); T_EQ(r.len, 16 + 50 * EYE_W * 2);
  pc_put_u16(q + 2, 200);
  r = req(PC_CMD_EYE_READ_MAP, q, 8);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);
  q[0] = 3;
  r = req(PC_CMD_EYE_READ_MAP, q, 8);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);
  q[0] = 1;
  r = req(PC_CMD_EYE_READ_MAP, q, 8);
  T_EQ(r.h.status, 0); T_EQ(r.len, 16 + EYE_UI_COLS * 12); T_EQ(pc_get_u16(r.p + 6), EYE_UI_COLS);
  T_EQ(pc_get_u16(r.p + 16 + 36), 1234); T_EQ(pc_get_u32(r.p + 16 + 36 + 8), 77);
  T_EQ(pc_get_u16(r.p + 16 + 2), 0x8000);                             //max_lo none = -32768
  r = req(PC_CMD_EYE_READ_MAP, q, 7);
  T_EQ(r.h.status, PC_E_BAD_LEN);

  //1.42, what 2: the worst capture's raw record (none kept: an empty answer; then 6 samples)
  {
    uint32_t i;

    memset(q, 0, sizeof(q));
    q[0] = 2;
    r = req(PC_CMD_EYE_READ_MAP, q, 8);
    T_EQ(r.h.status, 0); T_EQ(r.len, 16); T_EQ(pc_get_u16(r.p), 0); T_EQ(pc_get_u16(r.p + 6), 0); T_EQ(pc_get_u32(r.p + 8), 0);
    mock_eye()->wr_valid = 1; mock_eye()->wr_n = 6; mock_eye()->wr_ps = 5000; mock_eye()->wr_capture = 77; mock_eye()->wr_hits = 4;
    for(i = 0; i < 6; i++)
    {
      mock_eye()->wr_ch[0][i] = (uint8_t)(10 + i);
      mock_eye()->wr_ch[1][i] = (uint8_t)(200 + i);
    }
    r = req(PC_CMD_EYE_READ_MAP, q, 8);
    T_EQ(r.h.status, 0); T_EQ(r.len, 16 + 12); T_EQ(pc_get_u16(r.p), 6); T_EQ(pc_get_u16(r.p + 4), 0); T_EQ(pc_get_u16(r.p + 6), 6);
    T_EQ(pc_get_u32(r.p + 8), 5000); T_EQ(pc_get_u32(r.p + 12), 77);
    T_EQ(r.p[16], 10); T_EQ(r.p[21], 15); T_EQ(r.p[22], 200); T_EQ(r.p[27], 205);
    pc_put_u16(q + 2, 4); pc_put_u16(q + 4, 9);                                    //from sample 4, as many as there are (2)
    r = req(PC_CMD_EYE_READ_MAP, q, 8);
    T_EQ(r.h.status, 0); T_EQ(r.len, 16 + 4); T_EQ(pc_get_u16(r.p), 6); T_EQ(pc_get_u16(r.p + 4), 4); T_EQ(pc_get_u16(r.p + 6), 2);
    T_EQ(r.p[16], 14); T_EQ(r.p[17], 15); T_EQ(r.p[18], 204); T_EQ(r.p[19], 205);
    pc_put_u16(q + 2, 60000);                                                      //past the end: empty
    r = req(PC_CMD_EYE_READ_MAP, q, 8);
    T_EQ(r.h.status, 0); T_EQ(r.len, 16); T_EQ(pc_get_u16(r.p + 6), 0);
    mock_eye()->wr_valid = 0; mock_eye()->wr_n = 0;
  }

  //Reset clears map and statistics, keeps the state; SET_VIEW MODE leaves the view
  memset(q, 0, sizeof(q));
  q[0] = EYE_A_RESET;
  r = req(PC_CMD_EYE_CTRL, q, 4);
  T_EQ(r.p[0], EYE_ST_PAUSED); T_EQ(pc_get_u32(r.p + 88), 0); T_EQ(mock_eye()->cols[3].total, 0);
  q[0] = EYE_A_START;
  r = req(PC_CMD_EYE_CTRL, q, 4);
  T_EQ(r.p[0], EYE_ST_RUNNING);
  {
    uint8_t v[PC_VIEW_LEN];

    memset(v, 0, sizeof(v));
    pc_put_u32(v, PC_VIEW_M_MODE);
    r = req(PC_CMD_SET_VIEW, v, PC_VIEW_LEN);
    T_EQ(r.h.status, 0); T_EQ(r.p[8], 0);
  }
  r = req(PC_CMD_EYE_GET_RESULT, 0, 0);
  T_EQ(r.p[0], EYE_ST_OFF);

  //Start from roll with a host single pending: E_STATE 0, nothing changed
  q[0] = EYE_A_EXIT;
  r = req(PC_CMD_EYE_CTRL, q, 4);
  T_EQ(r.p[0], EYE_ST_OFF);
  mock.polls_to_trigger = 100; mock.polls_to_done = 200;      //the single stays pending through the refusal
  r = req(PC_CMD_ARM, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(S.acq_state, PC_ACQ_ARMED);
  mock.long_mode = 1;
  q[0] = EYE_A_START;
  r = req(PC_CMD_EYE_CTRL, q, 4);
  T_EQ(r.h.status, PC_E_STATE); T_EQ(pc_get_u16(r.p), 0); T_EQ(mock.long_mode, 1);
  T_EQ(mock_eye()->state, EYE_ST_OFF);
  r = req(PC_CMD_STOP, 0, 0);
  T_EQ(r.h.status, 0);
  r = req(PC_CMD_EYE_CTRL, q, 4);
  T_EQ(r.h.status, 0); T_EQ(r.p[0], EYE_ST_RUNNING); T_EQ(mock.long_mode, 0);
}


//canfd-render auto setup: a start from off applies the acquisition preset (filter off, 16382 samples, pretrigger 1500,
//Auto trigger on the probe's channel and dominant edge, 500 ns/div at 200 MS/s, RUN) and CFG byte 63 shows PRESET |
//MEASURING; a resume does not; flags bit 1 (Auto setup off) leaves the settings and byte 63 = 0
//canfd-render auto setup P3 on the wire: byte 63 bit 7 (RATE_FAIL) read, never taken from a request; a data rate that
//differs from the one in force is set by hand (rate_hand: not on the wire) and takes the failure back; the same rate
//sent again does neither; the defaults clear both
//1.38 (fw 0.4.13, row 81): EYE_GET_QUALITY / EYE_SET_QUALITY: the body, the overlay, one criterion by hand, Defaults, every error path
static void test_eye_quality_cmds(void)
{
  extern uint8_t mock_display_mode;
  uint8_t  b[16];
  resp_t   r;

  setup(PC_FW_FPGA_VERSION);
  mock_display_mode = 0;
  T_EQ(PC_CMD_EYE_GET_QUALITY, 0x0605);
  T_EQ(PC_CMD_EYE_SET_QUALITY, 0x0606);

  //GET: nothing folded yet; answered inside a menu (F_MODAL); extra request bytes are ignored
  r = req(PC_CMD_EYE_GET_QUALITY, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.len, EYE_QUALITY_LEN);
  T_EQ(r.p[0], EYE_Q_NONE); T_EQ(r.p[2], 0xFF); T_EQ(r.p[3], 0); T_EQ(r.p[4], 0); T_EQ(r.p[5], 0);
  T_EQ(pc_get_u16(r.p + 44), 20); T_EQ(pc_get_u16(r.p + 52), 0);                   //margin good / warn: the table
  T_EQ(pc_get_u16(r.p + 46), 800); T_EQ(pc_get_u16(r.p + 54), 600);                //width
  r = req_ctx(PC_CMD_EYE_GET_QUALITY, 0, 0, PC_CTX_MODAL);
  T_EQ(r.h.status, 0); T_EQ(r.len, EYE_QUALITY_LEN);
  T_EQ(EYE_QUALITY_LEN, 664);                                                     //1.42: bytes 160..663 the line levels, the hints, the event log (1.41: 128..159 the recessive bit width)
  T_EQ(r.p[128], EYE_RW_ST_COLLECT); T_EQ(r.p[129], EYE_RW_R_FEW); T_EQ(r.p[130], EYE_RW_T_NONE); T_EQ(r.p[131], 0);
  T_EQ(pc_get_u32(r.p + 132), 0); T_EQ(pc_get_u32(r.p + 148), 2000000);           //no pulses; the UI of the shown 500 kb/s in ps
  T_EQ(pc_get_u16(r.p + 152), 0); T_EQ(pc_get_u16(r.p + 154), 0); T_EQ(pc_get_u32(r.p + 156), 0);
  r = req(PC_CMD_EYE_GET_QUALITY, b, 4);
  T_EQ(r.h.status, 0);

  //SET: length
  memset(b, 0, sizeof(b));
  r = req(PC_CMD_EYE_SET_QUALITY, b, 15);
  T_EQ(r.h.status, PC_E_BAD_LEN);
  r = req(PC_CMD_EYE_SET_QUALITY, b, 17);
  T_EQ(r.h.status, PC_E_BAD_LEN);
  r = req(PC_CMD_EYE_SET_QUALITY, 0, 0);
  T_EQ(r.h.status, PC_E_BAD_LEN);

  //The overlay on and off; the answer is the GET body
  b[0] = EYE_QS_OVERLAY; b[1] = 1;
  r = req(PC_CMD_EYE_SET_QUALITY, b, EYE_QSET_LEN);
  T_EQ(r.h.status, 0); T_EQ(r.len, EYE_QUALITY_LEN); T_EQ(r.p[4], 1);
  T_EQ(mock_eye()->q_overlay, 1);
  r = req(PC_CMD_EYE_GET_QUALITY, 0, 0);
  T_EQ(r.p[4], 1);
  b[1] = 2;                                                                         //1.42: page 2 (Install check)
  r = req(PC_CMD_EYE_SET_QUALITY, b, EYE_QSET_LEN);
  T_EQ(r.h.status, 0); T_EQ(r.p[4], 2); T_EQ(mock_eye()->q_overlay, 2);
  b[1] = 0;
  r = req(PC_CMD_EYE_SET_QUALITY, b, EYE_QSET_LEN);
  T_EQ(r.h.status, 0); T_EQ(r.p[4], 0);

  //A criterion by hand: the table changes, the hand bit is set, nothing else
  memset(b, 0, sizeof(b));
  b[0] = EYE_QS_CRITERION; b[2] = EYE_QM_WIDTH; pc_put_u16(b + 4, 900); pc_put_u16(b + 6, 700);
  r = req(PC_CMD_EYE_SET_QUALITY, b, EYE_QSET_LEN);
  T_EQ(r.h.status, 0); T_EQ(r.p[5], 1u << EYE_QM_WIDTH);
  T_EQ(pc_get_u16(r.p + 46), 900); T_EQ(pc_get_u16(r.p + 54), 700);
  T_EQ(pc_get_u16(r.p + 44), 20);                                                   //the margin's stays
  T_EQ(r.p[4], 0);                                                                  //the overlay unchanged (not in the mask)

  b[2] = EYE_QM_TIE; pc_put_u16(b + 4, 150); pc_put_u16(b + 6, 300);                //TIE: lower is better
  r = req(PC_CMD_EYE_SET_QUALITY, b, EYE_QSET_LEN);
  T_EQ(r.h.status, 0); T_EQ(r.p[5], (1u << EYE_QM_WIDTH) | (1u << EYE_QM_TIE));
  T_EQ(pc_get_u16(r.p + 50), 150); T_EQ(pc_get_u16(r.p + 58), 300);

  //Errors, nothing applied: unknown mask bit (detail 0), overlay value (1), metric (2), good (4), warn (6)
  memset(b, 0, sizeof(b));
  b[0] = 0x10;
  r = req(PC_CMD_EYE_SET_QUALITY, b, EYE_QSET_LEN);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 0);
  b[0] = EYE_QS_OVERLAY; b[1] = 3;
  r = req(PC_CMD_EYE_SET_QUALITY, b, EYE_QSET_LEN);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 1);
  b[0] = EYE_QS_CRITERION; b[1] = 0; b[2] = 4; pc_put_u16(b + 4, 20); pc_put_u16(b + 6, 0);
  r = req(PC_CMD_EYE_SET_QUALITY, b, EYE_QSET_LEN);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 2);
  b[2] = EYE_QM_WIDTH; pc_put_u16(b + 4, 1001); pc_put_u16(b + 6, 600);
  r = req(PC_CMD_EYE_SET_QUALITY, b, EYE_QSET_LEN);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);
  pc_put_u16(b + 4, 800); pc_put_u16(b + 6, 0xFFFF);                                //-1
  r = req(PC_CMD_EYE_SET_QUALITY, b, EYE_QSET_LEN);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 6);
  pc_put_u16(b + 4, 500); pc_put_u16(b + 6, 600);                                   //good below warn
  r = req(PC_CMD_EYE_SET_QUALITY, b, EYE_QSET_LEN);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);
  b[2] = EYE_QM_TIE; pc_put_u16(b + 4, 350); pc_put_u16(b + 6, 200);               //TIE good above warn
  r = req(PC_CMD_EYE_SET_QUALITY, b, EYE_QSET_LEN);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 4);

  //A bad value in the same request stops the overlay change too (nothing applied)
  b[0] = EYE_QS_OVERLAY | EYE_QS_CRITERION; b[1] = 1; b[2] = EYE_QM_WIDTH; pc_put_u16(b + 4, 500); pc_put_u16(b + 6, 600);
  r = req(PC_CMD_EYE_SET_QUALITY, b, EYE_QSET_LEN);
  T_EQ(r.h.status, PC_E_BAD_ARG);
  r = req(PC_CMD_EYE_GET_QUALITY, 0, 0);
  T_EQ(r.p[4], 0);
  T_EQ(pc_get_u16(r.p + 46), 900);                                                  //the earlier hand criterion still stands

  //Everything in one request: the overlay on, Defaults first, then one criterion (applied in that order)
  b[0] = EYE_QS_ALL; b[1] = 1; b[2] = EYE_QM_HEIGHT; pc_put_u16(b + 4, 800); pc_put_u16(b + 6, 400);
  r = req(PC_CMD_EYE_SET_QUALITY, b, EYE_QSET_LEN);
  T_EQ(r.h.status, 0); T_EQ(r.p[4], 1); T_EQ(r.p[5], 1u << EYE_QM_HEIGHT);
  T_EQ(pc_get_u16(r.p + 46), 800);                                                  //width back to the table
  T_EQ(pc_get_u16(r.p + 48), 800); T_EQ(pc_get_u16(r.p + 56), 400);

  //Defaults alone: all marks gone, the overlay stays as it is
  memset(b, 0, sizeof(b));
  b[0] = EYE_QS_DEFAULTS;
  r = req(PC_CMD_EYE_SET_QUALITY, b, EYE_QSET_LEN);
  T_EQ(r.h.status, 0); T_EQ(r.p[5], 0); T_EQ(r.p[4], 1);
  T_EQ(pc_get_u16(r.p + 48), 700);

  //An empty mask changes nothing and answers the body
  b[0] = 0;
  r = req(PC_CMD_EYE_SET_QUALITY, b, EYE_QSET_LEN);
  T_EQ(r.h.status, 0); T_EQ(r.p[4], 1);

  //The overlay is not part of the settings: nothing saved when it toggles (the CFG body's bytes do not change)
  r = req(PC_CMD_EYE_GET_CFG, 0, 0);
  T_EQ(r.len, EYE_CFG_LEN);

  //1.39 (fw 0.4.14): the ACK edge filter. The GET body's bytes 116..127: gate, filter, ack_edges, ack_hits. Nothing folded yet: COLLECTING
  //(few waveforms), the filter on (the default), nothing left out
  //(the EYE_QS_ALL request above carried byte 3 = 0: the filter is off here; the default is on, see test_eye)
  T_EQ(mock_eye()->ack_filter, 0);
  memset(b, 0, sizeof(b));
  b[0] = EYE_QS_FILTER; b[3] = 1;
  r = req(PC_CMD_EYE_SET_QUALITY, b, EYE_QSET_LEN);
  T_EQ(r.h.status, 0);
  r = req(PC_CMD_EYE_GET_QUALITY, 0, 0);
  T_EQ(r.h.status, 0);
  T_EQ(r.p[116], EYE_QG_FEW); T_EQ(r.p[117], 1); T_EQ(pc_get_u32(r.p + 120), 0); T_EQ(pc_get_u32(r.p + 124), 0);
  T_EQ(EYE_QS_ALL, 0x0F);

  //The filter off: mask bit 3 with byte 3 = 0; it clears the map and the counters (seq moves), answers the body, the criteria stay
  mock_eye()->ack_edges = 7;
  mock_eye()->ack_hits  = 3;
  memset(b, 0, sizeof(b));
  b[0] = EYE_QS_FILTER; b[3] = 0;
  r = req(PC_CMD_EYE_SET_QUALITY, b, EYE_QSET_LEN);
  T_EQ(r.h.status, 0); T_EQ(r.p[117], 0); T_EQ(mock_eye()->ack_filter, 0);
  T_EQ(pc_get_u32(r.p + 120), 0); T_EQ(pc_get_u32(r.p + 124), 0);                 //the counters started again
  T_EQ(pc_get_u16(r.p + 48), 700);                                                  //(the height criterion of the tests above stays by hand off)
  //The same value again changes nothing (no clearing)
  mock_eye()->ack_edges = 5;
  r = req(PC_CMD_EYE_SET_QUALITY, b, EYE_QSET_LEN);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p + 120), 5);
  //On again; the filter byte is not looked at without the mask bit
  b[3] = 1;
  r = req(PC_CMD_EYE_SET_QUALITY, b, EYE_QSET_LEN);
  T_EQ(r.h.status, 0); T_EQ(r.p[117], 1); T_EQ(pc_get_u32(r.p + 120), 0);
  b[0] = 0; b[3] = 7;
  r = req(PC_CMD_EYE_SET_QUALITY, b, EYE_QSET_LEN);
  T_EQ(r.h.status, 0); T_EQ(r.p[117], 1);
  //Errors: the filter value (detail 3), nothing applied
  b[0] = EYE_QS_OVERLAY | EYE_QS_FILTER; b[1] = 0; b[3] = 2;
  r = req(PC_CMD_EYE_SET_QUALITY, b, EYE_QSET_LEN);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 3);
  T_EQ(mock_eye()->ack_filter, 1);
  T_EQ(mock_eye()->q_overlay, 1);                                                   //the overlay of the earlier request stands
}

static void test_eye_auto_rate(void)
{
  uint8_t  b[EYE_CFG_LEN];
  resp_t   r;
  eye_cfg  c;
  uint8_t  lv = EYE_AUTO_PRESET | EYE_AUTO_LEVELS | EYE_AUTO_TRIGGER;

  setup(PC_FW_FPGA_VERSION);
  r = req(PC_CMD_EYE_GET_CFG, 0, 0);
  memcpy(b, r.p, EYE_CFG_LEN);
  pc_hal_eye_cfg_get(&c);
  T_EQ(c.rate_hand, 0);
  c.auto_status = lv | EYE_AUTO_RATE_FAIL;
  pc_hal_eye_cfg_set(&c, 0);
  r = req(PC_CMD_EYE_GET_CFG, 0, 0);
  T_EQ(r.p[63], 0xA5);

  //A request's byte 63 is ignored (also bit 7); a mask without RATES leaves the failure and rate_hand alone
  pc_put_u32(b, EYE_M_PERSIST); pc_put_u32(b + 4, 0); b[63] = 0;
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, 0); T_EQ(r.p[63], 0xA5);
  pc_hal_eye_cfg_get(&c);
  T_EQ(c.rate_hand, 0);

  //The same rates again (the nominal rate steps, the data rate stays): not by hand, the failure stays
  pc_put_u32(b, EYE_M_RATES); pc_put_u32(b + 8, 250000);
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, 0); T_EQ(r.p[63], 0xA5);
  pc_hal_eye_cfg_get(&c);
  T_EQ(c.rate_hand, 0); T_EQ(c.nominal_bps, 250000);

  //A different data rate: by hand, the failure goes (and is not what a request says)
  pc_put_u32(b + 12, 8000000); b[63] = 0xFF;
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p + 12), 8000000); T_EQ(r.p[63], lv);
  pc_hal_eye_cfg_get(&c);
  T_EQ(c.rate_hand, 1);

  //While the rate is measured it ends the measuring (CANCELLED, the levels stay)
  c.auto_status = lv | EYE_AUTO_MEASURING;
  pc_hal_eye_cfg_set(&c, 0);
  pc_put_u32(b + 12, 4000000);
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, 0); T_EQ(r.p[63], lv | EYE_AUTO_CANCELLED);

  //Defaults clear rate_hand and the failure; the rates in force stay (canfd-render: the preset of the 4 Mb/s in use)
  pc_hal_eye_cfg_get(&c);
  c.auto_status = lv | EYE_AUTO_RATE_FAIL;
  pc_hal_eye_cfg_set(&c, 0);
  pc_put_u32(b, EYE_M_DEFAULTS);
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p + 12), 4000000); T_EQ(r.p[63], EYE_AUTO_PRESET | EYE_AUTO_TRIGGER);
  pc_hal_eye_cfg_get(&c);
  T_EQ(c.rate_hand, 0);

  //A start from off writes PRESET | MEASURING over any earlier failure (rate_hand stays: the data rate is still by hand)
  pc_put_u32(b, EYE_M_RATES); pc_put_u32(b + 8, 500000); pc_put_u32(b + 12, 5000000);
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  pc_hal_eye_cfg_get(&c);
  c.auto_status = lv | EYE_AUTO_RATE_FAIL;
  pc_hal_eye_cfg_set(&c, 0);
  {
    uint8_t q[4] = { EYE_A_EXIT, 0, 0, 0 };

    req(PC_CMD_EYE_CTRL, q, 4);
    q[0] = EYE_A_START;
    r = req(PC_CMD_EYE_CTRL, q, 4);
    T_EQ(r.p[0], EYE_ST_RUNNING);
    q[0] = EYE_A_EXIT;
    req(PC_CMD_EYE_CTRL, q, 4);
  }
  pc_hal_eye_cfg_get(&c);
  T_EQ(c.auto_status, EYE_AUTO_PRESET | EYE_AUTO_MEASURING); T_EQ(c.rate_hand, 1); T_EQ(c.data_bps, 5000000);

  //canfd-render rate presets over the wire: a rate change moves the sample points, tolerance and mask with it; a setting by
  //hand stays; Defaults keep the rates and hand every setting back to its preset
  pc_put_u32(b, EYE_M_RATES); pc_put_u32(b + 8, 500000); pc_put_u32(b + 12, 2000000);
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  pc_put_u32(b, EYE_M_DEFAULTS | EYE_M_PROBE); b[17] = EYE_PROBE_DIFF;
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u16(r.p + 34), 750); T_EQ(pc_get_u16(r.p + 60), 1000);
  pc_put_u32(b, EYE_M_RATES); pc_put_u32(b + 12, 8000000);
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, 0);
  T_EQ(pc_get_u16(r.p + 32), 800); T_EQ(pc_get_u16(r.p + 34), 650); T_EQ(pc_get_u16(r.p + 60), 3000);
  T_EQ(pc_get_u16(r.p + 38), 100); T_EQ(pc_get_u16(r.p + 40), 30);
  pc_put_u32(b, EYE_M_SAMPLE_POINT); pc_put_u16(b + 34, 725);
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, 0);
  pc_put_u32(b, EYE_M_RATES); pc_put_u32(b + 12, 4000000);
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(pc_get_u16(r.p + 34), 725); T_EQ(pc_get_u16(r.p + 60), 1500); T_EQ(pc_get_u16(r.p + 38), 130);   //the hand-set point stays
  pc_put_u32(b, EYE_M_DEFAULTS);
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p + 12), 4000000); T_EQ(pc_get_u16(r.p + 34), 700);

  //fw 0.4.7: CFG byte 53 bits 2 / 3 (read only) report a mask centre / phase set by hand; Defaults clear them
  pc_put_u32(b, EYE_M_MASK); pc_put_u16(b + 42, 1000);
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, 0); T_EQ(r.p[53] & 0x0C, EYE_FLAG_MASK_HAND);
  pc_put_u32(b, EYE_M_PHASE); b[16] = EYE_PHASE_DATA;
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, 0); T_EQ(r.p[53] & 0x0C, EYE_FLAG_MASK_HAND | EYE_FLAG_PHASE_HAND);
  b[53] = 0;                                                                  //a request's bits 2 / 3 are ignored
  pc_put_u32(b, EYE_M_PERSIST);
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, 0); T_EQ(r.p[53] & 0x0C, EYE_FLAG_MASK_HAND | EYE_FLAG_PHASE_HAND);
  pc_put_u32(b, EYE_M_DEFAULTS);
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, 0); T_EQ(r.p[53] & 0x0C, 0); T_EQ(pc_get_u16(r.p + 42), 700);

  //fw 0.4.6: a start from off begins a new test (map and counters cleared); a resume from paused keeps them
  {
    uint8_t q[4] = { EYE_A_EXIT, 0, 0, 0 };

    req(PC_CMD_EYE_CTRL, q, 4);
    mock_eye()->wfm_tested = 7; mock_eye()->map[100] = 3;
    q[0] = EYE_A_START;
    r = req(PC_CMD_EYE_CTRL, q, 4);
    T_EQ(r.p[0], EYE_ST_RUNNING); T_EQ(mock_eye()->wfm_tested, 0); T_EQ(mock_eye()->map[100], 0);
    q[0] = EYE_A_PAUSE; req(PC_CMD_EYE_CTRL, q, 4);
    mock_eye()->wfm_tested = 5;
    q[0] = EYE_A_START; req(PC_CMD_EYE_CTRL, q, 4);
    T_EQ(mock_eye()->wfm_tested, 5);
    q[0] = EYE_A_EXIT; req(PC_CMD_EYE_CTRL, q, 4);
  }

  //Back to the defaults for the tests that follow
  pc_put_u32(b, EYE_M_RATES); pc_put_u32(b + 12, 2000000);
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  pc_put_u32(b, EYE_M_DEFAULTS | EYE_M_PROBE); b[17] = EYE_PROBE_DIFF;
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, 0);
  pc_hal_eye_cfg_get(&c);
  T_EQ(c.rate_hand, 0);
}

static void test_eye_auto_preset(void)
{
  extern uint8_t mock_display_mode;
  uint8_t  b[EYE_CFG_LEN], q[4];
  resp_t   r;

  setup(PC_FW_FPGA_VERSION);
  mock_display_mode = 0;
  memset(q, 0, sizeof(q));
  q[0] = EYE_A_EXIT;
  r = req(PC_CMD_EYE_CTRL, q, 4);
  T_EQ(r.p[0], EYE_ST_OFF);

  mock.trg.total = 3000; mock.trg.pretrigger = 100; mock.trg.ui_mode = 2; mock.trg.source = 1; mock.trg.edge = 1;
  mock.trg.level = 140;
  mock.tb.timeperdiv = 10;
  mock.decim_setting = 1;
  mock.ui_run = 0;
  q[0] = EYE_A_START;
  r = req(PC_CMD_EYE_CTRL, q, 4);
  T_EQ(r.h.status, 0); T_EQ(r.p[0], EYE_ST_RUNNING);
  T_EQ(mock.decim_setting, 0);
  T_EQ(mock.trg.total, EYE_PRESET_TOTAL); T_EQ(mock.trg.pretrigger, 3216);                      //fw 0.4.9: 8 bits of 500 kb/s + 16
  T_EQ(mock.trg.ui_mode, 0); T_EQ(mock.trg.source, 0); T_EQ(mock.trg.edge, 0);
  T_EQ(mock.trg.level, 140);                                         //the level waits for the measured bus levels
  T_EQ(mock.tb.timeperdiv, EYE_PRESET_TIMEBASE); T_EQ(mock.fpga_divider, 0);
  T_EQ(mock.ui_run, 1);
  r = req(PC_CMD_EYE_GET_CFG, 0, 0);
  T_EQ(r.p[63], EYE_AUTO_PRESET | EYE_AUTO_MEASURING); T_EQ(r.p[53], 0);
  memcpy(b, r.p, EYE_CFG_LEN);

  //A resume keeps what the user set meanwhile
  q[0] = EYE_A_PAUSE;
  req(PC_CMD_EYE_CTRL, q, 4);
  mock.trg.total = 3000; mock.tb.timeperdiv = 10;
  q[0] = EYE_A_START;
  r = req(PC_CMD_EYE_CTRL, q, 4);
  T_EQ(r.p[0], EYE_ST_RUNNING); T_EQ(mock.trg.total, 3000); T_EQ(mock.tb.timeperdiv, 10);

  //Auto setup off (flags bit 1 under PERSIST, no clearing): a start changes nothing, byte 63 = 0
  q[0] = EYE_A_EXIT;
  req(PC_CMD_EYE_CTRL, q, 4);
  pc_put_u32(b, EYE_M_PERSIST); pc_put_u32(b + 4, 0); b[53] = EYE_FLAG_AUTO_OFF; b[63] = 0x7F;
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p + 4), 0); T_EQ(r.p[53], EYE_FLAG_AUTO_OFF);
  T_EQ(r.p[63], EYE_AUTO_PRESET | EYE_AUTO_MEASURING);                //a request's byte 63 is ignored
  b[53] = 0x40;                                                       //bits 2, 3 and 4 are read only (fw 0.4.7, 0.4.11), bit 5 is the mask mode (0.4.16); 6, 7 are refused
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 53);
  mock.ui_run = 0;
  q[0] = EYE_A_START;
  r = req(PC_CMD_EYE_CTRL, q, 4);
  T_EQ(r.p[0], EYE_ST_RUNNING);
  T_EQ(mock.trg.total, 3000); T_EQ(mock.tb.timeperdiv, 10); T_EQ(mock.ui_run, 0);
  r = req(PC_CMD_EYE_GET_CFG, 0, 0);
  T_EQ(r.p[63], 0); T_EQ(r.p[53], EYE_FLAG_AUTO_OFF);

  //Probe CH2 (CANL): the trigger on CH2, falling (CANL falls into dominant); DEFAULTS turns auto setup back on
  q[0] = EYE_A_EXIT;
  req(PC_CMD_EYE_CTRL, q, 4);
  pc_put_u32(b, EYE_M_DEFAULTS | EYE_M_PROBE); b[17] = EYE_PROBE_CH2;
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, 0); T_EQ(r.p[53], 0); T_EQ(r.p[17], EYE_PROBE_CH2);
  q[0] = EYE_A_START;
  r = req(PC_CMD_EYE_CTRL, q, 4);
  T_EQ(mock.trg.source, 1); T_EQ(mock.trg.edge, 1); T_EQ(mock.trg.total, EYE_PRESET_TOTAL);
  r = req(PC_CMD_EYE_GET_CFG, 0, 0);
  T_EQ(r.p[63], EYE_AUTO_PRESET | EYE_AUTO_MEASURING);

  //Back to the differential defaults for the tests that follow
  q[0] = EYE_A_EXIT;
  req(PC_CMD_EYE_CTRL, q, 4);
  pc_put_u32(b, EYE_M_DEFAULTS | EYE_M_PROBE); b[17] = EYE_PROBE_DIFF;
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, 0);
}

//fw 0.4.20: Eye defaults (the touch setup page's button, the host's EYE_SET_CFG mask bit 12) on an open eye put it back into the
//auto-configured state: Auto setup measures again (status PRESET | MEASURING, the acquisition preset on a running eye, the trigger
//mode back to Auto), the levels, the data rate and the data phase are found again from the bus. Before, the settings went to
//the defaults (nominal phase, 700 mV) and nothing read the bus again: the 5 Mb/s data edges folded into a closed eye.
//The bus: 500 kb/s nominal, 5 Mb/s data, a dominant bit 2000 mV, 200 MS/s (the shape test_eye.c's rate_capture renders)
static uint32_t dr_lcg = 1;

static uint32_t dr_rnd(void)
{
  dr_lcg = dr_lcg * 1664525u + 1013904223u;
  return dr_lcg >> 16;
}

//One record: two frames (10 nominal, 240 data, 6 nominal bits) of 400 / 40 samples a bit, rise 6 samples, +-20 mV noise; the
//CH1 code is 128 + mV / 20, the eye's LUT is the inverse
static void dr_capture(uint32_t seed, double t0)
{
  static uint8_t ch1[16000], ch2[16000];
  static int16_t lut[256];
  static const int nb[2][3] = { { 10, 240, 6 }, { 10, 240, 6 } };
  int      fr, i, k;
  double   t_bit = 0;
  int      bit_end[600], bit_val[600], nbits = 0;
  uint32_t last = 0, run = 0;
  uint32_t n = 16000;

  dr_lcg = seed;

  //the bit list: idle 10 nominal bits (recessive), then per frame SOF, nominal, data, tail, idle
  for(fr = 0; fr < 2; fr++)
  {
    double dur;
    int    ph;

    t_bit += 400.0 * 10;
    bit_end[nbits] = (int)t_bit; bit_val[nbits++] = 0;
    t_bit += 400.0;
    bit_end[nbits] = (int)t_bit; bit_val[nbits++] = 1;                      //SOF, dominant
    last = 1; run = 1;

    for(ph = 0; ph < 3; ph++)
      for(k = 0; k < nb[fr][ph]; k++)
      {
        uint32_t bit = (dr_rnd() & 1);

        dur = (ph == 1) ? 40.0 : 400.0;
        if((bit == last) && (run == 5))
          bit ^= 1;
        run  = (bit == last) ? run + 1 : 1;
        last = bit;
        t_bit += dur;
        if(nbits < 600)
        {
          bit_end[nbits] = (int)t_bit; bit_val[nbits++] = (int)bit;
        }
      }
  }
  t_bit += 4000.0;
  bit_end[nbits] = (int)t_bit; bit_val[nbits++] = 0;

  for(i = 0; i < 256; i++)
    lut[i] = (int16_t)((i - 128) * 20);

  {
    int    kk = 0;
    double from = 0, to, edge_t = -1e9;
    int    prev = 0;

    for(i = 0; i < (int)n; i++)
    {
      double t = t0 + i, lvl;
      long   c;

      while((kk < nbits) && (t >= bit_end[kk]))
      {
        prev = bit_val[kk];
        kk++;

        if((kk < nbits) && (bit_val[kk] != prev))
        {
          edge_t = bit_end[kk - 1];
          from   = prev * 2000.0;
        }
      }

      to  = ((kk < nbits) ? bit_val[kk] : 0) * 2000.0;
      lvl = (t - edge_t < 6.0) ? from + (to - from) * (t - edge_t) / 6.0 : to;
      lvl += 20.0 * ((double)(int)(dr_rnd() & 1023) / 512.0 - 1.0);
      c = (long)(128.5 + lvl / 20.0);      //(lvl > -2500: positive, the cast rounds)
      ch1[i] = (uint8_t)((c < 1) ? 1 : (c > 254) ? 254 : c);
      ch2[i] = 128;
    }
  }

  eye_add_capture(mock_eye(), ch1, ch2, n, 5000, lut, lut);
}

//Captures until Auto setup is done (MEASURING cleared); returns the number added, max if it never ended
static uint32_t dr_until_done(uint32_t max, uint32_t seed)
{
  uint32_t k;

  for(k = 0; k < max; k++)
  {
    dr_capture(seed + k, (double)((k % 5) * 3300));

    if(!(mock_eye()->cfg.auto_status & EYE_AUTO_MEASURING))
      return k + 1;
  }

  return max;
}

static void test_eye_defaults_rearm(void)
{
  uint8_t  b[EYE_CFG_LEN], q[4] = { EYE_A_EXIT, 0, 0, 0 };
  resp_t   r;
  eye_cfg  c, req_c;
  uint32_t mask, effects;
  uint8_t  lv = EYE_AUTO_PRESET | EYE_AUTO_LEVELS | EYE_AUTO_TRIGGER;

  setup(PC_FW_FPGA_VERSION);
  req(PC_CMD_EYE_CTRL, q, 4);
  r = req(PC_CMD_EYE_GET_CFG, 0, 0);
  memcpy(b, r.p, EYE_CFG_LEN);
  pc_put_u32(b, EYE_M_DEFAULTS | EYE_M_PROBE); b[17] = EYE_PROBE_DIFF;
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, 0);

  //Defaults while the eye is OFF: nothing to re-arm (a start arms it)
  T_EQ(r.p[63] & EYE_AUTO_MEASURING, 0);

  //A start from off arms Auto setup; the bus (5 Mb/s data) is read: levels, the data rate, the data phase
  q[0] = EYE_A_START;
  r = req(PC_CMD_EYE_CTRL, q, 4);
  T_EQ(r.p[0], EYE_ST_RUNNING);
  T_TRUE(dr_until_done(300, 100) < 300);
  pc_hal_eye_cfg_get(&c);
  T_EQ(c.auto_status & lv, lv);
  T_EQ(c.data_bps, 5000000); T_EQ(c.phase, EYE_PHASE_DATA);
  T_TRUE((c.threshold_mv > 950) && (c.threshold_mv < 1050));

  //The user changes the trigger to Normal; Eye defaults on the touch setup page (ui_eye_defaults_req, pc_eye_cfg_apply,
  //pc_eye_defaults_rearm as eye_setup.c calls them): the settings are the defaults, Auto setup is armed again
  mock.trg.ui_mode = 2; mock.trg.total = 3000; mock.tb.timeperdiv = 10; mock.ui_run = 0;
  pc_hal_eye_cfg_get(&c);
  ui_eye_defaults_req(&c, &req_c, &mask);
  T_EQ(pc_eye_cfg_apply(mask, 0, &req_c, &effects), -1);
  pc_eye_defaults_rearm(&S, mask);
  pc_hal_eye_cfg_get(&c);
  T_EQ(c.phase, EYE_PHASE_NOMINAL); T_EQ(c.threshold_mv, 700); T_EQ(c.data_bps, 5000000);
  T_EQ(c.auto_status, EYE_AUTO_PRESET | EYE_AUTO_MEASURING);
  T_EQ(mock.trg.ui_mode, 0); T_EQ(mock.trg.total, EYE_PRESET_TOTAL); T_EQ(mock.tb.timeperdiv, EYE_PRESET_TIMEBASE);
  T_EQ(mock.ui_run, 1);
  r = req(PC_CMD_EYE_GET_CFG, 0, 0);
  T_EQ(r.p[63], EYE_AUTO_PRESET | EYE_AUTO_MEASURING);

  //The captures that follow: levels, trigger level, the rate on the bus, the data phase
  T_TRUE(dr_until_done(300, 900) < 300);
  pc_hal_eye_cfg_get(&c);
  T_EQ(c.auto_status & lv, lv); T_EQ(c.auto_status & EYE_AUTO_MEASURING, 0);
  T_EQ(c.data_bps, 5000000); T_EQ(c.phase, EYE_PHASE_DATA);
  T_TRUE((c.threshold_mv > 950) && (c.threshold_mv < 1050));
  T_TRUE((c.hysteresis_mv > 190) && (c.hysteresis_mv < 210));

  //The host's defaults (EYE_SET_CFG mask bit 12) on the running eye do the same
  r = req(PC_CMD_EYE_GET_CFG, 0, 0);
  memcpy(b, r.p, EYE_CFG_LEN);
  mock.trg.ui_mode = 2;
  pc_put_u32(b, EYE_M_DEFAULTS); pc_put_u32(b + 4, 0);
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, 0); T_EQ(r.p[63], EYE_AUTO_PRESET | EYE_AUTO_MEASURING); T_EQ(r.p[16], EYE_PHASE_NOMINAL);
  T_EQ(mock.trg.ui_mode, 0);
  T_TRUE(dr_until_done(300, 1700) < 300);
  pc_hal_eye_cfg_get(&c);
  T_EQ(c.auto_status & lv, lv); T_EQ(c.phase, EYE_PHASE_DATA);

  //Levels (or range, rates, phase) by hand in the same request win: nothing is armed, the measuring stays ended (CANCELLED)
  r = req(PC_CMD_EYE_GET_CFG, 0, 0);
  memcpy(b, r.p, EYE_CFG_LEN);
  pc_put_u32(b, EYE_M_DEFAULTS | EYE_M_LEVELS); pc_put_u32(b + 4, 0);
  pc_put_u16(b + 20, 800); pc_put_u16(b + 22, 150); pc_put_u16(b + 24, 600); pc_put_u16(b + 26, 1000);
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, 0); T_EQ(r.p[63] & EYE_AUTO_MEASURING, 0);
  pc_hal_eye_cfg_get(&c);
  T_EQ(c.threshold_mv, 800);

  //Auto setup stays as the user left it when the eye is paused: armed (the next captures measure) but the acquisition is not touched
  q[0] = EYE_A_PAUSE; req(PC_CMD_EYE_CTRL, q, 4);
  mock.trg.total = 3000; mock.trg.ui_mode = 2;
  pc_hal_eye_cfg_get(&c);
  ui_eye_defaults_req(&c, &req_c, &mask);
  T_EQ(pc_eye_cfg_apply(mask, 0, &req_c, &effects), -1);
  pc_eye_defaults_rearm(&S, mask);
  pc_hal_eye_cfg_get(&c);
  T_EQ(c.auto_status, EYE_AUTO_PRESET | EYE_AUTO_MEASURING);
  T_EQ(mock.trg.total, 3000); T_EQ(mock.trg.ui_mode, 2);

  //Auto setup off: the defaults turn it back on (flags bit 1 is a default 0), as before; with the flag kept (PERSIST in the same
  //request) the status stays 0
  q[0] = EYE_A_EXIT; req(PC_CMD_EYE_CTRL, q, 4);
  pc_hal_eye_cfg_get(&c);
  c.flags |= EYE_FLAG_AUTO_OFF;
  pc_hal_eye_cfg_set(&c, 0);
  q[0] = EYE_A_START; req(PC_CMD_EYE_CTRL, q, 4);
  r = req(PC_CMD_EYE_GET_CFG, 0, 0);
  memcpy(b, r.p, EYE_CFG_LEN);
  pc_put_u32(b, EYE_M_DEFAULTS | EYE_M_PERSIST); pc_put_u32(b + 4, 0);
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, 0); T_EQ(r.p[63], 0); T_EQ(r.p[53] & EYE_FLAG_AUTO_OFF, EYE_FLAG_AUTO_OFF);

  q[0] = EYE_A_EXIT; req(PC_CMD_EYE_CTRL, q, 4);
  pc_put_u32(b, EYE_M_DEFAULTS | EYE_M_PROBE); b[17] = EYE_PROBE_DIFF; b[53] = 0;
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, 0);
}

//canfd-ui: the touch controls and the host meet in one configuration and one state. A touch step is ui_eye_step's
//request through pc_eye_cfg_apply (what EYE_SET_CFG runs): GET_CFG shows it at once; the host's change is what the next
//touch step starts from (no copy on the touch side); a refused touch step writes nothing. Touch start / pause / exit
//are pc_hal_eye_ctrl (what EYE_CTRL runs): GET_RESULT and GET_STATUS / GET_VIEW follow them, and the host resumes a
//touch pause.
static void test_eye_touch_path(void)
{
  extern uint8_t mock_display_mode;
  uint8_t  b[EYE_CFG_LEN], q[4];
  resp_t   r;
  eye_cfg  cur, req_c;
  uint32_t mask, effects, sets;

  setup(PC_FW_FPGA_VERSION);
  mock_display_mode = 0;

  //Touch: Nominal rate + (500k -> 1M); the host reads it
  pc_hal_eye_cfg_get(&cur);
  T_EQ(ui_eye_step(&cur, UI_EYE_R_NOMINAL, 1, &req_c, &mask), 1);
  T_EQ(pc_eye_cfg_apply(mask, 0, &req_c, &effects), -1);
  T_EQ(effects, EYE_E_MAP_CLEARED | EYE_E_COUNTS_CLEARED);
  r = req(PC_CMD_EYE_GET_CFG, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(pc_get_u32(r.p + 8), 1000000); T_EQ(pc_get_u32(r.p + 12), 2000000);

  //Host: nominal 250k; the touch's next - starts from it (250k -> 125k)
  memcpy(b, r.p, EYE_CFG_LEN);
  pc_put_u32(b, EYE_M_RATES); pc_put_u32(b + 4, 0); pc_put_u32(b + 8, 250000);
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, 0);
  pc_hal_eye_cfg_get(&cur);
  T_EQ(ui_eye_step(&cur, UI_EYE_R_NOMINAL, -1, &req_c, &mask), 1);
  T_EQ(pc_eye_cfg_apply(mask, 0, &req_c, &effects), -1);
  r = req(PC_CMD_EYE_GET_CFG, 0, 0);
  T_EQ(pc_get_u32(r.p + 8), 125000);

  //Touch: Sample point + up to the refusal (the hexagon at 87.5 % would leave the bit): nothing written, GET_CFG unchanged
  pc_hal_eye_cfg_get(&cur);
  T_EQ(ui_eye_step(&cur, UI_EYE_R_SP, 1, &req_c, &mask), 1);
  T_EQ(pc_eye_cfg_apply(mask, 0, &req_c, &effects), -1);                     //82.5 %, counters cleared only
  T_EQ(effects, EYE_E_COUNTS_CLEARED);
  pc_hal_eye_cfg_get(&cur);
  T_EQ(ui_eye_step(&cur, UI_EYE_R_SP, 1, &req_c, &mask), 1);
  T_EQ(pc_eye_cfg_apply(mask, 0, &req_c, &effects), -1);                     //85.0 %
  pc_hal_eye_cfg_get(&cur);
  sets = mock_eye_sets;
  T_EQ(ui_eye_step(&cur, UI_EYE_R_SP, 1, &req_c, &mask), 1);
  T_EQ(pc_eye_cfg_apply(mask, 0, &req_c, &effects), 38);
  T_EQ(effects, 0); T_EQ(mock_eye_sets, sets);
  r = req(PC_CMD_EYE_GET_CFG, 0, 0);
  T_EQ(pc_get_u16(r.p + 32), 850);
  //The host's request with the same field is refused with the same detail
  memcpy(b, r.p, EYE_CFG_LEN);
  pc_put_u32(b, EYE_M_SAMPLE_POINT); pc_put_u32(b + 4, 0); pc_put_u16(b + 32, 875);
  r = req(PC_CMD_EYE_SET_CFG, b, EYE_CFG_LEN);
  T_EQ(r.h.status, PC_E_BAD_ARG); T_EQ(pc_get_u16(r.p), 38);

  //Touch Defaults: the host sees the defaults of the probe in use; the rates in force stay, their preset sets the sample point
  pc_hal_eye_cfg_get(&cur);
  ui_eye_defaults_req(&cur, &req_c, &mask);
  T_EQ(pc_eye_cfg_apply(mask, 0, &req_c, &effects), -1);
  r = req(PC_CMD_EYE_GET_CFG, 0, 0);
  T_EQ(pc_get_u32(r.p + 8), 125000); T_EQ(pc_get_u16(r.p + 32), 800);

  //Touch start from the spectrum in roll: the view shows, the spectrum and roll are left as the host's start leaves them
  mock_display_mode = 2;
  mock.long_mode = 1;
  pc_hal_eye_ctrl(EYE_A_START);
  T_EQ(mock_display_mode, 0); T_EQ(mock.long_mode, 0);
  r = req(PC_CMD_EYE_GET_RESULT, 0, 0);
  T_EQ(r.p[0], EYE_ST_RUNNING);
  r = req(PC_CMD_GET_VIEW, 0, 0);
  T_EQ(r.h.status, 0); T_EQ(r.p[8], 6);

  //Touch pause, host resume, touch Reset keeps the state, touch Exit leaves the view
  pc_hal_eye_ctrl(ui_eye_btn_action(UI_EYE_B_RUN, mock_eye()->state));
  r = req(PC_CMD_EYE_GET_RESULT, 0, 0);
  T_EQ(r.p[0], EYE_ST_PAUSED);
  memset(q, 0, sizeof(q));
  q[0] = EYE_A_START;
  r = req(PC_CMD_EYE_CTRL, q, 4);
  T_EQ(r.p[0], EYE_ST_RUNNING);
  T_STR(ui_eye_btn_label(UI_EYE_B_RUN, mock_eye()->state), "Pause");
  pc_hal_eye_ctrl(ui_eye_btn_action(UI_EYE_B_RESET, mock_eye()->state));
  r = req(PC_CMD_EYE_GET_RESULT, 0, 0);
  T_EQ(r.p[0], EYE_ST_RUNNING); T_EQ(pc_get_u32(r.p + 8), 0);
  pc_hal_eye_ctrl(ui_eye_btn_action(UI_EYE_B_EXIT, mock_eye()->state));
  r = req(PC_CMD_EYE_GET_RESULT, 0, 0);
  T_EQ(r.p[0], EYE_ST_OFF);
  r = req(PC_CMD_GET_VIEW, 0, 0);
  T_EQ(r.p[8], 0);

  //Host start, touch Exit through the button's action; a second Exit or a Pause with the view off does nothing
  q[0] = EYE_A_START;
  r = req(PC_CMD_EYE_CTRL, q, 4);
  T_EQ(r.p[0], EYE_ST_RUNNING);
  pc_hal_eye_ctrl(ui_eye_btn_action(UI_EYE_B_EXIT, mock_eye()->state));
  T_EQ(mock_eye()->state, EYE_ST_OFF);
  T_EQ(ui_eye_btn_action(UI_EYE_B_RUN, mock_eye()->state), EYE_A_STATUS);
  T_EQ(ui_eye_btn_action(UI_EYE_B_EXIT, mock_eye()->state), EYE_A_STATUS);
}

int main(int argc, char **argv)
{
  test_diag_wire();
  test_save_picture();
  test_info();
  test_relay_cycle();
  test_modal_yield();
  test_modal_read_only();
  test_main_screen_leave();
  test_shared_basics();
  test_ascii_ver();
  test_channel();
  test_timebase();
  test_timebase_adopt();
  test_auto_set();
  test_measures();
  test_view();
  test_display();
  test_cards();

  //1.34: with the vector file (make test passes it) the MCP side's host vectors are checked against this firmware
  if(argc > 1)
    test_display_vectors(argv[1]);
  else
    printf("test_session: no vector file given, 1.34 / 1.36 host vectors not checked\n");

  test_eye_cmds();
  test_eye_quality_cmds();
  test_eye_auto_preset();
  test_eye_defaults_rearm();
  test_eye_auto_rate();
  test_eye_touch_path();
  test_trigger();
  test_trigger2();
  test_capture_and_raw();
  test_auto_timeout_and_stop();
  test_trace();
  test_generator();
  test_cal_battery_pattern();
  test_busy_context();
  test_isr_context();
  test_transport_window();
  test_settings_seq();
  test_ui_capture();
  test_read_raw_hold();
  test_host_keep();
  test_indicator();
  test_sd();
  test_sd_window();
  test_ext_trigger();
  test_fast_path_no_fpga();
  test_dtr_up_keeps_request();
  test_event_log();
  test_fel_reset_stall();
  test_reboot();
  test_integration_caps();
  test_fft_bench();
  test_read_screen();
  test_cal_probe();
  test_fw_auto_timeout();
  test_spectrum();
  test_decim_math();
  test_decim_protocol();
  test_decim_fir_math();
  test_decim_fir_protocol();
  test_seq_segments();
  test_seq_average();
  test_enc_check();
  test_capture_stages();
  test_decim_held_divider();
  test_screen_raw_divider();
  test_peak_math();
  test_peak_protocol();
  test_bode();
  test_counter();
  test_logger();                                       //D4 logger
  mock_clear_resps();
  return t_report("test_session");
}
