//----------------------------------------------------------------------------------------------------------------------------------
// mock_hal.c - host implementation of pc_hal.h: a small model of the scope, its FPGA ring and the USB transport.
//----------------------------------------------------------------------------------------------------------------------------------

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

#include "mock_hal.h"
#include "pc_cmds.h"
#include "cap_stage.h"
#include "gen_pat.h"
#include "disp_rate.h"
#include "ui_eye.h"

mock_state mock;
static int mock_eye_ready;                    //1.35 (see pc_hal_eye_*)
uint32_t   mock_eye_sets, mock_eye_effects, mock_eye_actions;
mock_resp  mock_resps[MOCK_MAX_RESP];
uint32_t   mock_nresps;
const pc_image_id pc_image_ident = { PC_ID_MAGIC0, PC_ID_MAGIC1, "0.0.0-host", 0, { 26, 10, 19, 12, 0, 0 }, 1, 16 };   //build_id.c on the target

static uint8_t mock_tx[PC_MAX_RESPONSE_FRAME + 16] __attribute__((aligned(4)));
static uint8_t mock_sd[MOCK_SD_MAX_SECTORS * 512] __attribute__((aligned(4)));
static uint8_t mock_stage[65536] __attribute__((aligned(4)));

//1.00o5 tables (variables.c): time_per_div_sample_rate[35] and sample_rate_settings[0..17]
static const uint8_t tpd_sr[35] = { 28,27,26,25,24,23,22,21,20,19,18, 17,16,15,14,13,12,11,10,9,8,7,6,5,4,3,2,1,0,0,0,0,0,0,0 };
static const uint32_t sr_div[29] = { 0,1,3,9,19,39,99,199,399,999,1999,3999,9999,19999,39999,99999,199999,399999,
                                     399999,399999,399999,399999,399999,399999,399999,399999,399999,399999,399999 };

//A triangle (one code per word, adjacent words always differ) per core and arm: smooth enough for the full-rate data
//check (enc_heal.h), which reads clean unless the arm is marked garbled (enc_bad_arms)
static uint8_t ring_value(int core, uint32_t addr, uint32_t arms)
{
  uint32_t t = addr % 400;

  return (uint8_t)(((t < 200) ? t : 400 - t) + (uint32_t)core * 12 + (arms * 7) % 16);
}

static void fill_ring(void)
{
  uint32_t c, a, x = 12345 + mock.arms;

  for(c=0;c<4;c++)
    for(a=0;a<MOCK_RING_MAX;a++)
      mock.ring[c][a] = ring_value((int)c, a, mock.arms);

  //A garbled capture (enc_heal.h): CH2 core A metastable, as on 0x1537
  if(mock.enc_cur_bad)
    for(a=0;a<MOCK_RING_MAX;a++)
    {
      x = x * 1664525u + 1013904223u;
      mock.ring[2][a] = (uint8_t)(x >> 24);
    }
}

void mock_clear_resps(void)
{
  uint32_t i;

  for(i=0;i<mock_nresps;i++)
    free(mock_resps[i].data);

  mock_nresps = 0;
}

uint32_t mock_sr_div(uint32_t i)
{
  return (i < 29) ? sr_div[i] : 0;
}

void mock_reset(uint16_t fpga_version)
{
  int i;

  mock_clear_resps();
  memset(&mock, 0, sizeof(mock));
  mock_log_reset();                                  //D4 logger
  mock_eye_ready = 0;                                //1.35: the eye's defaults, state off
  mock_eye_sets = mock_eye_effects = mock_eye_actions = 0;
  disp_rate_forget();                                //fw-hostdt: no record on screen yet
  mock.now        = 5000;
  mock.version    = fpga_version;
  mock.ring_words = 8192;
  mock.polls_to_trigger = 2;
  mock.polls_to_done    = 3;
  mock.trigger_addr     = 100;
  mock.dtr              = 1;

  for(i=0;i<2;i++)
  {
    int r;
    mock.ch[i].enable   = 1;
    mock.ch[i].range    = 5;
    mock.ch[i].probe    = 1;
    mock.ch[i].dcoffset = 0;
    for(r=0;r<7;r++)
    {
      mock.ch[i].cal_offset[r] = (uint16_t)(1000 + 10 * r);
      mock.ch[i].input_cal[r]  = (r == 6) ? 7600000 : 3800000;
    }
    mock.ch[i].adc_a_comp     = 2;
    mock.ch[i].adc_b_comp     = -1;
    mock.ch[i].dc_shift_value = 385;
    mock.ch[i].dc_shift_size  = 220;
  }

  mock.tb.timeperdiv = 24;
  mock.tb.samplerate = tpd_sr[24];
  mock.tb.divider    = sr_div[tpd_sr[24]];
  mock.fpga_divider  = mock.tb.divider;
  mock.tb_adopt      = 1;

  //C7 counter: the boot configuration, no result yet
  mock.cnt.gate   = 2;
  mock.cnt.level  = 128;
  mock.cnt.hyst   = 6;
  mock.cnt.min    = 255;

  //1.33: the view's boot values (phosphor.c, spectrum.c statics)
  mock.view.persist     = 1;
  mock.view.spec_window = 1;
  mock.view.spec_log2n  = 11;
  mock.view.spec_log2n_used = 11;
  mock.view.spec_avg    = 1;
  mock.view.spec_scale  = 1;
  mock.view.spec_span   = 23;
  mock.view.spec_centre = 12500000000ull;
  mock.view.spec_start  = 0;
  mock.view.spec_stop   = 25000000000ull;
  mock.view.spec_state  = 0x06;
  mock.view.phos_state  = 0x02;

  //1.34: the display's defaults (scope_reset_config_data) and the cards' (ui_ms_spec_defaults, bode_view.c bv_ms)
  mock.disp.grid        = 1;
  mock.disp.grid_bright = 25;
  mock.disp.screen_bright = 20;
  mock.disp.cursor_lock = 1;
  mock.disp.t1 = 183; mock.disp.t2 = 547; mock.disp.v1 = 167; mock.disp.v2 = 328;
  mock.disp.math_b      = 1;
  mock.disp.samplecount = 3000;
  {
    static const uint8_t c1[4] = { 1, 2, 3, 0 }, c2[4] = { 1, 2, 0, 0 }, vw[5] = { 1, 0, 0, 2, 3 };
    static const uint8_t bo[10] = { 4, 1, 0, 2, 3, 0, 0, 0, 0, 0 };

    memcpy(mock.cards.spec_ch[0], c1, 4); memcpy(mock.cards.spec_ch[1], c2, 4);
    memcpy(mock.cards.spec_view, vw, 5); memcpy(mock.cards.bode, bo, 10);
  }

  mock.trg.source     = 0;
  mock.trg.edge       = 0;
  mock.trg.level      = 128;
  mock.trg.ui_mode    = 0;
  mock.trg.pretrigger = 1500;
  mock.trg.total      = 3000;

  mock.gen_en = 0; mock.gen_hz = 1000; mock.gen_duty = 50;
  mock.batt_level = 17; mock.batt_charging = 1; mock.batt_raw = 50;
  mock.ui_samples = 3000; mock.ui_pre = 1500; mock.ui_sw = 1502;
  mock.ui_run = 1; mock.last_run_set = -1; mock.indicator = -1;
  mock.enc33_bad  = 0x77;           //CH2 A wrong, check failed
  mock.enc.mode   = EH_MODE_FLAG;   //the built-for bitstream's check (enc_heal_hw.c at boot)
  mock.enc.boot33 = EH_33_GOOD;

  //The power-on capture stages in effect, nothing stored (cap_hw.c at boot)
  mock.cap.flags = PC_CAPF_HAS;
  mock.cap.value = CS_PO;

  fill_ring();

  //SD: MBR with one partition at 2048, eGON images at 16 (BT0) and 750 (EXE) with valid checksums
  memset(mock_sd, 0, sizeof(mock_sd));
  mock.sd = mock_sd;
  mock.sd_sectors = MOCK_SD_SECTORS;
  mock_sd[510] = 0x55; mock_sd[511] = 0xAA;
  mock_sd[0x1BE + 4] = 0x0C;
  pc_put_u32(mock_sd + 0x1BE + 8, 2048);
  mock_sd_image(16, "eGON.BT0", 8);
  mock_sd_image(750, "eGON.EXE", 750);
  pc_ident_invalidate();

  //Diagnostics readers (1.16)
  mock.usb.state = PC_USB_CONFIGURED;
  mock.usb.flags = PC_USBF_HIGH_SPEED | PC_USBF_CONFIGURED | PC_USBF_DTR | PC_USBF_SOFTCONN;
  mock.usb.power = 0x70;
  mock.usb.faddr = 5;
  mock.usb.since_config_ms = 4000;
  mock.cp15 = 0x0005107Du;
  mock.life.power_on = 12;
  mock.life.minutes  = 2225;
  mock.life.life_flags = PC_LIFEF_FOUND | PC_LIFEF_BOOT_WRITE | PC_LIFEF_VALID;
  mock.life.last_end = PC_LIFE_END_SAVED;
  mock.life.last_save = 1;
}

void mock_sd_image(uint32_t sector, const char *magic, uint32_t sectors)
{
  uint8_t *p = mock_sd + sector * 512;
  uint32_t i, sum = 0;

  for(i=0;i<sectors * 512;i++)
    p[i] = (uint8_t)(i * 13 + sector);

  memcpy(p + 4, magic, 8);
  pc_put_u32(p + 16, sectors * 512);
  pc_put_u32(p + 12, 0x5F0A6C39u);

  for(i=0;i<sectors * 512;i+=4)
    sum += pc_get_u32(p + i);

  pc_put_u32(p + 12, sum);
}

void mock_rx_push(const uint8_t *data, uint32_t len)
{
  while(len--)
    mock.rx[(mock.rx_head++) & 0xFFFF] = *data++;
}

void mock_tx_release(void)
{
  mock.tx_busy = 0;
}

//----------------------------------------------------------------------------------------------------------------------------------

//fw-xzero: the other channel's range as the firmware's read takes it
void pc_hal_channel_read(int ch, pc_hw_channel *c) { *c = mock.ch[ch]; c->xrange = mock.ch[ch ? 0 : 1].range; }

static void mock_relay(int ch, int which, uint8_t v)
{
  if(mock.relay_held[ch][which] == (uint8_t)(v + 1))
    return;

  mock.relay_held[ch][which] = (uint8_t)(v + 1);
  mock.relay_writes++;
}

void pc_hal_channel_write(int ch, const pc_hw_channel *c, uint8_t mask)
{
  pc_hw_channel *d = &mock.ch[ch];

  mock.under_screen += mock.ui_screen;

  if(mask & PC_CH_ENABLE)   d->enable = c->enable;
  if(mask & PC_CH_RANGE)    d->range = c->range;
  if(mask & PC_CH_COUPLING) d->coupling = c->coupling;
  if(mask & PC_CH_OFFSET)   d->dcoffset = c->dcoffset;
  if(mask & PC_CH_INVERT)   d->invert = c->invert;
  if(mask & PC_CH_PROBE)    d->probe = c->probe;

  if(mask & PC_CH_RANGE)
    mock_relay(ch, 0, (uint8_t)((c->range > 5) ? 5 : c->range));
  if(mask & PC_CH_COUPLING)
    mock_relay(ch, 1, c->coupling);

  mock.ch_writes++;
  mock.fpga_ops++;
}

uint32_t pc_hal_mul_factor_1x(uint8_t range)
{
  static const uint32_t mf[7] = { 10000, 5000, 2000, 1000, 400, 200, 100 };
  return mf[range];
}

void pc_hal_timebase_read(pc_hw_timebase *t) { *t = mock.tb; }

uint32_t pc_hal_divider_now(void) { return mock.fpga_divider; }

//The firmware picks the time/div with acq_view_tb_for_rate (the UI's ladder); the mock takes the nearest index of the
//1.00o5 table with that rate. Short-mode rates only (0..17), as ACQ_RATES
int pc_hal_timebase_adopt(uint32_t divider)
{
  pc_hw_timebase t;
  uint32_t       r, i, best = 0xFF, cur = mock.tb.timeperdiv;

  if(!mock.tb_adopt)
    return -1;

  for(r = 0; (r < 18) && (sr_div[r] != divider); r++)
    ;

  if(r >= 18)
    return -1;

  for(i = 11; i < 35; i++)
    if((tpd_sr[i] == r) && ((best == 0xFF) || (((i > cur) ? i - cur : cur - i) < ((best > cur) ? best - cur : cur - best))))
      best = i;

  if(best == 0xFF)
    return -1;

  t.timeperdiv = (uint8_t)best;
  t.samplerate = (uint8_t)r;
  t.divider    = divider;
  pc_hal_timebase_write(&t, 0);
  mock.tb_adopted++;
  return 0;
}

int pc_hal_timebase_lookup(uint8_t index, uint8_t *samplerate, uint32_t *divider)
{
  if(index >= 35)
    return -1;

  *samplerate = tpd_sr[index];
  *divider    = sr_div[*samplerate];
  return 0;
}

void pc_hal_timebase_write(const pc_hw_timebase *t, int raw)
{
  if(raw)
    mock.tb.divider = t->divider;
  else
  {
    mock.tb = *t;
    mock.long_mode = 0;                //a short time base leaves roll (pc_hal_scope.c)
  }

  mock.fpga_divider = t->divider;

  mock.tb_writes++;
  mock.fpga_ops++;
  mock.under_screen += mock.ui_screen;

  //0x0D: on 0x1538+ a capture in flight may now carry 0x33 bit 0 (fpga_bus.h)
  mock.fpga_rate_writes++;
  mock.enc_written = 1;
}

void pc_hal_trigger_read(pc_hw_trigger *t) { *t = mock.trg; }

void pc_hal_trigger_write(const pc_hw_trigger *t, uint8_t mask)
{
  mock.fpga_ops++;
  mock.under_screen += mock.ui_screen;

  if(mask & PC_TRG_SOURCE)
  {
    mock.trg.source = t->source;

    if(t->source == 2)
      mock.gen_en = mock.gen_hw_en = 0;     //as pc_hal_scope.c: EXT switches the generator off
  }
  if(mask & PC_TRG_EDGE)   mock.trg.edge = t->edge;
  if(mask & PC_TRG_LEVEL)  mock.trg.level = t->level;
  if(mask & PC_TRG_MODE)   mock.trg.ui_mode = t->ui_mode;
  if(mask & PC_TRG_PRE)    mock.trg.pretrigger = t->pretrigger;
  if(mask & PC_TRG_TOTAL)  mock.trg.total = t->total;
}

uint32_t pc_hal_auto_timeout_default(uint32_t total_samples)
{
  return total_samples;
}

void pc_hal_gen_read_ui(uint8_t *enable, uint32_t *freq_hz, uint8_t *duty_pct)
{
  *enable = mock.gen_en; *freq_hz = mock.gen_hz; *duty_pct = mock.gen_duty;
}

void pc_hal_gen_write(uint64_t p16, uint64_t h16, uint8_t enable)
{
  mock.under_screen += mock.ui_screen;
  mock.gen_hw_en = enable; mock.fpga_ops++;

  if(p16)
  {
    mock.gen_p16 = p16; mock.gen_h16 = h16; mock.gen_writes++;
    mock.gen_hz   = (uint32_t)((gp_mhz_from_p16(p16) + 500) / 1000);    //UI copy, rounded as pc_hal_scope.c does
    mock.gen_duty = (uint8_t)((gp_bp_from_h16(p16, h16) + 50) / 100);
  }
  else
    mock.gen_pin_writes++;

  mock.gen_en = enable;
}

void pc_hal_gen_status(uint8_t st[2]) { mock.fpga_ops++; mock.gen_status_reads++; memcpy(st, mock.gen_st, 2); }

//----------------------------------------------------------------------------------------------------------------------------------

static int mock_polls;

int pc_hal_arm(uint16_t pre_words, uint16_t total_words, uint32_t auto_timeout, int normal,
               const pc_decim_cfg *dc, const pc_seq_cfg *sq)
{
  mock.fpga_ops++;

  if(sq)
  {
    //As pc_seq_hw.c: written before the reset; the clk_200 side latches mode and format at the release
    mock.seq_arms++;
    mock.seq_cfg      = *sq;
    mock.seq_run_mode = sq->mode;
    mock.seq_fmt16    = (uint8_t)(sq->mode && dc && dc->k);
    mock.seq_57       = pc_seq_cmd57(sq, 0);
    mock.seq_shift    = 0;
  }

  if(dc)
  {
    //As pc_hal_scope.c: written (and settled) before the reset
    mock.decim_cur     = *dc;
    mock.decim_written = 1;
    mock.decim_rb      = (uint16_t)((pc_decim_status(dc) << 8) | pc_decim_shift_byte(dc));
    mock.decim_arms++;
  }

  if(mock.arm_fail)
    return -1;

  mock.enc_cur_bad = (uint8_t)(mock.enc_bad_arms != 0);
  if(mock.enc_bad_arms > 0)
    mock.enc_bad_arms--;

  //The sampling reset clears 0x33 bit 0 and the record of rate / filter writes since the last one (fpga_bus.h)
  mock.enc_written = 0;
  mock.fpga_resets++;

  mock.arms++;
  mock.arm_pre = pre_words; mock.arm_total = total_words; mock.arm_auto = auto_timeout;
  mock.arm_normal = normal;
  mock_polls = 0;
  fill_ring();
  return 0;
}

void pc_hal_acq_poll(int *done, int *triggered)
{
  mock_polls++;
  mock.fpga_ops++;
  *triggered = (mock.polls_to_trigger >= 0) && (mock_polls >= mock.polls_to_trigger);
  *done      = (mock.polls_to_done >= 0) && (mock_polls >= mock.polls_to_done);
}

uint16_t pc_hal_acq_finish(void) { mock.fpga_ops++; return mock.trigger_addr; }
uint8_t  pc_hal_ext_status(void) { mock.fpga_ops++; mock.ext_reads++; return mock.ext_status; }

//1.26: the trigger extension (fpga_bus.c fpga_trig on the scope)
void pc_hal_trig_ext_read(pc_hw_trig_ext *t) { *t = mock.trig_ext; }
void pc_hal_trig_ext_write(const pc_hw_trig_ext *t)
{
  mock.fpga_ops++;
  mock.under_screen += mock.ui_screen;
  mock.trig_ext = *t;
  mock.trig_ext_writes++;
}
void pc_hal_trig_status(uint8_t out[4]) { mock.fpga_ops++; mock.trig_status_reads++; memcpy(out, mock.trig_st, 4); }

//C7 counter (fw-c7): memory only on the scope too (the main loop's pass does the bus work); a configuration is echoed
//into the answer as the firmware's pass would write it (level / hysteresis 0 = auto: the value in effect stays what it
//was until a gate retunes it)
void pc_hal_counter_read(pc_hw_counter *c) { *c = mock.cnt; }
void pc_hal_counter_config(uint8_t gate, uint8_t source, uint8_t level, uint8_t hyst)
{
  mock.cnt_cfg[0] = gate; mock.cnt_cfg[1] = source; mock.cnt_cfg[2] = level; mock.cnt_cfg[3] = hyst;
  mock.cnt_configs++;
  mock.cnt.gate   = gate;
  mock.cnt.source = source;
  if(hyst)
    mock.cnt.hyst = hyst;
  if(level)
    mock.cnt.level = level;
}
void     pc_hal_force(void)      { mock.fpga_ops++; mock.forces++; mock_polls = 1000000; mock.polls_to_trigger = -1; mock.polls_to_done = 0; }

void pc_hal_read_core(uint8_t core, uint32_t start, uint32_t count, uint8_t *dst, uint32_t stride)
{
  uint32_t i, ring_words = mock.ring_words;

  assert(core < 4);
  assert(start < ring_words);
  assert(count <= ring_words);
  assert(ring_words == PC_FPGA_RING_WORDS);

  mock.read_calls++;
  mock.fpga_ops++;
  if(start > mock.max_read_start)
    mock.max_read_start = start;

  for(i=0;i<count;i++)
    dst[i * stride] = mock.ring[core][(start + i) % ring_words];
}

//Sequencer: the FPGA's view of an accumulator word (zaklad.v seq_view)
static uint64_t mock_seq_view(uint64_t a)
{
  uint8_t s = mock.seq_shift & 31;
  uint64_t v = 0;
  int i;

  if((mock.seq_run_mode == 1) || (mock.seq_57 & PC_SEQ_57_RAW))
    return a;

  if(mock.seq_fmt16)
  {
    for(i=0;i<2;i++)
    {
      uint64_t t = ((a >> (32 * i)) & 0xFFFFFFFFull) >> s;
      v |= (uint64_t)((t > 0xFFFF) ? 0xFFFF : t) << (32 * i);
    }
    return v;
  }

  for(i=0;i<4;i++)
    v |= (uint64_t)((s >= 16) ? 0 : (((a >> (16 * i)) & 0xFFFF) >> s)) << (16 * i);

  return v;
}

void pc_hal_seq_status(uint8_t raw[8])  { mock.fpga_ops++; mock.seq_status_reads++; memcpy(raw, mock.seq_status, 8); }
void pc_hal_seq_stop(void)              { mock.fpga_ops++; mock.seq_stops++; mock.seq_status[0] |= PC_SEQ_ST_DONE; mock_polls = 1000000; mock.polls_to_done = 0; }
void pc_hal_seq_view(uint8_t mode57, uint8_t shift) { mock.fpga_ops++; mock.seq_views++; mock.seq_57 = mode57; mock.seq_shift = shift; }

void pc_hal_seq_read(uint8_t byte, uint32_t first, uint32_t count, uint8_t *dst, uint32_t stride)
{
  uint32_t i;

  assert(byte < 8);
  assert(first + count <= 2048);
  mock.fpga_ops++;
  mock.seq_reads++;

  for(i=0;i<count;i++)
    dst[i * stride] = (uint8_t)(mock_seq_view(mock.acc[first + i]) >> (8 * byte));
}

void pc_hal_ui_average(uint8_t *state, uint8_t *log2n) { *state = mock.ui_avg_state; *log2n = mock.ui_avg_log2n; }

void    pc_hal_fpga_write_cmd(uint8_t cmd)   { mock.fpga_ops++; if(mock.ndebug_cmds < 16) mock.debug_cmds[mock.ndebug_cmds++] = 0x100 | cmd; }
void    pc_hal_fpga_write_data(uint8_t data) { mock.fpga_ops++; if(mock.ndebug_cmds < 16) mock.debug_cmds[mock.ndebug_cmds++] = 0x200 | data; }
uint8_t pc_hal_fpga_read_data(void)          { mock.fpga_ops++; return 0x5A; }

//----------------------------------------------------------------------------------------------------------------------------------

int32_t pc_hal_trace_build(uint32_t start_word, uint32_t total_samples, uint32_t pretrigger_samples, uint8_t ch_mask)
{
  uint32_t ch, k;

  mock.trace_builds++;

  //fw-hostdt: the record's sample period for the screen, as pc_glue_decim_read notes it at every readout
  if(ch_mask & 0x03)
    disp_rate_note(mock.fpga_divider, mock.decim_cur.k ? mock.decim_cur.n : 0);

  for(ch=0;ch<2;ch++)
  {
    if(!(ch_mask & (1 << ch)))
      continue;

    mock.trace16_n[ch] = 0;

    //C6 peak record (as pc_glue_decim_read): { max, min } per word, the trace = the corrected midpoint with the mean-core
    //correction (the mock has 1.00o5 compensations only: gain 65536, off = (comp A + comp B) / 2 codes), the pairs in
    //trace16; overload when either byte is at a rail
    if(mock.decim_cur.peak)
    {
      uint32_t gain = 65536;
      int32_t  off  = (mock.ch[ch].adc_a_comp + mock.ch[ch].adc_b_comp) * 32768;
      uint8_t  ov   = 0;

      for(k=0;k<total_samples;k++)
      {
        uint32_t a  = (start_word + k) % mock.ring_words;
        uint8_t  mn = mock.ring[2 * ch][a], mx = mock.ring[2 * ch + 1][a];

        mock.trace16[ch][k] = (uint16_t)(mn | (mx << 8));
        mock.trace[ch][k]   = (uint8_t)pc_peak_mid(mn, mx, gain, off);
        ov |= pc_peak_overload(mn, mx);
      }

      mock.trace16_n[ch]   = total_samples;
      mock.ch[ch].overload = ov;
      continue;
    }

    //16-bit layout (as pc_glue_decim_read): one sample per word, low byte core A, high byte core B
    if(mock.decim_cur.k)
    {
      int32_t corr16 = (mock.ch[ch].adc_a_comp + mock.ch[ch].adc_b_comp) * 8;

      for(k=0;k<total_samples;k++)
      {
        uint32_t a = (start_word + k) % mock.ring_words;
        uint16_t v = (uint16_t)(mock.ring[2 * ch][a] | (mock.ring[2 * ch + 1][a] << 8));

        mock.trace16[ch][k] = v;
        mock.trace[ch][k]   = (uint8_t)pc_decim_to_code(v, mock.decim_cur.scale_q24, corr16);
      }

      mock.trace16_n[ch] = total_samples;
      continue;
    }

    for(k=0;k<total_samples/2;k++)
    {
      uint32_t a = (start_word + k) % mock.ring_words;
      uint8_t  va = mock.ring[2 * ch][a], vb = mock.ring[2 * ch + 1][a];

      if(mock.ch[ch].invert) { va = (uint8_t)(255 - va); vb = (uint8_t)(255 - vb); }
      mock.trace[ch][2 * k]     = vb;
      mock.trace[ch][2 * k + 1] = va;
    }
  }

  return (int32_t)pretrigger_samples + 2;
}

const uint8_t *pc_hal_trace(int ch) { return mock.trace[ch]; }

void pc_hal_trace_ui_info(uint32_t *sample_count, uint32_t *pretrigger, int32_t *sw_trigger_index)
{
  *sample_count = mock.ui_samples; *pretrigger = mock.ui_pre; *sw_trigger_index = mock.ui_sw;
}

uint32_t pc_hal_trace_capacity(void) { return sizeof(mock.trace[0]); }

uint8_t  pc_hal_decim_setting(void)        { return mock.decim_setting; }
void     pc_hal_decim_set(uint8_t setting) { mock.decim_setting = setting & PC_DECIM_SET_MASK; mock.fpga_ops++; }
uint16_t pc_hal_decim_readback(void)       { mock.fpga_ops++; return mock.decim_rb; }

void pc_hal_decim_current(pc_decim_cfg *c, int *written)
{
  *c = mock.decim_cur;
  *written = mock.decim_written;
}

const uint16_t *pc_hal_trace16(int ch, uint32_t *count)
{
  *count = mock.trace16_n[ch & 1];
  return *count ? mock.trace16[ch & 1] : 0;
}

//----------------------------------------------------------------------------------------------------------------------------------

uint32_t pc_hal_ms(void)              { return mock.now; }
void     pc_hal_delay_ms(uint32_t ms) { mock.now += ms; }
uint16_t pc_hal_fpga_version(void)    { return mock.version; }

void pc_hal_battery(uint8_t *level, uint8_t *charging, uint8_t *keyadc_raw)
{
  *level = mock.batt_level; *charging = mock.batt_charging; *keyadc_raw = mock.batt_raw;
}

void pc_hal_ui_read(pc_hw_ui *u)
{
  u->run = mock.ui_run; u->ui_armed = mock.ui_armed; u->long_mode = mock.long_mode;
}

void pc_hal_measures_get(pc_hw_measures *m)
{
  *m = mock.measures;
}

//As the device: the lists renumbered 1..k in rank order, ties by item index
void pc_hal_measures_set(const pc_hw_measures *m, uint8_t mask)
{
  int ch, i, k, r;

  for(ch = 0; ch < 2; ch++)
    if(mask & (1 << ch))
    {
      k = 0;

      for(r = 1; r <= PC_MEAS_ITEMS; r++)
        for(i = 0; i < PC_MEAS_ITEMS; i++)
          if(m->rank[ch][i] == r)
            mock.measures.rank[ch][i] = (uint8_t)++k;

      for(i = 0; i < PC_MEAS_ITEMS; i++)
        if(m->rank[ch][i] == 0)
          mock.measures.rank[ch][i] = 0;
    }

  if(mask & 0x04)
    mock.measures.flags = m->flags;

  mock.measure_sets++;
}

//1.33: GET_VIEW / SET_VIEW. A model of the touch paths good enough for the session tests: the main menu's mode rows
//(Bode closed, roll off at time base 20 for the spectrum), roll on / off, the phosphor switch drawn only in the Scope
//view without roll, a span ladder that ends at index 3 (SPAN_LIMITED) and a centre clamped to 0 .. 25 MHz
extern uint8_t mock_display_mode;

static void mock_view_tb(uint8_t tpd, uint8_t roll)
{
  mock.tb.timeperdiv = tpd;
  mock.tb.samplerate = tpd_sr[tpd];
  mock.tb.divider    = sr_div[tpd_sr[tpd]];
  mock.fpga_divider  = mock.tb.divider;
  mock.long_mode     = roll;
  mock.tb_writes++;
}

//Phosphor drawn where the switch allows it (phosphor_service)
static void mock_view_phosphor(void)
{
  int avail = !mock.long_mode;

  mock.view.phos_state = (uint8_t)(avail ? 2 : 0);

  if((mock_display_mode == 0) || (mock_display_mode == 4))
    mock_display_mode = (mock.view.phosphor && avail) ? 4 : 0;

  if(mock_display_mode == 4)
    mock.view.phos_state |= 1;
}

void pc_hal_view_get(pc_hw_view *v)
{
  *v = mock.view;
  v->mode       = mock.bode_view ? 5 : pc_hal_display_mode();
  v->roll       = mock.long_mode;
  v->timeperdiv = mock.tb.timeperdiv;
  v->ch_on      = (uint8_t)((mock.ch[0].enable ? 1 : 0) | (mock.ch[1].enable ? 2 : 0));
  v->spec_state = (uint8_t)((mock.view.spec_state & 1) | (mock.long_mode ? 0 : 2) | (mock.ui_run ? 4 : 0));
}

uint32_t pc_hal_view_set(const pc_hw_view *w, uint32_t mask)
{
  pc_hw_timebase tb0 = mock.tb;
  uint8_t        phos0 = mock.view.phos_state;
  uint32_t       e = 0;

  mock.view_sets++;
  mock.view_mask = mask;

  //1.35: a display mode or roll on leaves the eye view (its data stays)
  if((mask & PC_VIEW_M_MODE) || ((mask & PC_VIEW_M_ROLL) && w->roll))
    mock_eye()->state = EYE_ST_OFF;
  mock.under_screen += mock.ui_screen;

  if(mask & PC_VIEW_M_MODE)
  {
    if(mock.bode_view)
    {
      mock.bode_view = 0;
      mock.bode_leaves++;
      mock.ui_run = mock.bode_saved_run;
      e |= PC_VIEW_E_BODE_CLOSED;
    }

    if(w->mode && mock.long_mode)
    {
      mock_view_tb(PC_VIEW_ROLL_OFF_TB, 0);
      e |= PC_VIEW_E_ROLL_FORCED_OFF;
    }

    mock_display_mode = w->mode;
    if(w->mode)
      mock.view.spec_view = (uint8_t)(w->mode - 1);
    mock_view_phosphor();
  }

  if(mask & PC_VIEW_M_ROLL)
  {
    if(w->roll)
      mock_view_tb(w->timeperdiv, 1);
    else if(mock.long_mode)
      mock_view_tb(PC_VIEW_ROLL_OFF_TB, 0);

    if(mock.long_mode && (mock_display_mode >= 1) && (mock_display_mode <= 3))
    {
      mock_display_mode = 0;
      e |= PC_VIEW_E_SPECTRUM_ENDED;
    }
    mock_view_phosphor();
  }

  if(mask & PC_VIEW_M_XY)       mock.view.xy = w->xy;
  if(mask & PC_VIEW_M_PHOSPHOR) { mock.view.phosphor = w->phosphor; mock_view_phosphor(); }
  if((mask & PC_VIEW_M_PERSIST) && (mock.view.persist != w->persist)) { mock.view.persist = w->persist; e |= PC_VIEW_E_PHOSPHOR_CLEARED; }
  if(mask & PC_VIEW_M_PALETTE)  mock.view.palette = w->palette;
  if(mask & PC_VIEW_M_PHOS_CLEAR) e |= PC_VIEW_E_PHOSPHOR_CLEARED;

  if(mask & (PC_VIEW_M_SPEC_RESET | PC_VIEW_M_SPEC_CHANNEL | PC_VIEW_M_SPEC_HISTORY | PC_VIEW_M_SPEC_WINDOW |
             PC_VIEW_M_SPEC_FFT | PC_VIEW_M_SPEC_AVERAGE | PC_VIEW_M_SPEC_SCALE | PC_VIEW_M_SPEC_REF |
             PC_VIEW_M_SPEC_SPAN | PC_VIEW_M_SPEC_CENTRE))
  {
    if(mock.view.spec_state & 1)
      e |= PC_VIEW_E_AUTO_ENDED;
    mock.view.spec_state &= (uint8_t)~1;
  }

  if(mask & PC_VIEW_M_SPEC_RESET)
  {
    mock.view.spec_log2n = 11; mock.view.spec_window = 1; mock.view.spec_scale = 1; mock.view.spec_ref = 0;
    mock.view.spec_avg = 1; mock.view.spec_view = 0;
    if((mock_display_mode >= 1) && (mock_display_mode <= 3))
      mock_display_mode = 1;
  }

  if(mask & PC_VIEW_M_SPEC_CHANNEL) mock.view.spec_channel = w->spec_channel;
  if(mask & PC_VIEW_M_SPEC_HISTORY) mock.view.spec_history = w->spec_history;
  if(mask & PC_VIEW_M_SPEC_WINDOW)  mock.view.spec_window  = w->spec_window;
  if(mask & PC_VIEW_M_SPEC_FFT)     mock.view.spec_log2n   = w->spec_log2n;
  if(mask & PC_VIEW_M_SPEC_AVERAGE) mock.view.spec_avg     = w->spec_avg;
  if(mask & PC_VIEW_M_SPEC_SCALE)   mock.view.spec_scale   = w->spec_scale;
  if(mask & PC_VIEW_M_SPEC_REF)     mock.view.spec_ref     = w->spec_ref;

  if(mask & PC_VIEW_M_SPEC_SPAN)
  {
    mock.view.spec_span = (w->spec_span < 3) ? 3 : w->spec_span;
    if(mock.view.spec_span != w->spec_span)
      e |= PC_VIEW_E_SPAN_LIMITED;
  }

  if(mask & PC_VIEW_M_SPEC_CENTRE)
  {
    mock.view.spec_centre = (w->spec_centre > 25000000000ull) ? 25000000000ull : w->spec_centre;
    if(mock.view.spec_centre != w->spec_centre)
      e |= PC_VIEW_E_CENTRE_CLAMPED;
  }

  //The record holds 2048 (the mock's 3000 samples)
  mock.view.spec_log2n_used = (mock.view.spec_log2n > 11) ? 11 : mock.view.spec_log2n;

  if((mock.tb.timeperdiv != tb0.timeperdiv) || (mock.tb.samplerate != tb0.samplerate))
    e |= PC_VIEW_E_TIMEBASE_CHANGED;
  if((phos0 ^ mock.view.phos_state) & 1)
    e |= PC_VIEW_E_PHOSPHOR_CLEARED;
  if(mock.view.spec_log2n_used < mock.view.spec_log2n)
    e |= PC_VIEW_E_FFT_LIMITED;
  if(mock.view.phosphor && !(mock.view.phos_state & 1))
    e |= PC_VIEW_E_PHOSPHOR_SUSPENDED;

  return e;
}

//1.34: GET_DISPLAY / SET_DISPLAY, GET_CARDS / SET_CARDS. The state bits come from the mock's run state, roll, X-Y
//(the view), Sample Peak (decim_setting), the Bode view and the display mode; the 50 % action puts the level at 128 (the
//signal's middle in the mock), the Position presets divide disp.samplecount as the trigger menu does
static void mock_ms_normalise(uint8_t *r, int n)
{
  uint8_t out[16] = { 0 };
  int     k = 0, rank, i;

  for(rank = 1; rank <= 255; rank++)
    for(i = 0; i < n; i++)
      if(r[i] == rank)
        out[i] = (uint8_t)++k;

  memcpy(r, out, (size_t)n);
}

void pc_hal_display_get(pc_hw_display *d)
{
  int peak = (mock.decim_setting & PC_DECIM_SET_PEAK) && !mock.long_mode, i;

  *d = mock.disp;
  d->avg_state = mock.disp.average ? mock.ui_avg_state : 0;
  d->avg_log2n = d->avg_state ? mock.ui_avg_log2n : 0;
  d->pretrigger = mock.trg.pretrigger;
  d->trig_source = mock.trg.source;
  d->trig_mode = mock.trg.ui_mode;
  d->ch_on = (uint8_t)((mock.ch[0].enable ? 1 : 0) | (mock.ch[1].enable ? 2 : 0));
  d->trig_position = PC_DISP_TRIG_POS_NONE;

  for(i = 0; i < 3; i++)
    if(mock.trg.pretrigger == ((i == 0) ? d->samplecount / 4 : (i == 1) ? d->samplecount / 2 : d->samplecount - 1000))
    {
      d->trig_position = (uint8_t)i;
      break;
    }

  d->state = (uint8_t)((mock.ui_run ? PC_DISP_S_RUN : 0) | (mock.long_mode ? PC_DISP_S_ROLL : 0) |
                       (mock.view.xy ? PC_DISP_S_XY : 0) | (peak ? PC_DISP_S_PEAK : 0) |
                       (mock.bode_view ? PC_DISP_S_BODE : 0) |
                       (((mock_display_mode >= 1) && (mock_display_mode <= 3)) ? PC_DISP_S_SPECTRUM : 0) |
                       ((!mock.view.xy && !peak) ? PC_DISP_S_TRACE_OK : 0) |
                       ((!mock.long_mode && !peak) ? PC_DISP_S_AVG_OK : 0));
}

uint32_t pc_hal_display_set(const pc_hw_display *w, uint32_t mask)
{
  uint8_t  level0 = mock.trg.level;
  uint16_t pre0 = mock.trg.pretrigger;
  uint32_t e = 0;
  int      i;

  mock.display_sets++;
  mock.display_mask = mask;
  mock.under_screen += mock.ui_screen;

  if(mask & PC_DISP_M_GRID)          mock.disp.grid = w->grid;
  if(mask & PC_DISP_M_TRACE)         mock.disp.trace = w->trace;
  if(mask & PC_DISP_M_GRID_BRIGHT)   mock.disp.grid_bright = w->grid_bright;
  if(mask & PC_DISP_M_SCREEN_BRIGHT) mock.disp.screen_bright = w->screen_bright;
  if(mask & PC_DISP_M_AVERAGE)       mock.disp.average = w->average;
  if(mask & PC_DISP_M_ALWAYS50)      mock.disp.always50 = w->always50;

  if(mask & PC_DISP_M_TRIG50)
  {
    mock.trg.level = 128;
    mock.trig50s++;
  }

  if(mask & PC_DISP_M_TRIG_POSITION)
  {
    uint16_t n = mock.disp.samplecount;

    mock.trg.pretrigger = (uint16_t)((w->trig_position == 0) ? n / 4 : (w->trig_position == 1) ? n / 2 : n - 1000);
  }

  if(mask & PC_DISP_M_TCURSOR)     mock.disp.tcursor = w->tcursor;
  if(mask & PC_DISP_M_VCURSOR)     mock.disp.vcursor = w->vcursor;
  if(mask & PC_DISP_M_CURSOR_LOCK) mock.disp.cursor_lock = w->cursor_lock;
  if(mask & PC_DISP_M_TCURSOR_POS) { mock.disp.t1 = w->t1; mock.disp.t2 = w->t2; }
  if(mask & PC_DISP_M_VCURSOR_POS) { mock.disp.v1 = w->v1; mock.disp.v2 = w->v2; }

  //The record's limits in the mock: -20000 .. 2000
  if(mask & PC_DISP_M_HPOS)
  {
    mock.disp.hpos = (w->hpos < -20000) ? -20000 : (w->hpos > 2000) ? 2000 : w->hpos;
    if(mock.disp.hpos != w->hpos)
      e |= PC_DISP_E_HPOS_CLAMPED;
  }

  if(mask & PC_DISP_M_REF_CLEAR)
    for(i = 0; i < 8; i++)
      if(w->ref_clear & (1u << (i / 4)))
        mock.disp.ref_on &= (uint8_t)~(1u << i);

  if(mask & PC_DISP_M_REF_COPY)
    for(i = 0; i < 8; i++)
      if(w->ref_copy & (1u << i))
      {
        mock.disp.ref_on |= (uint8_t)(1u << i);
        mock.ref_copies |= 1u << i;
      }

  if(mask & PC_DISP_M_REF_ENABLE)   mock.disp.ref_on = w->ref_on;
  if(mask & PC_DISP_M_MATH_MODE)    mock.disp.math_mode = w->math_mode;
  if(mask & PC_DISP_M_MATH_SOURCES) { mock.disp.math_a = w->math_a; mock.disp.math_b = w->math_b; }

  if(mock.trg.level != level0)
    e |= PC_DISP_E_LEVEL_CHANGED;
  if(mock.trg.pretrigger != pre0)
    e |= PC_DISP_E_PRETRIGGER_CHANGED;
  if(mock.disp.average && !mock.ui_avg_state)
    e |= PC_DISP_E_AVERAGE_NOT_APPLIED;

  return e;
}

void pc_hal_cards_get(pc_hw_cards *c)
{
  *c = mock.cards;
  c->expanded = (mock.measures.flags & PC_MEAS_F_EXPANDED) ? 1 : 0;
}

void pc_hal_cards_set(const pc_hw_cards *c, uint8_t mask)
{
  int g;

  mock.cards_sets++;
  mock.under_screen += mock.ui_screen;

  for(g = 0; g < 2; g++)
    if(mask & (PC_CARDS_M_SPEC_CH1 << g))
    {
      memcpy(mock.cards.spec_ch[g], c->spec_ch[g], PC_CARDS_SP_CH);
      mock_ms_normalise(mock.cards.spec_ch[g], PC_CARDS_SP_CH);
    }

  if(mask & PC_CARDS_M_SPEC_VIEW)
  {
    memcpy(mock.cards.spec_view, c->spec_view, PC_CARDS_SP_VIEW);
    mock_ms_normalise(mock.cards.spec_view, PC_CARDS_SP_VIEW);
  }

  if(mask & PC_CARDS_M_BODE)
  {
    memcpy(mock.cards.bode, c->bode, PC_CARDS_BODE);
    mock_ms_normalise(mock.cards.bode, PC_CARDS_BODE);
  }

  if(mask & PC_CARDS_M_SOURCES)
  {
    mock.cards.source[0] = c->source[0];
    mock.cards.source[1] = c->source[1];
  }
}

int pc_hal_ui_autoset(void)
{
  if(mock.autoset_rc)
    return mock.autoset_rc;

  //A 10 MHz signal: the ladder's fastest pair
  mock.tb.timeperdiv = 31;
  mock.tb.samplerate = 0;
  mock.tb.divider    = 0;
  mock.fpga_divider  = 0;
  mock.autosets++;
  return 0;
}

void pc_hal_ui_set_run(int run)
{
  mock.under_screen += mock.ui_screen;
  mock.ui_run = run ? 1 : 0;
  mock.ui_armed = 0;

  //bode_view_service: RUN while the Frequency response view shows starts a sweep
  if(run && mock.bode_view)
    mock.bode_sweeps++;
  mock.run_sets++;
  mock.last_run_set = run;
}

uint32_t pc_hal_settings_fingerprint(void)
{
  uint8_t b[64];
  uint32_t n = 0;
  int i;

  for(i=0;i<2;i++)
  {
    b[n++] = mock.ch[i].enable; b[n++] = mock.ch[i].range; b[n++] = mock.ch[i].coupling;
    b[n++] = mock.ch[i].invert; b[n++] = mock.ch[i].probe;
    b[n++] = (uint8_t)mock.ch[i].dcoffset; b[n++] = (uint8_t)(mock.ch[i].dcoffset >> 8);
  }

  b[n++] = mock.tb.timeperdiv; b[n++] = mock.tb.samplerate;
  b[n++] = mock.trg.source; b[n++] = mock.trg.edge; b[n++] = mock.disp.always50 ? 0 : mock.trg.level;
  b[n++] = mock.trg.ui_mode;
  b[n++] = mock.disp.always50;                                                   //1.34: as pc_hal_scope.c
  b[n++] = (uint8_t)mock.trg.pretrigger; b[n++] = (uint8_t)(mock.trg.pretrigger >> 8);
  b[n++] = (uint8_t)mock.trg.total; b[n++] = (uint8_t)(mock.trg.total >> 8);
  b[n++] = mock.long_mode;
  b[n++] = mock.decim_setting;
  b[n++] = mock.trig_ext.type; b[n++] = mock.trig_ext.flags;                     //1.26, as pc_hal_scope.c
  b[n++] = (uint8_t)mock.trig_ext.n; b[n++] = (uint8_t)(mock.trig_ext.n >> 8); b[n++] = (uint8_t)(mock.trig_ext.n >> 16);
  b[n++] = (uint8_t)mock.trig_ext.h; b[n++] = (uint8_t)(mock.trig_ext.h >> 8); b[n++] = (uint8_t)(mock.trig_ext.h >> 16);
  b[n++] = (uint8_t)mock.trig_ext.holdoff; b[n++] = (uint8_t)(mock.trig_ext.holdoff >> 8);
  b[n++] = (uint8_t)(mock.trig_ext.holdoff >> 16); b[n++] = (uint8_t)(mock.trig_ext.holdoff >> 24);
  return pc_crc32(b, n);
}

void pc_hal_indicator(int state) { mock.indicator = state; mock.indicator_draws++; }
uint8_t pc_hal_ui_hold(void) { return mock.ui_hold; }

int pc_hal_ui_leave_screen(void)
{
  if(!mock.ui_screen)
    return 0;

  mock.ui_screen = 0;
  mock.ui_screen_leaves++;
  return 1;
}

int pc_hal_ui_leave_bode(void)
{
  if(!mock.bode_view)
    return 0;

  //As bode_view_close: the run state from before the view comes back; a sweep never starts from here
  mock.bode_view = 0;
  mock.bode_leaves++;
  mock.ui_run = mock.bode_saved_run;
  return 1;
}

int mock_ui_modal_pass(void *session)
{
  pc_session *s = (pc_session *)session;

  pc_poll(s, PC_CTX_BUSY);

  //The yield check (pc_glue_ui_yield): fw 0.2.94 answers a read-only request there first
  if(mock.ui_modal && pc_ui_modal_pending(s))
    pc_poll(s, PC_CTX_MODAL);

  if(mock.ui_modal && pc_ui_yield_pending(s))
  {
    mock.ui_modal--;
    mock.ui_cancels++;
    return 1;
  }

  return 0;
}

//----------------------------------------------------------------------------------------------------------------------------------

uint8_t *pc_hal_tx_buffer(uint32_t *capacity)
{
  *capacity = sizeof(mock_tx);
  return mock_tx;
}

int pc_hal_tx_busy(void) { return mock.tx_busy; }

void pc_hal_tx_submit(uint32_t len)
{
  assert(!mock.tx_busy);
  assert(len <= sizeof(mock_tx));

  if(mock_nresps == MOCK_MAX_RESP)
  {
    free(mock_resps[0].data);
    memmove(mock_resps, mock_resps + 1, sizeof(mock_resps[0]) * (MOCK_MAX_RESP - 1));
    mock_nresps--;
  }

  mock_resps[mock_nresps].data = malloc(len ? len : 1);
  memcpy(mock_resps[mock_nresps].data, mock_tx, len);
  mock_resps[mock_nresps].len = len;
  mock_nresps++;
  mock.submits++;

  if(mock.tx_hold)
  {
    mock.tx_busy  = 1;
    mock.tx_since = mock.now;
  }
}

uint32_t pc_hal_rx_read(uint8_t *dst, uint32_t max)
{
  uint32_t n = 0;

  while((n < max) && (mock.rx_tail != mock.rx_head))
    dst[n++] = mock.rx[(mock.rx_tail++) & 0xFFFF];

  return n;
}

uint32_t pc_hal_link_take_events(void)
{
  uint32_t e = mock.link_events;
  mock.link_events = 0;
  return e;
}

int pc_hal_dtr(void) { return mock.dtr; }

int      pc_hal_tx_pump(void)    { return mock.tx_busy; }
uint32_t pc_hal_tx_idle_ms(void) { return mock.tx_busy ? (mock.now - mock.tx_since) : 0; }
void     pc_hal_tx_abort(void)   { mock.tx_busy = 0; mock.tx_aborts++; }
void     pc_hal_enter_fel(void)  { mock.fel_entries++; }
void     pc_hal_link_stats(uint32_t *v) { uint32_t i; for(i=0;i<PC_TSTAT_COUNT;i++) v[i] = 1000 + i; }

void     pc_hal_usb_events(uint32_t *v) { uint32_t i; for(i=0;i<PC_USBEV_COUNT;i++) v[i] = 2000 + i; }
void     pc_hal_rx_debug(uint32_t *v)   { uint32_t i; for(i=0;i<PC_RXDBG_COUNT;i++) v[i] = 3000 + i; }
uint32_t pc_hal_boot_splash_ms(void)   { return 5000; }

//Diagnostics readers (1.16)
static char mock_report_buf[70000];

void     pc_hal_usb_state(pc_hw_usb *u)  { *u = mock.usb; }
uint32_t pc_hal_cp15_control(void)       { return mock.cp15; }
void     pc_hal_life(pc_hw_life *l)      { *l = mock.life; }
void     pc_hal_life_clear_restart(void) { mock.life.rst.valid = 0; mock.life_clears++; }
void     pc_hal_restart_test(void)       { mock.restart_tests++; }
int      pc_hal_reboot_save_ok(void)     { return !mock.reboot_no_save; }
void     pc_hal_reboot(uint32_t save, uint32_t delay_ms)
{
  mock.reboots++;
  mock.reboot_save  = save;
  mock.reboot_delay = delay_ms;
}

int pc_hal_cal_prov(uint8_t *raw)
{
  memcpy(raw, mock.prov_raw, ACAL_PROV_BYTES);
  return mock.prov_state;
}

int pc_hal_report_write(const char *text, uint32_t len, uint32_t power_on, char *name, uint32_t name_max)
{
  static const char base[] = "reports/report-00000-00.txt";
  uint32_t i, p = power_on;

  mock.report_writes++;

  if(mock.report_fail)
    return mock.report_fail;

  assert(len < sizeof(mock_report_buf));
  memcpy(mock_report_buf, text, len);
  mock_report_buf[len] = 0;
  mock.report     = mock_report_buf;
  mock.report_len = len;

  assert(name_max > sizeof(base));
  memcpy(name, base, sizeof(base));

  for(i=0;i<5;i++, p/=10)
    name[19 - i] = (char)('0' + p % 10);

  return 0;
}

//SAVE_PICTURE (1.37): the target saves through FatFs (scope_save_picture_quiet); the mock numbers the files and returns
//the configured failure. No SD sector is touched (mock.sd_writes stays)
int pc_hal_save_picture(char *name, uint32_t name_max, uint16_t *notice)
{
  mock.pic_calls++;
  *notice = 0;
  name[0] = 0;

  if(mock.pic_viewer)
    return PC_PIC_VIEWER;

  if(mock.pic_fail)
    return mock.pic_fail;

  mock.pic_saves++;
  *notice = mock.pic_notice;
  snprintf(name, name_max, "pictures/%u.bmp", (unsigned)mock.pic_saves);
  return 0;
}

//READ_SCREEN: a framebuffer whose pixels say where they are (mock_screen_pixel), stored little-endian like the panel's
uint32_t mock_screen_calls;

//Every byte 0x80..0xFF: no "#" or frame magic inside the vector made from it (resp_read_screen_last_row)
uint16_t mock_screen_pixel(uint32_t row, uint32_t x) { return (uint16_t)(0x8080 | (x & 0x7F) | (((x >> 7) & 7) << 12) | ((row & 15) << 8)); }

void pc_hal_screen_rows(uint32_t row, uint32_t nrows, uint8_t *dst)
{
  uint32_t r, x;

  mock_screen_calls++;
  mock.screen_read_under = mock.ui_screen;

  for(r=row;r<row + nrows;r++)
    for(x=0;x<PC_SCREEN_WIDTH;x++, dst += 2)
      pc_put_u16(dst, mock_screen_pixel(r, x));
}

uint8_t  mock_display_mode;
int32_t  mock_spec_total = -1;          //bins in the mock spectrum, -1 = none shown
uint32_t mock_spec_first, mock_spec_max;
int      mock_spec_ch;

//1.35 (canfd-p4): the eye view's state as eye_view.c keeps it (the engine is the real eye_core.c); start leaves the
//Spectrum / Frequency response views and roll as the firmware's pc_hal_eye_ctrl does
static uint16_t  mock_eye_map[EYE_W * EYE_H];
static int16_t   mock_eye_work[EYE_MAX_SAMPLES];
static eye_edge  mock_eye_edges[EYE_MAX_EDGES];
static eye_col   mock_eye_cols[EYE_UI_COLS];
static eye_state mock_eye_s;

eye_state *mock_eye(void)
{
  if(!mock_eye_ready)
  {
    eye_cfg c;

    eye_init(&mock_eye_s, mock_eye_map, mock_eye_work, mock_eye_edges, mock_eye_cols);
    eye_cfg_defaults(&c, EYE_PROBE_DIFF);
    eye_set_cfg(&mock_eye_s, &c);
    mock_eye_ready = 1;
  }

  return &mock_eye_s;
}

void pc_hal_eye_cfg_get(eye_cfg *c) { *c = mock_eye()->cfg; }

void pc_hal_eye_cfg_set(const eye_cfg *c, uint32_t effects)
{
  eye_state *e = mock_eye();

  mock_eye_sets++;
  mock_eye_effects = effects;
  eye_set_cfg(e, c);

  if(effects & EYE_E_MAP_CLEARED)
    eye_clear_map(e);
  if(effects & EYE_E_COUNTS_CLEARED)
    eye_clear_counts(e);
}

void pc_hal_eye_ctrl(uint8_t action)
{
  eye_state  *e = mock_eye();
  ui_eye_plan p;
  uint8_t     state = ui_eye_ctrl_plan(action, e->state, (mock_display_mode >= 1) && (mock_display_mode <= 3),
                                       mock.bode_view, mock.long_mode, &p);

  mock_eye_actions++;

  if(p.close_bode)
  {
    mock.bode_view = 0;
    mock.bode_leaves++;
    mock.ui_run = mock.bode_saved_run;
  }

  if(p.spectrum_off)
    mock_display_mode = 0;

  if(p.roll_off)
    mock.long_mode = 0;

  if(p.clear)
  {
    eye_clear_map(e);
    eye_clear_counts(e);
  }

  e->state = state;
}

void pc_hal_eye_result(eye_result *r) { eye_result_get(mock_eye(), r); }

const eye_state *pc_hal_eye_state(void) { return mock_eye(); }

void pc_hal_eye_quality_set(uint32_t mask, uint8_t overlay, uint8_t metric, int16_t good, int16_t warn, uint8_t filter)
{
  eye_state *e = mock_eye();

  if(mask & EYE_QS_DEFAULTS)
    eye_qcrit_defaults(e);
  if(mask & EYE_QS_CRITERION)
    eye_qcrit_set(e, metric, good, warn);
  if(mask & EYE_QS_OVERLAY)
    e->q_overlay = (overlay > 2) ? 2 : overlay;      //1.42: 0 off, 1 page 1, 2 page 2
  if((mask & EYE_QS_FILTER) && ((filter ? 1 : 0) != e->ack_filter))
  {
    e->ack_filter = filter ? 1 : 0;
    eye_clear_map(e);
    eye_clear_counts(e);
  }
  if(mask & (EYE_QS_DEFAULTS | EYE_QS_CRITERION | EYE_QS_FILTER))
    eye_quality_update(e);
}

uint8_t pc_hal_display_mode(void) { return (mock_eye()->state != EYE_ST_OFF) ? 6 : mock_display_mode; }

int32_t pc_hal_spectrum_read(int ch, uint32_t first, uint32_t max_bins, uint8_t *hdr, uint8_t *levels)
{
  uint32_t n, i;

  mock_spec_ch = ch; mock_spec_first = first; mock_spec_max = max_bins;
  if(mock_spec_total < 0)
    return -1;

  n = (first < (uint32_t)mock_spec_total) ? (uint32_t)mock_spec_total - first : 0;
  if(n > max_bins)
    n = max_bins;
  memset(hdr, 0, PC_SPECTRUM_HDR);
  hdr[0] = (uint8_t)ch; hdr[2] = 12;
  pc_put_u16(hdr + 24, (uint16_t)mock_spec_total); pc_put_u16(hdr + 26, (uint16_t)first); pc_put_u16(hdr + 28, (uint16_t)n);
  for(i = 0; i < n; i++)
    pc_put_u16(levels + 2 * i, (uint16_t)(int16_t)(-1000 - (int32_t)(first + i)));
  return (int32_t)n;
}

//CAL_PROBE (fw 0.2.67): the arguments, the call count, and a canned measurement (zero point A 130.0 / B 126.0 at PWM 812)
uint32_t mock_cal_probe_calls;
uint8_t  mock_cal_probe_ch, mock_cal_probe_range, mock_cal_probe_settle, mock_cal_probe_pre, mock_cal_probe_mode;
int32_t pc_hal_cal_probe(uint8_t ch, uint8_t range, uint8_t settle, uint8_t prestrobe, uint8_t mode, uint8_t *dst)
{
  acal_point pt[ACAL_POINTS];
  acal_fail  f;

  mock_cal_probe_calls++;
  mock_cal_probe_ch    = ch;
  mock_cal_probe_range = range;
  mock_cal_probe_settle = settle;
  mock_cal_probe_pre    = prestrobe;
  mock_cal_probe_mode   = mode;
  mock.now += 1500;                                             //the probe takes about 1.5 s of the main loop

  memset(pt, 0, sizeof(pt));
  memset(&f, 0, sizeof(f));
  f.point = ACAL_PT_NONE;
  pt[ACAL_PT_F_ZERO].pwm       = 812;
  pt[ACAL_PT_F_ZERO].cls       = ACAL_FULL;
  pt[ACAL_PT_F_ZERO].convs     = 64;
  pt[ACAL_PT_F_ZERO].mean16[0] = 130 * 16;
  pt[ACAL_PT_F_ZERO].mean16[1] = 126 * 16;
  return (int32_t)acal_probe_pack(dst, ch, range, 0, (uint8_t)((settle << 4) | (prestrobe ? ACAL_PROBE_PRESTROBE : 0) | (mode ? ACAL_PROBE_WIZARD : 0)), 800, 812, 0, 0, &f, pt);
}

//fw 0.2.66 Bode plot: the status BODE_CTRL answers, the request it saw; READ_BODE: a header and mock_bode_rows rows
int      mock_bode_status;
uint16_t mock_bode_detail;
uint8_t  mock_bode_req[16];
uint32_t mock_bode_rows, mock_bode_first, mock_bode_max;

int pc_hal_bode_ctrl(const uint8_t *req, uint8_t *resp, uint16_t *detail)
{
  memcpy(mock_bode_req, req, 16);
  mock.under_screen += mock.ui_screen;      //BODE_CTRL open draws the Frequency response, run sweeps on it
  *detail = mock_bode_detail;
  memset(resp, 0, PC_BODE_CTRL_RESP);
  resp[4] = 1;                                  //state running
  pc_put_u32(resp + 32, 1234);                  //estimate
  return mock_bode_status;
}

uint32_t pc_hal_bode_read(uint32_t first, uint32_t max_rows, uint8_t *resp)
{
  uint32_t n = (first < mock_bode_rows) ? mock_bode_rows - first : 0, i;

  mock_bode_first = first;
  mock_bode_max   = max_rows;
  if(n > max_rows)
    n = max_rows;
  memset(resp, 0, PC_BODE_HDR + n * PC_BODE_ROW);
  pc_put_u16(resp + 8, (uint16_t)mock_bode_rows);
  for(i = 0; i < n; i++)
    pc_put_u32(resp + PC_BODE_HDR + i * PC_BODE_ROW, 1000 + first + i);
  return PC_BODE_HDR + n * PC_BODE_ROW;
}

uint32_t mock_fft_bench_reps;
uint32_t pc_hal_fft_bench(uint8_t *dst, uint32_t reps)
{
  mock_fft_bench_reps = reps;
  memset(dst, 0, 8 + 24);
  pc_put_u16(dst, 1); pc_put_u16(dst + 2, reps); pc_put_u32(dst + 4, 0x00050078);
  pc_put_u16(dst + 8, 4096); dst[10] = 1; pc_put_u32(dst + 16, 6000);
  return 8 + 24;
}
void     pc_hal_restart_info(uint32_t *v) { uint32_t i; for(i=0;i<PC_RESTART_COUNT;i++) v[i] = 6000 + i; }
void     pc_hal_fault_info(uint32_t *v) { v[0] = 0x0805u; v[1] = 0x80123456u; }
void     pc_hal_usb_watch(uint32_t *v) { v[0] = 7000; v[1] = 7001; }

//Full-rate capture check: 0x33 per the last arm, counted as enc_heal_hw.c counts
void     pc_hal_enc_state(pc_hw_enc *e) { *e = mock.enc; }
void     pc_hal_cap_state(pc_hw_cap *c) { *c = mock.cap; }
void     pc_hal_cap_train(uint8_t ch, pc_hw_cap_train *t) { *t = mock.cap_train[ch & 1]; }
void     pc_hal_cap_check(void) { mock.cap_checks++; mock.cap.reads++; mock.cap.flags |= PC_CAPF_READ; }
int      pc_hal_enc_written(void)       { return mock.enc_written; }

void pc_hal_fpga_writes(uint32_t *v)
{
  v[0] = mock.fpga_rate_writes;
  v[1] = mock.fpga_filter_writes;
  v[2] = mock.fpga_resets;
}

uint8_t pc_hal_fpga_trace(int set)
{
  if(set >= 0)
    mock.fpga_trace = (uint8_t)(set != 0);

  return mock.fpga_trace;
}

uint8_t pc_hal_enc_status(void)
{
  mock.fpga_ops++;
  mock.enc_status_reads++;
  mock.enc.last33 = mock.enc_cur_bad ? mock.enc33_bad : EH_33_GOOD;

  //A rate / filter write since the sampling reset can make one prediction miss: bit 0 sticky (fpga/al3/README.md section 8)
  if(mock.enc_written)
    mock.enc.last33 |= EH_33_FAILED;
  mock.enc.flags |= PC_ENCF_READ;
  return mock.enc.last33;
}

void pc_hal_enc_note(uint8_t why, const eh_note *n)
{
  mock.enc_notes++;
  mock.enc_last_why  = why;
  mock.enc_last_note = *n;
  mock.enc.checked++;
  mock.enc.bad += n->first;

  if((why == EH_WHY_DATA) && (mock.enc.mode == EH_MODE_FLAG))
    mock.enc.replaced++;

  if(!n->bad)
    mock.enc.flags &= (uint8_t)~PC_ENCF_GARBLED;

  if(n->done)
  {
    mock.enc_events++;

    if(n->ok)
      mock.enc.recovered++;
    else
      mock.enc.flags |= PC_ENCF_GARBLED;
  }
}

uint32_t pc_hal_event_log(uint8_t *dst, uint32_t max, uint32_t *total)
{
  uint32_t i, k = (max < 3) ? max : 3;

  for(i=0;i<k;i++)
  {
    memset(dst + 8 * i, 0, 8);
    pc_put_u32(dst + 8 * i, 100 + i);
    dst[8 * i + 4] = (uint8_t)(1 + i);
    dst[8 * i + 5] = 0xA0;
    pc_put_u16(dst + 8 * i + 6, 0x1234);
  }

  *total = 77;
  return k;
}

int mock_snap_rearms;

uint32_t pc_hal_event_bus(uint8_t *dst, uint32_t *total)
{
  memset(dst, 0, 8);
  pc_put_u32(dst, 120);
  dst[4] = 13;
  dst[5] = 0;
  pc_put_u16(dst + 6, 0x1814);
  *total = 9;
  return 1;
}

int32_t pc_hal_event_snapshot(uint8_t *dst, uint32_t *reset_ms, int rearm)
{
  mock_snap_rearms += rearm ? 1 : 0;
  memset(dst, 0, 16);
  pc_put_u32(dst, 90);
  dst[4] = 5;
  pc_put_u32(dst + 8, 95);
  dst[12] = 1;
  *reset_ms = 95;
  return 2;
}

uint32_t pc_hal_sd_sectors(void) { return mock.sd_sectors; }

int pc_hal_sd_read(uint32_t sector, uint32_t count, uint8_t *dst)
{
  assert(((uintptr_t)dst & 3) == 0);

  assert(mock.sd_sectors <= MOCK_SD_MAX_SECTORS);

  if((sector > mock.sd_sectors) || (count > mock.sd_sectors - sector))
    return -4;

  memcpy(dst, mock_sd + sector * 512, count * 512);
  mock.sd_reads++;
  return 0;
}

int pc_hal_sd_write(uint32_t sector, uint32_t count, const uint8_t *src)
{
  if(mock.sd_fail_write)
    return mock.sd_fail_write;

  assert(mock.sd_sectors <= MOCK_SD_MAX_SECTORS);

  if((sector > mock.sd_sectors) || (count > mock.sd_sectors - sector))
    return -4;

  memcpy(mock_sd + sector * 512, src, count * 512);

  if(mock.sd_corrupt)
    mock_sd[sector * 512 + 100] ^= 0x10;

  mock.sd_writes++;
  return 0;
}

uint8_t *pc_hal_sd_stage(uint32_t *capacity)
{
  *capacity = sizeof(mock_stage);
  return mock_stage;
}

//----------------------------------------------------------------------------------------------------------------------------------
//D4 logger: the log behind pc_hal_log_* (mock_hal.h). Words are appended by the test (mock_log_feed), byte k of word w is
//(w * 7 + k) & 0xFF; start answers mock_log.start_rc
mock_log_state mock_log;
static uint8_t mock_log_mem[1u << 16];

void mock_log_reset(void)
{
  memset(&mock_log, 0, sizeof(mock_log));
}

int pc_hal_log_start(uint8_t ch_mask, uint8_t format, uint32_t divider, const pc_decim_cfg *dc, uint64_t limit)
{
  uint8_t nch = (uint8_t)((ch_mask & 1) + ((ch_mask >> 1) & 1));
  uint8_t bpw = (uint8_t)(nch * ((format == FPGA_LOG_F_HIGH) ? 1 : 2));

  mock_log.starts++;
  mock_log.ch_mask = ch_mask;
  mock_log.format  = format;
  mock_log.divider = divider;
  mock_log.dc      = *dc;
  mock_log.limit   = limit;
  mock_log.next    = 0;
  mock_log.gaps    = 0;
  mock_log.flags   = 0;
  mock_log.ms0     = mock.now;
  pc_logring_reset(&mock_log.ring, mock_log_mem, sizeof(mock_log_mem), bpw);
  mock_log.state   = (mock_log.start_rc == 0) ? FPGA_LOG_RUNNING : FPGA_LOG_ERROR;
  mock_log.ms1     = mock.now;
  return mock_log.start_rc;
}

void pc_hal_log_stop(uint8_t state)
{
  mock_log.stops++;
  mock_log.stop_state = state;

  if(mock_log.state == FPGA_LOG_RUNNING)
  {
    mock_log.state = state;
    mock_log.ms1   = mock.now;
  }
}

void pc_hal_log_info(pc_hw_log *l)
{
  memset(l, 0, sizeof(*l));
  l->state      = mock_log.state;
  l->ch_mask    = mock_log.ch_mask;
  l->format     = mock_log.format;
  l->flags      = mock_log.flags;
  l->produced   = mock_log.ring.wr;
  l->sent       = mock_log.ring.rd;
  l->gaps       = mock_log.gaps;
  l->ring_bytes = PC_LOG_RING_BYTES;
  l->ms         = ((mock_log.state == FPGA_LOG_RUNNING) ? mock.now : mock_log.ms1) - mock_log.ms0;
}

uint32_t pc_hal_log_read(uint8_t *dst, uint32_t max, uint64_t *word, uint8_t *flags)
{
  mock_log.reads++;
  return pc_logring_read(&mock_log.ring, dst, max, word, flags);
}

void mock_log_feed(uint32_t words, uint64_t skip, uint8_t flags)
{
  uint32_t room, i, k, bpw = mock_log.ring.bpw;
  uint8_t *p;

  if(skip)
  {
    mock_log.next += skip;
    mock_log.gaps++;
    mock_log.flags |= FPGA_LOG_FL_LAP;
    flags |= PC_LOG_CF_GAP;
  }

  p = pc_logring_wptr(&mock_log.ring, mock_log.next, flags, &room);
  assert(room >= words);

  for(i=0;i<words;i++)
    for(k=0;k<bpw;k++)
      p[i * bpw + k] = (uint8_t)((mock_log.next + i) * 7 + k);

  pc_logring_commit(&mock_log.ring, words, mock_log.next, flags);
  mock_log.next += words;
}
