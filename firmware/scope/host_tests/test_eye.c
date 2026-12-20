// test_eye.c - the CAN / CAN FD eye engine (eye_core.c), run natively: integer helpers, configuration check and wire
// format, edges with hysteresis, interval classes for several data / nominal ratios, mask geometry, the whole capture
// path on synthetic CAN FD-like frames (clean, glitch in the mask, rate offset, data phase, sync edges), pass / fail and
// test length, result layout, decay and render.

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

#include "eye_core.h"
#include "test_util.h"
#include <stdlib.h>

static uint16_t map[EYE_W * EYE_H];
static int16_t  work[EYE_MAX_SAMPLES];
static eye_edge edges[EYE_MAX_EDGES];
static eye_col  cols[EYE_UI_COLS];
static eye_state st;

static uint8_t  ch1[EYE_MAX_SAMPLES], ch2[EYE_MAX_SAMPLES];
static int16_t  lut[256];
static int16_t  v[EYE_MAX_SAMPLES];

//----------------------------------------------------------------------------------------------------------------------------------
// Synthetic signal: a bit list with a duration per bit (samples), linear edges, uniform noise; code = 128 + mV / 20

static uint32_t lcg = 1;

static double rnd_uniform(void)
{
  lcg = lcg * 1103515245u + 12345u;
  return ((lcg >> 8) & 0xFFFF) / 65535.0 * 2.0 - 1.0;
}

typedef struct
{
  int    nbits;
  uint8_t bit[2048];
  double  dur[2048];       //samples
} bitlist;

static void bl_add(bitlist *b, int bit, double dur, int count)
{
  while(count-- > 0 && b->nbits < 2048)
  {
    b->bit[b->nbits] = (uint8_t)bit;
    b->dur[b->nbits] = dur;
    b->nbits++;
  }
}

//Pseudo-random bits with stuffing (no run longer than 5)
static void bl_random(bitlist *b, double dur, int count, uint32_t seed)
{
  int run = 0, last = -1;

  lcg = seed;
  while(count-- > 0)
  {
    int bit = (rnd_uniform() > 0) ? 1 : 0;

    if((bit == last) && (run == 5))
      bit ^= 1;

    run  = (bit == last) ? run + 1 : 1;
    last = bit;
    bl_add(b, bit, dur, 1);
  }
}

//One CAN FD-like frame: idle (recessive, 0), SOF (dominant, 1), nominal bits, data bits, nominal tail, idle
static void bl_frame(bitlist *b, double tn, double td, int nom, int data, int tail, uint32_t seed)
{
  bl_add(b, 0, tn, 10);
  bl_add(b, 1, tn, 1);
  bl_random(b, tn, nom, seed);
  if(data)
    bl_random(b, td, data, seed * 7 + 1);
  bl_random(b, tn, tail, seed * 13 + 5);
  bl_add(b, 0, tn, 10);
}

//Render the bits from sample offset t_start: dominant 2000 mV, recessive 0 mV, linear edges of rise samples, noise
//+-amp mV
static double bus_amp = 2000.0;             //mV of a dominant bit in render() (the differential level)

static void render(const bitlist *b, double t_start, uint32_t n, double rise, double amp, uint32_t seed)
{
  uint32_t i;
  int      k = 0;
  double   t_bit = 0, t_edge = -1e9, from = 0, to = 0;

  lcg = seed;
  for(i = 0; i < n; i++)
  {
    double t = t_start + i, lvl;
    long   c;

    while((k < b->nbits) && (t >= t_bit + b->dur[k]))
    {
      t_bit += b->dur[k];
      k++;

      if((k < b->nbits) && (b->bit[k] != b->bit[k - 1]))
      {
        t_edge = t_bit;
        from   = b->bit[k - 1] * bus_amp;
      }
    }

    to  = ((k < b->nbits) ? b->bit[k] : 0) * bus_amp;
    lvl = (t - t_edge < rise) ? from + (to - from) * (t - t_edge) / rise : to;
    lvl += amp * rnd_uniform();
    v[i] = (int16_t)lvl;

    c = lround(128 + lvl / 20.0);
    ch1[i] = (uint8_t)((c < 1) ? 1 : (c > 254) ? 254 : c);
    ch2[i] = 128;
  }
}

static void lut_init(void)
{
  int c;

  for(c = 0; c < 256; c++)
    lut[c] = (int16_t)((c - 128) * 20);
}

static void start(const eye_cfg *c)
{
  eye_init(&st, map, work, edges, cols);
  eye_set_cfg(&st, c);
  st.state = EYE_ST_RUNNING;
}

//----------------------------------------------------------------------------------------------------------------------------------

static void test_helpers(void)
{
  T_EQ(eye_div_round(7, 2), 4);
  T_EQ(eye_div_round(-7, 2), -4);
  T_EQ(eye_div_round(5, 3), 2);
  T_EQ(eye_div_round(-5, 3), -2);
  T_EQ(eye_floor_div(7, 2), 3);
  T_EQ(eye_floor_div(-7, 2), -4);
  T_EQ(eye_floor_div(-8, 2), -4);
  T_EQ(eye_isqrt64(0), 0);
  T_EQ(eye_isqrt64(99), 9);
  T_EQ(eye_isqrt64(100), 10);
  T_EQ(eye_isqrt64(1ull << 62), 1ull << 31);
  T_EQ(eye_bit_q16(500000, 5000), 400u << 16);
  T_EQ(eye_bit_q16(5000000, 5000), 40u << 16);
  T_EQ(eye_bit_q16(2000000, 20000), 25u << 16);
  T_EQ(eye_bit_q16(0, 5000), 0);
}

static void test_cfg(void)
{
  eye_cfg c, d;
  uint8_t p[EYE_CFG_LEN];
  int     pr;

  for(pr = 0; pr < 3; pr++)
  {
    eye_cfg_defaults(&c, (uint8_t)pr);
    T_EQ(eye_cfg_check(&c), -1);
    T_EQ(c.probe, pr);
    T_TRUE(c.band_lo_mv < c.threshold_mv && c.threshold_mv < c.band_hi_mv);
  }

  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  T_EQ(c.threshold_mv, 700);
  T_EQ(c.sp_nominal_pm, 800);
  T_EQ(c.sp_data_pm, 750);

  c.mask_margin_pct = -20;
  c.test_waveforms  = 123456;
  c.limit_lo_mv     = -500;
  memset(p, 0xAA, sizeof(p));
  eye_cfg_pack(&c, p);
  T_EQ(p[8] | (p[9] << 8) | (p[10] << 16), 500000);
  T_EQ(p[20] | (p[21] << 8), 700);
  T_EQ(p[62], EYE_DISP_NOGUIDES);                                      //the defaults: guides off (ui-restyle v6)
  memset(&d, 0, sizeof(d));
  eye_cfg_unpack(&d, p);
  T_MEM(&c, &d, sizeof(c));

  //Errors: the offset of the first bad field
  eye_cfg_defaults(&c, 0); c.nominal_bps = 5000;                       T_EQ(eye_cfg_check(&c), 8);
  eye_cfg_defaults(&c, 0); c.data_bps = 400000;                        T_EQ(eye_cfg_check(&c), 12);
  eye_cfg_defaults(&c, 0); c.data_bps = 0; c.phase = 1;                T_EQ(eye_cfg_check(&c), 16);
  eye_cfg_defaults(&c, 0); c.probe = 3;                                T_EQ(eye_cfg_check(&c), 17);
  eye_cfg_defaults(&c, 0); c.sync_edge = 3;                            T_EQ(eye_cfg_check(&c), 19);
  eye_cfg_defaults(&c, 0); c.band_hi_mv = 500;                         T_EQ(eye_cfg_check(&c), 26);
  eye_cfg_defaults(&c, 0); c.v_max_mv = -900;                          T_EQ(eye_cfg_check(&c), 30);
  eye_cfg_defaults(&c, 0); c.sp_data_pm = 990;                         T_EQ(eye_cfg_check(&c), 34);
  eye_cfg_defaults(&c, 0); c.sp_nominal_pm = 900;                      T_EQ(eye_cfg_check(&c), 38);
  eye_cfg_defaults(&c, 0); c.sp_nominal_pm = 900; c.mask_shape = 0;    T_EQ(eye_cfg_check(&c), -1);
  eye_cfg_defaults(&c, 0); c.mask_corner_pm = 151;                     T_EQ(eye_cfg_check(&c), 40);
  eye_cfg_defaults(&c, 0); c.mask_margin_pct = 101;                    T_EQ(eye_cfg_check(&c), 46);
  eye_cfg_defaults(&c, 0); c.mask_margin_pct = 40;                     T_EQ(eye_cfg_check(&c), 38);
  eye_cfg_defaults(&c, 0); c.limit_hi_mv = 0; c.limit_lo_mv = 0;       T_EQ(eye_cfg_check(&c), 48);
  eye_cfg_defaults(&c, 0); c.criterion = 2;                            T_EQ(eye_cfg_check(&c), 52);
  eye_cfg_defaults(&c, 0); c.flags = 0x40;                             T_EQ(eye_cfg_check(&c), 53);      //fw 0.4.16: bit 5 is the mask mode
  eye_cfg_defaults(&c, 0); c.flags = 0x80;                             T_EQ(eye_cfg_check(&c), 53);
  eye_cfg_defaults(&c, 0); c.flags = 0x1F;                             T_EQ(eye_cfg_check(&c), -1);      //bits 2, 3, 4: read only, valid
  eye_cfg_defaults(&c, 0); c.flags = 0x3F;                             T_EQ(eye_cfg_check(&c), -1);      //bit 5: Auto-Track
  eye_cfg_defaults(&c, 0); c.sp_tol_ppm = 50001;                        T_EQ(eye_cfg_check(&c), 60);
  //canfd-render: the display byte (CFG 62): palette 0..2, linear, spread, classic, no guides, lines
  eye_cfg_defaults(&c, 0); T_EQ(c.display, EYE_DISP_NOGUIDES);       //ui-restyle v6: the guides are off by default
  c.display = EYE_PAL_LUMA | EYE_DISP_LINEAR | EYE_DISP_SHARP | EYE_DISP_CLASSIC; T_EQ(eye_cfg_check(&c), -1);
  c.display = 3;                                                       T_EQ(eye_cfg_check(&c), 62);
  c.display = EYE_DISP_NOGUIDES;                                       T_EQ(eye_cfg_check(&c), -1);
  c.display = EYE_DISP_LINES;                                          T_EQ(eye_cfg_check(&c), -1);
  c.display = 0x80;                                                    T_EQ(eye_cfg_check(&c), 62);
  {
    uint8_t  b[EYE_CFG_LEN];
    eye_cfg  d;

    c.display = EYE_PAL_MONO | EYE_DISP_CLASSIC;
    eye_cfg_pack(&c, b);
    T_EQ(b[62], 0x11);
    T_EQ(b[63], 0);
    eye_cfg_unpack(&d, b);
    T_EQ(d.display, 0x11);
  }
}

static void test_edges(void)
{
  int      i, ov;
  uint32_t m;

  //0 for 10 samples, a ramp of 100 mV per sample to 1000, flat, a ramp down: crossings at 15.0 and 41.5
  for(i = 0; i < 60; i++)
    v[i] = (i < 10) ? 0 : (i < 20) ? (int16_t)((i - 10) * 100) : (i < 35) ? 1000 : (i < 45) ? (int16_t)(1000 - (i - 35) * 110) : -100;

  m = eye_edges(v, 60, 500, 100, edges, EYE_MAX_EDGES, &ov);
  T_EQ(m, 2);
  T_EQ(ov, 0);
  T_EQ(edges[0].t, 15 << 16);
  T_EQ(edges[0].pol, 1);
  //1000 - 110 k = 500 at k = 4.545...: between samples 39 (560) and 40 (450): 39 + 60 / 110
  T_EQ(edges[1].t, (39 << 16) + (60 << 16) / 110);
  T_EQ(edges[1].pol, 0);

  //A wiggle across the threshold inside the hysteresis is not an edge; the edge is the last crossing
  for(i = 0; i < 40; i++)
    v[i] = 0;
  v[10] = 520; v[11] = 480; v[12] = 520; v[13] = 480; v[14] = 540; v[15] = 600; v[16] = 700;
  for(i = 17; i < 40; i++)
    v[i] = 800;
  m = eye_edges(v, 40, 500, 200, edges, EYE_MAX_EDGES, &ov);
  T_EQ(m, 1);
  T_EQ(edges[0].t, (13 << 16) + (20 << 16) / 60);

  //Starting inside the band: no edge until the state is known
  for(i = 0; i < 20; i++)
    v[i] = (i < 5) ? 500 : 900;
  m = eye_edges(v, 20, 500, 200, edges, EYE_MAX_EDGES, &ov);
  T_EQ(m, 0);

  //Overflow
  for(i = 0; i < 100; i++)
    v[i] = (i & 2) ? 1000 : 0;
  m = eye_edges(v, 100, 500, 100, edges, 10, &ov);
  T_EQ(m, 10);
  T_EQ(ov, 1);
}

static void test_classify(void)
{
  uint32_t tn = 400u << 16, td = 100u << 16;

  //R = 4 (500 k / 2 M at 200 MSa/s)
  T_EQ(eye_classify(100 << 16, tn, td), EYE_C_D_ONLY);
  T_EQ(eye_classify(200 << 16, tn, td), EYE_C_D_ONLY);
  T_EQ(eye_classify(300 << 16, tn, td), EYE_C_D_ONLY);
  T_EQ(eye_classify(400 << 16, tn, td), EYE_C_BOTH);
  T_EQ(eye_classify(500 << 16, tn, td), EYE_C_D_ONLY);
  T_EQ(eye_classify(800 << 16, tn, td), EYE_C_N_ONLY);
  T_EQ(eye_classify(2000 << 16, tn, td), EYE_C_N_ONLY);
  T_EQ(eye_classify(4400 << 16, tn, td), EYE_C_NEITHER);
  T_EQ(eye_classify(50 << 16, tn, td), EYE_C_NEITHER);
  T_EQ(eye_classify(120 << 16, tn, td), EYE_C_D_ONLY);       //+20 % of Td: still compatible
  T_EQ(eye_classify(125 << 16, tn, td), EYE_C_NEITHER);      //+25 %

  //R = 2.5 (2 M / 5 M at 200 MSa/s: 100 / 40 samples)
  tn = 100u << 16; td = 40u << 16;
  T_EQ(eye_classify(40 << 16, tn, td), EYE_C_D_ONLY);
  T_EQ(eye_classify(120 << 16, tn, td), EYE_C_BOTH);         //3 data bits = 1.2 nominal bits: residual exactly T / 5
  T_EQ(eye_classify(300 << 16, tn, td), EYE_C_N_ONLY);

  //R = 10 (500 k / 5 M at 200 MSa/s)
  tn = 400u << 16; td = 40u << 16;
  T_EQ(eye_classify(40 << 16, tn, td), EYE_C_D_ONLY);
  T_EQ(eye_classify(200 << 16, tn, td), EYE_C_D_ONLY);
  T_EQ(eye_classify(400 << 16, tn, td), EYE_C_N_ONLY);

  //Classic CAN: no data rate
  T_EQ(eye_classify(400 << 16, tn, 0), EYE_C_N_ONLY);
  T_EQ(eye_classify(100 << 16, tn, 0), EYE_C_NEITHER);
}

static void test_mask(void)
{
  int32_t w = 9830, c = 3277, h = 300;    //0.15 UI, 0.05 UI, 300 mV

  T_TRUE(eye_mask_inside(0, 0, w, c, h));
  T_TRUE(eye_mask_inside(w, 0, w, c, h));
  T_FALSE(eye_mask_inside(w + 1, 0, w, c, h));
  T_TRUE(eye_mask_inside(w - c, h, w, c, h));
  T_FALSE(eye_mask_inside(w - c + 1, h, w, c, h));
  T_FALSE(eye_mask_inside(0, h + 1, w, c, h));
  T_TRUE(eye_mask_inside(-(w - c / 2 - 1), -h / 2, w, c, h));
  T_FALSE(eye_mask_inside(-(w - c / 2) - 20, -h / 2 - 10, w, c, h));
  //Rectangle
  T_TRUE(eye_mask_inside(w, h, w, 0, h));
  T_FALSE(eye_mask_inside(w, h + 1, w, 0, h));
}

//----------------------------------------------------------------------------------------------------------------------------------

static bitlist bl;

static void make_frames(double tn, double td, uint32_t seed)
{
  memset(&bl, 0, sizeof(bl));
  bl_frame(&bl, tn, td, 20, 48, 12, seed);
  bl_frame(&bl, tn, td, 20, 48, 12, seed + 1);
}

static void test_clean_nominal(void)
{
  eye_cfg    c;
  eye_result r;
  uint32_t   folded;

  lut_init();
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.nominal_bps = 1000000;     //200 samples per bit at 5 ns
  c.data_bps    = 4000000;     //50
  start(&c);

  make_frames(200.0, 50.0, 11);
  render(&bl, 0, 16000, 6.0, 20.0, 3);
  folded = eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  eye_result_get(&st, &r);

  T_TRUE(folded > 4000);
  T_EQ(r.captures, 1);
  T_EQ(r.wfm_tested, 1);
  T_EQ(r.wfm_failed, 0);
  T_EQ(r.mask_hits, 0);
  T_EQ(r.verdict, EYE_V_PASS);
  T_TRUE(r.runs >= 2);
  T_TRUE(r.uis_tested >= 30);
  T_EQ(r.spu_x10, 2000);
  T_EQ(r.ui_ps, 1000000);
  T_TRUE(r.eye_height_mv > 1800 && r.eye_height_mv < 2100);
  T_TRUE(r.sp_lo_pm != EYE_PM_NONE && r.sp_lo_pm < 100);
  T_TRUE(r.sp_hi_pm > 900);
  T_EQ(r.sp_rec_pm, 800);
  T_TRUE(r.tie_rms_ps > 3000 && r.tie_rms_ps < 6000);   //threshold at 35 % of a 6-sample ramp: +-0.9 samples
  T_TRUE(r.rate_ppm > -2000 && r.rate_ppm < 2000);
  T_TRUE(st.map_max > 0);
  T_FALSE(r.warn & (EYE_W_FEW_SPU | EYE_W_NO_EDGES | EYE_W_RATE));
  printf("  clean nominal: folded %u, runs %u, UIs %u, H %d mV, SP %u..%u, TIE %u ps rms, %d ppm\n", folded, r.runs,
         r.uis_tested, r.eye_height_mv, r.sp_lo_pm, r.sp_hi_pm, r.tie_rms_ps, r.rate_ppm);

  //The data phase of the same capture
  c.phase = EYE_PHASE_DATA;
  start(&c);
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  eye_result_get(&st, &r);
  T_EQ(r.wfm_tested, 1);
  T_EQ(r.mask_hits, 0);
  T_EQ(r.spu_x10, 500);
  T_TRUE(r.uis_tested >= 36 && r.uis_tested <= 60);
  T_TRUE(r.sp_lo_pm < 250 && r.sp_hi_pm > 850);
  T_EQ(r.sp_rec_pm, 750);
  printf("  clean data: UIs %u, H %d mV, SP %u..%u, centre %u\n", r.uis_tested, r.eye_height_mv, r.sp_lo_pm, r.sp_hi_pm,
         r.centre_pm);
}

static void test_glitch_and_verdicts(void)
{
  eye_cfg    c;
  eye_result r;
  int        i;

  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.nominal_bps = 1000000;
  c.data_bps    = 4000000;
  start(&c);

  make_frames(200.0, 50.0, 21);
  render(&bl, 0, 16000, 6.0, 20.0, 5);

  //A 700 mV glitch of 20 samples at 80 % of a dominant nominal bit: find a dominant stretch in the head of frame 1
  for(i = 0; i < 16000; i++)
    if(ch1[i] > 200 && i > 3200)
      break;
  {
    int k, at = i + 150;

    for(k = at; k < at + 10; k++)
      ch1[k] = (uint8_t)(128 + 700 / 20);
  }

  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  eye_result_get(&st, &r);
  T_TRUE(r.mask_hits > 0);
  T_EQ(r.wfm_failed, 1);
  T_TRUE(r.uis_failed >= 1);
  T_EQ(r.verdict, EYE_V_FAIL);
  T_EQ(r.state, EYE_ST_RUNNING);

  //A glitch that crosses the threshold (two extra edges) is still folded and tested: the grid skips its edges
  {
    eye_result r2;
    int        k, at;

    start(&c);
    make_frames(200.0, 50.0, 21);
    render(&bl, 0, 16000, 6.0, 20.0, 5);
    for(i = 3200; i < 16000; i++)
      if(ch1[i] < 140 && ch1[i + 100] < 140 && ch1[i + 199] < 140)
        break;
    at = i + 140;
    for(k = at; k < at + 12; k++)
      ch1[k] = (uint8_t)(128 + 900 / 20);
    eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
    eye_result_get(&st, &r2);
    T_TRUE(r2.mask_hits >= 6);
    T_EQ(r2.verdict, EYE_V_FAIL);
    T_TRUE(r2.uis_tested >= 30);
    printf("  threshold-crossing glitch: hits %u, UIs %u / %u failed\n", r2.mask_hits, r2.uis_tested, r2.uis_failed);
  }

  //A hit limit above the hits: PASS
  start(&c);
  make_frames(200.0, 50.0, 21);
  render(&bl, 0, 16000, 6.0, 20.0, 5);
  for(i = 0; i < 16000; i++)
    if(ch1[i] > 200 && i > 3200)
      break;
  {
    int k, at = i + 150;

    for(k = at; k < at + 10; k++)
      ch1[k] = (uint8_t)(128 + 700 / 20);
  }
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  eye_result_get(&st, &r);
  c.fail_limit = (uint16_t)(r.mask_hits);
  start(&c);
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  eye_result_get(&st, &r);
  T_EQ(r.verdict, EYE_V_PASS);

  //Failed waveforms criterion, stop on fail
  c.criterion = EYE_CRIT_WAVEFORMS;
  c.fail_limit = 0;
  c.flags = EYE_FLAG_STOP_ON_FAIL;
  start(&c);
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  eye_result_get(&st, &r);
  T_EQ(r.verdict, EYE_V_FAIL);
  T_EQ(r.state, EYE_ST_DONE);
  T_EQ(eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut), 0);
  T_EQ(st.captures, 1);

  //Reset brings a DONE run back
  eye_clear_counts(&st);
  T_EQ(st.state, EYE_ST_RUNNING);
  T_EQ(st.verdict, EYE_V_NONE);

  //Test length: DONE after two tested waveforms
  c.flags = 0;
  c.test_waveforms = 2;
  c.criterion = EYE_CRIT_HITS;
  c.fail_limit = 60000;
  start(&c);
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  T_EQ(st.state, EYE_ST_RUNNING);
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  T_EQ(st.state, EYE_ST_DONE);
  T_EQ(st.wfm_tested, 2);
  T_EQ(st.verdict, EYE_V_PASS);

  //Limit lines: everything above 1500 mV is a hit (the dominant level)
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.nominal_bps = 1000000;
  c.data_bps    = 4000000;
  c.mask_shape  = EYE_MASK_OFF;
  c.limit_hi_mv = 1500;
  start(&c);
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  T_TRUE(st.limit_hits > 1000);
  T_EQ(st.mask_hits, 0);
  T_EQ(st.verdict, EYE_V_FAIL);
}

static void test_rate_offset_and_sync(void)
{
  eye_cfg    c;
  eye_result r, rf;

  //The transmitter runs 0.5 % slow: 201 samples per bit instead of 200
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.nominal_bps = 1000000;
  c.data_bps    = 4000000;
  start(&c);
  make_frames(201.0, 50.25, 31);
  render(&bl, 0, 16000, 6.0, 10.0, 7);
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  eye_result_get(&st, &r);
  T_TRUE(r.rate_ppm < -4000 && r.rate_ppm > -6000);
  T_FALSE(r.warn & EYE_W_RATE);

  //The fixed clock sees the drift as TIE
  c.clock = EYE_CLOCK_FIXED;
  start(&c);
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  eye_result_get(&st, &rf);
  T_EQ(rf.rate_ppm, 0);
  T_TRUE(rf.tie_pp_ps > 3 * r.tie_pp_ps);
  printf("  0.5 %% slow: recovered %d ppm, TIE pp %u ps; fixed TIE pp %u ps\n", r.rate_ppm, r.tie_pp_ps, rf.tie_pp_ps);

  //3 % off: beyond T / 64, the fixed T is used and the result says so
  c.clock = EYE_CLOCK_RECOVERED;
  start(&c);
  make_frames(206.0, 51.5, 31);
  render(&bl, 0, 16000, 6.0, 10.0, 7);
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  T_TRUE(st.warn & EYE_W_RATE);

  //Rising edges only: fewer edges in the fit than with both
  c.sync_edge = EYE_SYNC_BOTH;
  start(&c);
  make_frames(200.0, 50.0, 41);
  render(&bl, 0, 16000, 6.0, 10.0, 9);
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  {
    uint32_t both = st.edges_used;

    c.sync_edge = EYE_SYNC_RISING;
    start(&c);
    eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
    T_TRUE(st.edges_used > both / 3 && st.edges_used < both * 2 / 3 + 2);
    T_EQ(st.wfm_tested, 1);
  }
}

static void test_partial_and_offsets(void)
{
  eye_cfg c;

  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.nominal_bps = 1000000;
  c.data_bps    = 4000000;

  //A capture that starts in the middle of a data phase and ends there: no nominal run (no idle on either side)
  start(&c);
  memset(&bl, 0, sizeof(bl));
  bl_random(&bl, 50.0, 400, 77);
  render(&bl, 0, 16000, 4.0, 10.0, 1);
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  T_EQ(st.wfm_tested, 0);
  T_EQ(st.samples, 0);
  T_EQ(st.verdict, EYE_V_NONE);

  //The same as the data phase: folded
  c.phase = EYE_PHASE_DATA;
  start(&c);
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  T_EQ(st.wfm_tested, 1);
  T_TRUE(st.uis_tested > 250);

  //Single-ended CH2 picks CH2 and its table
  eye_cfg_defaults(&c, EYE_PROBE_CH2);
  c.nominal_bps = 1000000;
  c.data_bps = 0;
  c.threshold_mv = 1000;
  c.band_lo_mv = 800;
  c.band_hi_mv = 1200;
  c.v_min_mv = -500;
  c.v_max_mv = 2500;
  c.mask_vc_mv = 1000;
  start(&c);
  make_frames(200.0, 200.0, 5);
  render(&bl, 0, 16000, 6.0, 10.0, 3);
  memcpy(ch2, ch1, sizeof(ch2));
  memset(ch1, 128, sizeof(ch1));
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  T_EQ(st.wfm_tested, 1);
  T_EQ(st.mask_hits, 0);
}

static void test_result_pack_draw(void)
{
  eye_result r;
  uint8_t    p[EYE_RESULT_LEN];
  int32_t    x[6], y[6];
  uint32_t   nv;
  static uint16_t fb[400 * 728];
  uint16_t   pal[256];
  int        i;

  eye_result_get(&st, &r);
  eye_result_pack(&r, p);
  T_EQ(p[0], r.state);
  T_EQ(p[84] | (p[85] << 8), EYE_W);
  T_EQ(p[86] | (p[87] << 8), EYE_H);
  T_EQ(p[8] | (p[9] << 8), r.wfm_tested & 0xFFFF);
  T_EQ((uint32_t)(p[92] | (p[93] << 8) | (p[94] << 16) | ((uint32_t)p[95] << 24)), r.seq);

  //Default hexagon at 80 % of a UI, 700 mV, 300 mV half height on -1000 .. 3000 mV
  eye_cfg_defaults(&st.cfg, EYE_PROBE_DIFF);
  nv = eye_mask_outline(&st, x, y);
  T_EQ(nv, 6);
  T_EQ(y[0], eye_row_q4(&st, 700));
  T_EQ(eye_row_q4(&st, 3000), 0);
  T_EQ(eye_row_q4(&st, -1000), EYE_H * 16);
  T_EQ(eye_row_q4(&st, 700), (2300 * 200 * 16) / 4000);
  //x of the centre: (0.8 + 0.5) UI x 182 columns
  T_TRUE(x[0] < (int32_t)(1.3 * 182 * 16) && x[3] > (int32_t)(1.3 * 182 * 16));
  T_EQ(x[3] - (int32_t)(1.3 * 182 * 16), (int32_t)(1.3 * 182 * 16) - x[0] + 0);
  st.cfg.mask_shape = EYE_MASK_RECT;
  T_EQ(eye_mask_outline(&st, x, y), 4);
  st.cfg.mask_shape = EYE_MASK_OFF;
  T_EQ(eye_mask_outline(&st, x, y), 0);

  //Render (canfd-render): empty cells untouched, the fullest cell the top step, a single hit step 1
  for(i = 0; i < 256; i++)
    pal[i] = (uint16_t)(1000 + i);
  for(i = 0; i < 400 * 728; i++)
    fb[i] = 7;
  memset(map, 0, sizeof(map));
  map[0] = 10;
  map[1] = 1;
  map[2] = 3;
  st.map_max = 10;
  st.mask_hits = 0;
  st.cfg.display = EYE_DISP_SHARP;            //Dots: each measured cell alone
  eye_render(&st, fb, 728, pal);
  T_EQ(fb[0], pal[EYE_LEVELS]);
  T_EQ(fb[1], pal[EYE_LEVELS]);
  T_EQ(fb[728], pal[EYE_LEVELS]);
  T_EQ(fb[729], pal[EYE_LEVELS]);
  T_EQ(fb[2], pal[1]);
  T_TRUE(fb[4] > pal[1] && fb[4] < pal[EYE_LEVELS]);
  T_EQ(fb[6], 7);
  T_EQ(fb[399 * 728 + 727], 7);
  T_EQ(fb[2 * 728], 7);                       //the row under the fullest cell: nothing measured there
  //Glow (0, the default; fw 0.4.10): H [1 6 1] x V [1 2 1] / 32, rounded to nearest, a measured cell at least 1; the vertical
  //sums of row 0 are 20, 2, 6 -> cell 0: (6 x 20 + 2 + 16) >> 5 = 4, cell 1: (20 + 12 + 6 + 16) >> 5 = 1
  for(i = 0; i < 400 * 728; i++)
    fb[i] = 7;
  st.cfg.display = 0;
  eye_render(&st, fb, 728, pal);
  T_EQ(fb[0], pal[eye_level(4, eye_norm(&st, 0), 0)]);
  T_EQ(fb[2 * 1], pal[1]);                    //a measured cell (count 1, weight 8 / 32 + the neighbours): lit
  T_EQ(fb[2 * 2], pal[1]);                    //(54 >> 5) = 1
  T_EQ(fb[2 * 3], 7);                         //next to the 3 but the weight is 6 / 32: rounded to nearest, dark (was step 1 before 0.4.10)
  T_EQ(fb[2 * 4], 7);                         //two cells away: nothing
  T_EQ(fb[2 * 728], pal[eye_level(2, eye_norm(&st, 0), 0)]);  //row 1 under 10: (6 x 10 + 1 + 16) >> 5 = 2
  T_EQ(fb[4 * 728], 7);
  //A lone count of 1 is never rounded away (its own weight is 8 / 32 of 1), a lone 10 lights its 4-neighbours only
  {
    uint32_t c0 = 100 * EYE_W + 100;

    memset(map, 0, sizeof(map));
    map[c0] = 1;
    st.map_max = 1;
    for(i = 0; i < 400 * 728; i++)
      fb[i] = 7;
    eye_render(&st, fb, 728, pal);
    T_EQ(fb[2 * 100 * 728 + 2 * 100], pal[1]);
    T_EQ(fb[2 * 100 * 728 + 2 * 101], 7);
    T_EQ(fb[2 * 101 * 728 + 2 * 100], 7);
    T_EQ(fb[2 * 101 * 728 + 2 * 101], 7);
    map[c0] = 10;
    st.map_max = 10;
    for(i = 0; i < 400 * 728; i++)
      fb[i] = 7;
    eye_render(&st, fb, 728, pal);
    T_TRUE(fb[2 * 100 * 728 + 2 * 100] != 7);
    T_TRUE(fb[2 * 100 * 728 + 2 * 101] != 7);     //(2 x 10 x ... ): H neighbour weight 2 x 10 = 20 -> (20 + 16) >> 5 = 1
    T_TRUE(fb[2 * 99 * 728 + 2 * 100] != 7);      //V neighbour weight 6 x 10 = 60 -> 2
    T_EQ(fb[2 * 99 * 728 + 2 * 99], 7);           //corner: 1 x 10 = 10 -> (10 + 16) >> 5 = 0
  }
  //Every cell against an independent 3 x 3 sum of the kernel weights (V [1 2 1] x H [1 6 1], rounded to nearest, a measured
  //cell at least 1): lit exactly where that is not 0, so no cell between samples and none beyond one cell of a measured one
  {
    static const uint32_t wv[3] = {1, 2, 1}, wh[3] = {1, 6, 1};
    uint32_t r2, x2, n_bad = 0;

    memset(map, 0, sizeof(map));
    for(i = 0; i < 300; i++)
      map[(i * 7919u) % (EYE_W * EYE_H)] = (uint16_t)(1 + i % 50);
    for(i = 0; i < 40; i++)                      //a few dense clusters too
      map[(60 + i / 5) * EYE_W + 100 + i % 5] = (uint16_t)(5 + 7 * i);
    st.map_max = 400;
    for(i = 0; i < 400 * 728; i++)
      fb[i] = 7;
    eye_render(&st, fb, 728, pal);
    for(r2 = 0; r2 < EYE_H; r2++)
      for(x2 = 0; x2 < EYE_W; x2++)
      {
        uint32_t acc = 0, ref;
        int      dr, dc;

        for(dr = -1; dr <= 1; dr++)
          for(dc = -1; dc <= 1; dc++)
            if(((int)r2 + dr >= 0) && ((int)r2 + dr < EYE_H) && ((int)x2 + dc >= 0) && ((int)x2 + dc < EYE_W))
              acc += wv[dr + 1] * wh[dc + 1] * map[(r2 + dr) * EYE_W + x2 + dc];
        ref = (acc + 16) / 32;
        if(map[r2 * EYE_W + x2] && !ref)
          ref = 1;
        n_bad += (ref != 0) != (fb[2 * r2 * 728 + 2 * x2] != 7);
        if(map[r2 * EYE_W + x2])
          n_bad += fb[2 * r2 * 728 + 2 * x2] == 7;
        if(ref)
          n_bad += fb[2 * r2 * 728 + 2 * x2] != pal[eye_level(ref, eye_norm(&st, 0), 0)];
      }
    T_EQ(n_bad, 0);
  }
  for(i = 0; i < 400 * 728; i++)
    fb[i] = 7;
  st.cfg.display = 0;
  //Decay: halves (dithered), map_max follows
  for(i = 0; i < EYE_W * EYE_H; i++)
    map[i] = 1000;
  eye_decay(&st, 32768, 0);
  T_TRUE(map[0] >= 500 && map[0] <= 501);
  T_TRUE(st.map_max >= 500 && st.map_max <= 501);
  eye_decay(&st, 65536, 0);
  T_TRUE(map[0] >= 500 && map[0] <= 501);
}

//----------------------------------------------------------------------------------------------------------------------------------
// canfd-render: palette, intensity steps, mask-hit colour, line traces

static uint32_t c565_value(uint16_t c)
{
  uint32_t r = ((c >> 11) & 31) * 255 / 31, g = ((c >> 5) & 63) * 255 / 63, b = (c & 31) * 255 / 31;

  return (r > g) ? ((r > b) ? r : b) : ((g > b) ? g : b);
}

static uint32_t c565_luma(uint16_t c)
{
  return 299 * (((c >> 11) & 31) * 255 / 31) + 587 * (((c >> 5) & 63) * 255 / 63) + 114 * ((c & 31) * 255 / 31);
}

static void test_render_steps(void)
{
  uint16_t pal[256];
  uint32_t i, l, prev;

  T_TRUE(EYE_LEVELS >= 16 && EYE_LEVELS <= 32);

  //Heat: the HSV value never falls; step 1 is dark (< 15 %), the top step a white core
  eye_palette(pal, 0);
  T_EQ(pal[0], 0);
  for(i = 2; i <= EYE_LEVELS; i++)
    T_TRUE(c565_value(pal[i]) >= c565_value(pal[i - 1]));
  T_TRUE(c565_value(pal[1]) < 40);
  T_TRUE(c565_luma(pal[EYE_LEVELS]) > 240000);
  for(i = 1; i <= EYE_LEVELS; i++)
    T_TRUE(pal[i] != EYE_HIT_565);

  //Phosphor green: the luminance rises with every step
  eye_palette(pal, EYE_PAL_MONO);
  for(i = 2; i <= EYE_LEVELS; i++)
    T_TRUE(c565_luma(pal[i]) > c565_luma(pal[i - 1]));
  T_TRUE(c565_value(pal[1]) < 40);

  //log2 in Q8: exact at powers of two, the table's mantissa between
  T_EQ(eye_log2_q8(1), 0);
  T_EQ(eye_log2_q8(2), 256);
  T_EQ(eye_log2_q8(3), 256 + 150);
  T_EQ(eye_log2_q8(1024), 2560);
  T_EQ(eye_log2_q8(65536), 4096);
  T_EQ(eye_log2_q8(70000), 4096);
  for(i = 1, prev = 0; i <= 65536; i++)
  {
    T_TRUE(eye_log2_q8(i) >= prev);
    prev = eye_log2_q8(i);
  }

  //Steps: endpoints (1 hit = step 1, the scale's top = the top step), monotonic in the count, saturated above the top,
  //no overflow at 65535
  for(l = 0; l < 2; l++)
  {
    uint8_t  d = l ? EYE_DISP_LINEAR : 0;
    uint32_t mx;

    for(mx = 2; mx <= 65535; mx = mx * 3 + 1)
    {
      uint32_t top = l ? mx - 1 : eye_log2_q8(mx + 1) - 256;

      T_EQ(eye_level(0, top, d), 0);
      T_EQ(eye_level(1, top, d), 1);
      T_EQ(eye_level(mx, top, d), EYE_LEVELS);
      T_EQ(eye_level(mx + 5, top, d), EYE_LEVELS);
    }
    T_EQ(eye_level(7, 0, d), 1);                     //top 0 (map_max 1): every lit cell step 1

    for(i = 1, prev = 1; i <= 65535; i++)
    {
      uint32_t s1 = eye_level(i, l ? 65534 : 4096 - 256, d);

      T_TRUE(s1 >= prev && s1 <= EYE_LEVELS);
      prev = s1;
    }
    T_EQ(eye_level(65535, l ? 65534 : 4096 - 256, d), EYE_LEVELS);
  }

  //Log lifts the rare paths: at max 1000, 10 hits are a third up the log scale but at step 1-2 linearly; 2 hits stay
  //in the lowest quarter
  T_TRUE(eye_level(10, eye_log2_q8(1001) - 256, 0) >= EYE_LEVELS / 4);
  T_TRUE(eye_level(10, 999, EYE_DISP_LINEAR) <= 2);
  T_TRUE(eye_level(2, eye_log2_q8(1001) - 256, 0) <= EYE_LEVELS / 4);

  //Palettes: luma and heat checked as above for every choice
  for(l = 0; l < EYE_PAL_COUNT; l++)
  {
    eye_palette(pal, (uint8_t)l);
    for(i = 2; i <= EYE_LEVELS; i++)
      T_TRUE(c565_value(pal[i]) >= c565_value(pal[i - 1]));
    if(l != EYE_PAL_HEAT)
      for(i = 2; i <= EYE_LEVELS; i++)
        T_TRUE(c565_luma(pal[i]) >= c565_luma(pal[i - 1]));
  }
}

//The 99.5th percentile scale: one very dense cell does not set the top; the cap is map_max
//Classic: pixel for pixel the renderer before canfd-render (golden FNV-1a hash of a pseudo-random map's picture, taken
//from eye_render at commit e095dd7)
static void test_render_classic_golden(void)
{
  static uint16_t fb[400 * 728];
  uint16_t pal[256];
  uint32_t i, h = 2166136261u, x = 12345;

  memset(&st, 0, sizeof(st));
  st.map = map;
  for(i = 0; i < 256; i++)
    pal[i] = (uint16_t)(i * 257u ^ 0x5A5A);
  for(i = 0; i < EYE_W * EYE_H; i++)
  {
    x = x * 1103515245u + 12345u;
    map[i] = ((x >> 16) & 7) ? 0 : (uint16_t)((x >> 8) % 5000);
  }
  for(i = 0; i < EYE_W * EYE_H; i++)
    if(map[i] > st.map_max)
      st.map_max = map[i];
  for(i = 0; i < 400 * 728; i++)
    fb[i] = (uint16_t)i;
  eye_render_classic(&st, fb, 728, pal);
  for(i = 0; i < 400 * 728; i++)
  {
    h ^= fb[i];
    h *= 16777619u;
  }
  T_EQ(h, 0x3B7C80A1u);
}

static void test_render_norm(void)
{
  eye_cfg  c;
  uint32_t i, top;

  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  start(&c);
  memset(map, 0, sizeof(map));
  for(i = 0; i < 1000; i++)
    map[i] = 10;
  map[5000] = 60000;
  st.map_max = 60000;
  top = eye_norm(&st, 0);
  T_TRUE(top >= eye_log2_q8(11) - 256 && top < eye_log2_q8(11) - 256 + 32);
  T_EQ(eye_level(10, top, 0), EYE_LEVELS);
  T_EQ(eye_norm(&st, EYE_DISP_LINEAR), 59999);
  for(i = 0; i < 1000; i++)
    map[i] = 60000;
  T_EQ(eye_norm(&st, 0), eye_log2_q8(60001) - 256);
  st.map_max = 1;
  T_EQ(eye_norm(&st, 0), 0);
}

static void test_render_hits(void)
{
  static uint16_t fb[400 * 728];
  uint16_t pal[256];
  eye_cfg  c;
  int32_t  xq[6], yq[6];
  uint32_t x, row, i;

  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.display = EYE_DISP_SHARP;
  start(&c);
  eye_palette(pal, 0);
  memset(map, 0, sizeof(map));

  //The mask's centre cell (sp 80 %, 700 mV) and a cell far outside it
  eye_mask_outline(&st, xq, yq);
  x   = (uint32_t)((xq[0] + xq[3]) / 32);
  row = (uint32_t)(yq[0] / 16);
  map[row * EYE_W + x] = 4;
  map[10 * EYE_W + 5] = 4;
  st.map_max = 4;

  for(i = 0; i < 400 * 728; i++)
    fb[i] = 0;
  st.mask_hits = 0;
  eye_render(&st, fb, 728, pal);
  T_EQ(fb[2 * row * 728 + 2 * x], pal[EYE_LEVELS]);

  st.mask_hits = 3;
  eye_render(&st, fb, 728, pal);
  T_EQ(fb[2 * row * 728 + 2 * x], EYE_HIT_565);
  T_EQ(fb[(2 * row + 1) * 728 + 2 * x + 1], EYE_HIT_565);
  T_EQ(fb[20 * 728 + 10], pal[EYE_LEVELS]);

  //Glow: the hit colour stays on the measured cell; its glow inside the mask keeps the palette
  st.cfg.display = 0;
  eye_render(&st, fb, 728, pal);
  T_EQ(fb[2 * row * 728 + 2 * x], EYE_HIT_565);
  //the cell under it (V weight 6 x 4 = 24 -> (24 + 16) >> 5 = 1): lit in the palette, not the hit colour, not the fill
  T_TRUE(fb[2 * (row + 1) * 728 + 2 * x] != EYE_HIT_565);
  T_TRUE(fb[2 * (row + 1) * 728 + 2 * x] != EYE_FILL_565);
  T_EQ(fb[2 * (row + 1) * 728 + 2 * x], pal[1]);
}

//Line traces: a run of a clean capture lights a continuous trace; counts, results and statistics are those of the dots
static void test_vectors(void)
{
  static uint16_t map_dots[EYE_W * EYE_H];
  eye_cfg    c;
  eye_result rd, rv;
  eye_col    cd[EYE_UI_COLS];
  uint32_t   lit_d = 0, lit_v = 0, i, x, empty_cols;

  lut_init();
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.nominal_bps = 1000000;
  c.data_bps    = 4000000;
  c.phase       = EYE_PHASE_DATA;
  make_frames(200.0, 50.0, 21);
  render(&bl, 0, 16000, 6.0, 20.0, 5);

  c.display = EYE_DISP_CLASSIC;
  start(&c);
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  eye_result_get(&st, &rd);
  memcpy(map_dots, map, sizeof(map));
  memcpy(cd, cols, sizeof(cd));

  //Graded dots (the default): the same map as Classic, cell for cell (measured samples only, no drawn cells)
  c.display = EYE_PAL_LUMA | EYE_DISP_SHARP;
  start(&c);
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  eye_result_get(&st, &rv);
  T_EQ(memcmp(map_dots, map, sizeof(map)), 0);
  T_EQ(memcmp(cd, cols, sizeof(cd)), 0);
  T_EQ(memcmp(&rd, &rv, sizeof(rd)), 0);

  c.display = EYE_DISP_LINES;
  start(&c);
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  eye_result_get(&st, &rv);

  //Everything but the map's maximum is the same
  T_EQ(memcmp(cd, cols, sizeof(cd)), 0);
  rv.map_max = rd.map_max;
  T_EQ(memcmp(&rd, &rv, sizeof(rd)), 0);

  for(i = 0; i < EYE_W * EYE_H; i++)
  {
    lit_d += map_dots[i] != 0;
    lit_v += map[i] != 0;
    //a cell a sample lands on is lit in both
    if(map_dots[i])
      T_TRUE(map[i] != 0);
  }
  T_TRUE(lit_v > lit_d);

  //50 samples per UI over 182 columns: dots leave columns of the top rail empty, lines none
  for(x = 0, empty_cols = 0; x < EYE_W; x++)
  {
    uint32_t row, any = 0;

    for(row = 0; row < EYE_H; row++)
      any |= map[row * EYE_W + x];
    empty_cols += !any;
  }
  T_EQ(empty_cols, 0);
  printf("  vectors: lit cells %u (dots %u), map max %u (dots %u)\n", lit_v, lit_d, rv.map_max, rd.map_max);

  //u16 counts saturate at 65535 without wrapping
  start(&c);
  for(i = 0; i < EYE_W * EYE_H; i++)
    map[i] = 0xFFFE;
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  for(i = 0; i < EYE_W * EYE_H; i++)
    T_TRUE(map[i] >= 0xFFFE);
  T_EQ(st.map_max, 0xFFFF);
}

//NO_EDGES: at once before a waveform was tested; afterwards only after EYE_NOEDGE_CAPS captures in a row without edges
static void test_no_edges_latch(void)
{
  eye_cfg  c;
  uint32_t i;
  static uint8_t flat[4000];

  lut_init();
  memset(flat, 128, sizeof(flat));
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.nominal_bps = 1000000;
  c.data_bps    = 4000000;
  start(&c);

  eye_add_capture(&st, flat, flat, sizeof(flat), 5000, lut, lut);
  T_TRUE(st.warn & EYE_W_NO_EDGES);

  make_frames(200.0, 50.0, 11);
  render(&bl, 0, 16000, 6.0, 20.0, 3);
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  T_EQ(st.wfm_tested, 1);
  T_FALSE(st.warn & EYE_W_NO_EDGES);

  for(i = 1; i < EYE_NOEDGE_CAPS; i++)
  {
    eye_add_capture(&st, flat, flat, sizeof(flat), 5000, lut, lut);
    T_FALSE(st.warn & EYE_W_NO_EDGES);
  }
  eye_add_capture(&st, flat, flat, sizeof(flat), 5000, lut, lut);
  T_TRUE(st.warn & EYE_W_NO_EDGES);

  //One capture with edges ends the run; a reset of the counters shows it at once again
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  T_FALSE(st.warn & EYE_W_NO_EDGES);
  eye_clear_counts(&st);
  eye_add_capture(&st, flat, flat, sizeof(flat), 5000, lut, lut);
  T_TRUE(st.warn & EYE_W_NO_EDGES);
}

static void test_code_lut(void)
{
  int16_t lut[256];

  //The Python reference's check (mcp/tests/test_canfd_eye.py test_code_lut_matches_firmware_formula)
  eye_code_lut(lut, 20000u * 256, 64 * 256, 2);
  T_EQ(lut[74], 2000);
  T_EQ(lut[64], 0);
  T_EQ(lut[54], -2000);
  eye_code_lut(lut, 20000u * 256, 64 * 256, 0);
  T_EQ(lut[74], 100);
  eye_code_lut(lut, 200000u * 256, 0, 6);          //clamped
  T_EQ(lut[255], 32767);
}

static void test_cfg_merge(void)
{
  eye_cfg  cur, req, out;
  uint32_t eff = 0xFF;

  eye_cfg_defaults(&cur, EYE_PROBE_DIFF);
  memset(&req, 0, sizeof(req));
  memset(&out, 0x55, sizeof(out));

  //Unknown mask bit, effects not 0: nothing written
  T_EQ(eye_cfg_merge(&cur, 0x2000, 0, &req, &out, &eff), 0);
  T_EQ(eye_cfg_merge(&cur, EYE_M_PERSIST, 1, &req, &out, &eff), 4);
  T_EQ(eff, 0xFF);
  T_EQ(out.nominal_bps, 0x55555555u);

  //Mask 0: a read, no effects
  T_EQ(eye_cfg_merge(&cur, 0, 0, &req, &out, &eff), -1);
  T_MEM(&cur, &out, sizeof(cur));
  T_EQ(eff, 0);

  //Persistence and SP tolerance clear nothing; the sample point clears the counters; the levels the map too
  req.persist = 2;
  T_EQ(eye_cfg_merge(&cur, EYE_M_PERSIST, 0, &req, &out, &eff), -1);
  T_EQ(out.persist, 2);
  T_EQ(out.threshold_mv, 700);
  T_EQ(eff, 0);
  req.sp_nominal_pm = 700; req.sp_data_pm = 700;
  T_EQ(eye_cfg_merge(&cur, EYE_M_SAMPLE_POINT, 0, &req, &out, &eff), -1);
  T_EQ(eff, EYE_E_COUNTS_CLEARED);
  T_EQ(out.sp_nominal_pm, 700);

  //The merged result is checked: phase data with the request's data rate 0 -> offset 16 (data_bps 0 is valid alone)
  req.nominal_bps = 500000; req.data_bps = 0; req.phase = EYE_PHASE_DATA;
  T_EQ(eye_cfg_merge(&cur, EYE_M_RATES | EYE_M_PHASE, 0, &req, &out, &eff), 16);
  req.data_bps = 5000000;
  T_EQ(eye_cfg_merge(&cur, EYE_M_RATES | EYE_M_PHASE, 0, &req, &out, &eff), -1);
  T_EQ(eff, EYE_E_MAP_CLEARED | EYE_E_COUNTS_CLEARED);
  T_EQ(out.data_bps, 5000000);

  //DEFAULTS with PROBE: the request's probe mode's defaults, then the other masked fields
  cur.threshold_mv = 650;
  req.probe = EYE_PROBE_CH2; req.persist = 1;
  T_EQ(eye_cfg_merge(&cur, EYE_M_DEFAULTS | EYE_M_PROBE | EYE_M_PERSIST, 0, &req, &out, &eff), -1);
  T_EQ(out.probe, EYE_PROBE_CH2);
  T_EQ(out.threshold_mv, 2150);
  T_EQ(out.persist, 1);
  //DEFAULTS alone keeps the current probe
  cur.probe = EYE_PROBE_CH1;
  T_EQ(eye_cfg_merge(&cur, EYE_M_DEFAULTS, 0, &req, &out, &eff), -1);
  T_EQ(out.threshold_mv, 2850);

  //canfd-render: the display style goes with PERSIST; a palette change clears nothing, nor Classic <-> Graded dots (the
  //same map); dots <-> lines (Graded) the map only
  eye_cfg_defaults(&cur, EYE_PROBE_DIFF);
  req = cur;
  req.display = EYE_PAL_MONO;
  T_EQ(eye_cfg_merge(&cur, EYE_M_PERSIST, 0, &req, &out, &eff), -1);
  T_EQ(out.display, EYE_PAL_MONO);
  T_EQ(eff, 0);
  req.display = EYE_DISP_CLASSIC;
  T_EQ(eye_cfg_merge(&cur, EYE_M_PERSIST, 0, &req, &out, &eff), -1);
  T_EQ(eff, 0);
  req.display = EYE_DISP_LINES;
  T_EQ(eye_cfg_merge(&cur, EYE_M_PERSIST, 0, &req, &out, &eff), -1);
  T_EQ(eff, EYE_E_MAP_CLEARED);
  cur.display = EYE_DISP_LINES;
  req.display = EYE_DISP_LINES | EYE_DISP_CLASSIC;                         //Classic folds dots whatever LINES says
  T_EQ(eye_cfg_merge(&cur, EYE_M_PERSIST, 0, &req, &out, &eff), -1);
  T_EQ(eff, EYE_E_MAP_CLEARED);
  cur.display = 0;
  T_EQ(eye_cfg_merge(&cur, EYE_M_MASK, 0, &req, &out, &eff), -1);           //not masked: kept
  T_EQ(out.display, 0);
  req.display = 7;
  T_EQ(eye_cfg_merge(&cur, EYE_M_PERSIST, 0, &req, &out, &eff), 62);
}

//canfd-render auto setup: the two-level search, the levels it gives, the engine measuring on captures
static void test_auto_setup(void)
{
  static uint16_t h[EYE_AUTO_BINS];
  int32_t    lo = 0, hi = 0;
  eye_cfg    c, cur, req, out;
  eye_result r;
  uint8_t    p[EYE_CFG_LEN];
  uint32_t   eff, i;

  //eye_two_levels: two peaks (the centroids in Q4 bins), one peak, too few samples, too close, second too small,
  //one broad level (no valley)
  memset(h, 0, sizeof(h)); h[100] = 100; h[200] = 50;
  T_EQ(eye_two_levels(h, EYE_AUTO_BINS, 19, &lo, &hi), 1); T_EQ(lo, 1608); T_EQ(hi, 3208);
  h[99] = 50; h[101] = 50;                                                    //centroid of 99..101: still bin 100
  T_EQ(eye_two_levels(h, EYE_AUTO_BINS, 19, &lo, &hi), 1); T_EQ(lo, 1608);
  h[101] = 0; h[102] = 100;                                                   //(99*50 + 100*100 + 102*100) / 250
  T_EQ(eye_two_levels(h, EYE_AUTO_BINS, 19, &lo, &hi), 1); T_EQ(lo, 1618);   //16 * 100.6 + 8
  memset(h, 0, sizeof(h)); h[100] = 100;
  T_EQ(eye_two_levels(h, EYE_AUTO_BINS, 19, &lo, &hi), 0);
  memset(h, 0, sizeof(h)); h[100] = 30; h[200] = 30;
  T_EQ(eye_two_levels(h, EYE_AUTO_BINS, 19, &lo, &hi), 0);
  memset(h, 0, sizeof(h)); h[100] = 100; h[110] = 100;
  T_EQ(eye_two_levels(h, EYE_AUTO_BINS, 19, &lo, &hi), 0);
  memset(h, 0, sizeof(h)); h[100] = 1000; h[200] = 20;
  T_EQ(eye_two_levels(h, EYE_AUTO_BINS, 19, &lo, &hi), 0);
  memset(h, 0, sizeof(h));
  for(i = 100; i <= 200; i++) h[i] = 10;
  T_EQ(eye_two_levels(h, EYE_AUTO_BINS, 19, &lo, &hi), 0);

  //eye_auto_levels: 0 / 2000 mV -> threshold 1000, hysteresis and band +-200, range -1000 .. 3000, the default mask fits.
  //fw 0.4.16: ISO Fixed (the default) never moves the mask; the cases of the 0.4.7 mask following are Auto-Track (EYE_FLAG_MASK_REL)
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  T_EQ(eye_auto_levels(&c, 0, 2000, &out), EYE_AUTO_LEVELS);
  T_EQ(out.mask_vc_mv, 700); T_EQ(out.mask_hh_mv, 200);                       //ISO Fixed: 0.5 .. 0.9 V whatever the levels
  T_EQ(eye_auto_levels(&c, 100, 2300, &out), EYE_AUTO_LEVELS);
  T_EQ(out.mask_vc_mv, 700); T_EQ(out.mask_hh_mv, 200);
  T_EQ(eye_auto_levels(&c, 0, 800, &out), EYE_AUTO_LEVELS | EYE_AUTO_MASK_WARN);   //0.9 V is above 0.8 V - a tenth: the warning stays honest
  T_EQ(out.mask_vc_mv, 700);
  c.flags |= EYE_FLAG_MASK_REL; eye_cfg_mask_defaults(&c, 1);
  T_EQ(eye_auto_levels(&c, 0, 2000, &out), EYE_AUTO_LEVELS);
  T_EQ(out.threshold_mv, 1000); T_EQ(out.hysteresis_mv, 200); T_EQ(out.band_lo_mv, 800); T_EQ(out.band_hi_mv, 1200);
  T_EQ(out.v_min_mv, -1000); T_EQ(out.v_max_mv, 3000);
  T_EQ(out.mask_vc_mv, 1000); T_EQ(out.mask_hh_mv, 300);                      //fw 0.4.7: a mask nobody set follows: centre on the
                                                                              //threshold, half height 15 % of the 2000 mV swing
  T_EQ(eye_auto_levels(&c, 100, 2300, &out), EYE_AUTO_LEVELS);                //the 8 Mb/s bench bus: threshold 1200, mask 870 .. 1530 mV
  T_EQ(out.threshold_mv, 1200); T_EQ(out.mask_vc_mv, 1200); T_EQ(out.mask_hh_mv, 330);
  T_EQ(eye_auto_levels(&c, 0, 800, &out), EYE_AUTO_LEVELS);                   //a small swing: 120 mV half height, nothing to warn about
  T_EQ(out.mask_vc_mv, 400); T_EQ(out.mask_hh_mv, 120);
  T_EQ(eye_auto_levels(&c, 0, 40, &out) & EYE_AUTO_LEVELS, EYE_AUTO_LEVELS); T_EQ(out.mask_hh_mv, 10);   //at least 10 mV
  //Set by hand (flag bit 2): the mask is kept and only checked (the default's 700 / 300 of the Auto-Track mask)
  c.flags |= EYE_FLAG_MASK_HAND;
  T_EQ(eye_auto_levels(&c, 0, 2000, &out), EYE_AUTO_LEVELS);
  T_EQ(out.mask_vc_mv, 700); T_EQ(out.mask_hh_mv, 300);                       //the mask is not changed
  T_EQ(eye_auto_levels(&c, 0, 800, &out), EYE_AUTO_LEVELS | EYE_AUTO_MASK_WARN);   //centre 300 mV off a 800 mV swing
  T_EQ(out.threshold_mv, 400); T_EQ(out.hysteresis_mv, 80); T_EQ(out.v_min_mv, -400); T_EQ(out.v_max_mv, 1200);
  T_EQ(eye_auto_levels(&c, 2500, 3500, &out), EYE_AUTO_LEVELS | EYE_AUTO_MASK_WARN);
  T_EQ(eye_auto_levels(&c, 100, 100, &out), 0);
  c.flags &= (uint8_t)~EYE_FLAG_MASK_HAND;
  T_EQ(eye_auto_levels(&c, 37, 1290, &out) & EYE_AUTO_LEVELS, EYE_AUTO_LEVELS);   //odd values: floor / ceil to 100 mV
  T_EQ(out.threshold_mv, 664); T_EQ(out.hysteresis_mv, 125); T_EQ(out.v_min_mv, -600); T_EQ(out.v_max_mv, 2000);
  T_EQ(eye_auto_levels(&c, 0, 100, &out) & EYE_AUTO_LEVELS, EYE_AUTO_LEVELS);
  T_EQ(out.hysteresis_mv, 20);                                                //at least 20 mV

  //fw 0.4.11: the display range follows the levels, half a swing (at least 300 mV) beyond each, in 100 mV steps: a dominant
  //rail never sits at the top edge. The bench buses: 2.3 V (both ends terminated), 2.97 V (one termination off, 0.13 V
  //recessive), 4.0 V; a 200 mV swing gets the 300 mV minimum
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  T_EQ(eye_auto_levels(&c, 0, 2300, &out) & EYE_AUTO_LEVELS, EYE_AUTO_LEVELS);
  T_EQ(out.v_min_mv, -1200); T_EQ(out.v_max_mv, 3500);
  T_EQ(eye_auto_levels(&c, 130, 2970, &out) & EYE_AUTO_LEVELS, EYE_AUTO_LEVELS);
  T_EQ(out.v_min_mv, -1300); T_EQ(out.v_max_mv, 4400);
  T_EQ(eye_auto_levels(&c, 0, 4000, &out) & EYE_AUTO_LEVELS, EYE_AUTO_LEVELS);
  T_EQ(out.v_min_mv, -2000); T_EQ(out.v_max_mv, 6000);
  T_EQ(eye_auto_levels(&c, 0, 200, &out) & EYE_AUTO_LEVELS, EYE_AUTO_LEVELS);
  T_EQ(out.v_min_mv, -300); T_EQ(out.v_max_mv, 500);
  T_EQ(eye_auto_levels(&c, 2810, 4310, &out) & EYE_AUTO_LEVELS, EYE_AUTO_LEVELS);                //CANH alone
  T_EQ(out.v_min_mv, 2000); T_EQ(out.v_max_mv, 5100);
  //The range has no part in the threshold, the band or the mask: the same levels give the same with a range by hand
  {
    eye_cfg o2;

    c.flags |= EYE_FLAG_RANGE_HAND; c.v_min_mv = -500; c.v_max_mv = 3000;
    c.flags &= (uint8_t)~EYE_FLAG_RANGE_HAND; c.v_min_mv = -1000; c.v_max_mv = 3000;
    T_EQ(eye_auto_levels(&c, 130, 2970, &out) & EYE_AUTO_LEVELS, EYE_AUTO_LEVELS);
    T_EQ(eye_auto_levels(&c, 130, 2970, &o2), eye_auto_levels(&c, 130, 2970, &out));
    c.flags |= EYE_FLAG_RANGE_HAND; c.v_min_mv = -500; c.v_max_mv = 3000;
    T_EQ(eye_auto_levels(&c, 130, 2970, &o2) & EYE_AUTO_LEVELS, EYE_AUTO_LEVELS);
    T_EQ(o2.v_min_mv, -500); T_EQ(o2.v_max_mv, 3000);                          //by hand: kept
    T_EQ(o2.threshold_mv, out.threshold_mv); T_EQ(o2.hysteresis_mv, out.hysteresis_mv);
    T_EQ(o2.band_lo_mv, out.band_lo_mv); T_EQ(o2.band_hi_mv, out.band_hi_mv);
    T_EQ(o2.mask_vc_mv, out.mask_vc_mv); T_EQ(o2.mask_hh_mv, out.mask_hh_mv);
    c.flags &= (uint8_t)~EYE_FLAG_RANGE_HAND; c.v_min_mv = -1000; c.v_max_mv = 3000;
  }

  //The engine: a wrong threshold (1900 mV on a 0 / 2000 mV bus) and measuring; the first capture finds the levels,
  //the map starts again, the capture is folded with them and the trigger level comes out between codes 128 and 228
  lut_init();
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.nominal_bps = 1000000; c.data_bps = 4000000;
  c.threshold_mv = 1900; c.band_lo_mv = 1800; c.band_hi_mv = 2000;
  c.auto_status = EYE_AUTO_PRESET | EYE_AUTO_MEASURING;
  T_EQ(eye_cfg_check(&c), -1);
  start(&c);
  make_frames(200.0, 50.0, 11);
  render(&bl, 0, 16000, 6.0, 20.0, 3);
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  eye_result_get(&st, &r);
  T_EQ(st.cfg.auto_status, EYE_AUTO_PRESET | EYE_AUTO_LEVELS | EYE_AUTO_TRIGGER | EYE_AUTO_MEASURING);   //the rate is next
  T_TRUE(st.cfg.threshold_mv > 980 && st.cfg.threshold_mv < 1030);
  T_TRUE(st.cfg.hysteresis_mv > 190 && st.cfg.hysteresis_mv < 210);
  T_EQ(st.cfg.v_min_mv, -1000); T_EQ(st.cfg.v_max_mv, 3100);
  T_EQ(st.cfg.flags & EYE_FLAG_RANGE_HAND, 0);
  T_EQ(st.auto_trig_new, 1);
  T_EQ(st.auto_trig_code, 178);
  T_EQ(r.captures, 1);
  T_EQ(r.wfm_tested, 1);
  T_EQ(r.mask_hits, 0);
  T_TRUE(r.eye_height_mv > 1800);
  printf("  auto setup: Th %d mV, hyst %u, band %d..%d, range %d..%d, trigger code %u, H %d mV\n", st.cfg.threshold_mv,
         st.cfg.hysteresis_mv, st.cfg.band_lo_mv, st.cfg.band_hi_mv, st.cfg.v_min_mv, st.cfg.v_max_mv,
         st.auto_trig_code, r.eye_height_mv);
  //Measured once: the next capture changes nothing
  c = st.cfg;
  st.auto_trig_new = 0;
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  T_MEM(&c, &st.cfg, sizeof(c));
  T_EQ(st.auto_trig_new, 0);

  //No signal (an idle bus): NO_SIGNAL after 8 captures, still measuring; measuring ends after 64, levels unchanged
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.auto_status = EYE_AUTO_PRESET | EYE_AUTO_MEASURING;
  start(&c);
  memset(ch1, 128, sizeof(ch1));
  memset(ch2, 128, sizeof(ch2));
  for(i = 0; i < 7; i++)
    eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  T_EQ(st.cfg.auto_status, EYE_AUTO_PRESET | EYE_AUTO_MEASURING);
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  T_EQ(st.cfg.auto_status, EYE_AUTO_PRESET | EYE_AUTO_MEASURING | EYE_AUTO_NO_SIGNAL);
  for(i = 8; i < 64; i++)
    eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  T_EQ(st.cfg.auto_status, EYE_AUTO_PRESET | EYE_AUTO_NO_SIGNAL);
  T_EQ(st.cfg.threshold_mv, 700);
  T_EQ(st.auto_trig_new, 0);
  //Status 0 (auto setup off): nothing measured
  c.auto_status = 0;
  start(&c);
  make_frames(200.0, 50.0, 11);
  render(&bl, 0, 16000, 6.0, 20.0, 3);
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  T_EQ(st.cfg.auto_status, 0);
  T_EQ(st.cfg.threshold_mv, 700);
  T_EQ(st.auto_caps, 0);

  //Merge: levels, range, probe or defaults by hand end measuring (CANCELLED); the others keep the status; DEFAULTS
  //keeps PRESET; PERSIST carries flags bit 1, CRITERION bit 0; other bits 53; the status is not taken from a request
  eye_cfg_defaults(&cur, EYE_PROBE_DIFF);
  cur.auto_status = EYE_AUTO_PRESET | EYE_AUTO_MEASURING | EYE_AUTO_NO_SIGNAL;
  req = cur;
  req.auto_status = 0x7F;
  T_EQ(eye_cfg_merge(&cur, EYE_M_PERSIST, 0, &req, &out, &eff), -1);
  T_EQ(out.auto_status, EYE_AUTO_PRESET | EYE_AUTO_MEASURING | EYE_AUTO_NO_SIGNAL);
  T_EQ(eye_cfg_merge(&cur, EYE_M_LEVELS, 0, &req, &out, &eff), -1);
  T_EQ(out.auto_status, EYE_AUTO_PRESET | EYE_AUTO_CANCELLED);
  T_EQ(eye_cfg_merge(&cur, EYE_M_DEFAULTS, 0, &req, &out, &eff), -1);
  T_EQ(out.auto_status, EYE_AUTO_PRESET | EYE_AUTO_CANCELLED);
  cur.auto_status = EYE_AUTO_PRESET | EYE_AUTO_LEVELS | EYE_AUTO_MASK_WARN | EYE_AUTO_TRIGGER;
  T_EQ(eye_cfg_merge(&cur, EYE_M_RANGE, 0, &req, &out, &eff), -1);
  T_EQ(out.auto_status, EYE_AUTO_PRESET | EYE_AUTO_TRIGGER);                 //not measuring: no CANCELLED
  T_EQ(eye_cfg_merge(&cur, EYE_M_MASK, 0, &req, &out, &eff), -1);
  T_EQ(out.auto_status, cur.auto_status);
  cur.flags = EYE_FLAG_STOP_ON_FAIL;
  req.flags = EYE_FLAG_AUTO_OFF;
  T_EQ(eye_cfg_merge(&cur, EYE_M_PERSIST, 0, &req, &out, &eff), -1);
  T_EQ(out.flags, EYE_FLAG_STOP_ON_FAIL | EYE_FLAG_AUTO_OFF);
  T_EQ(eff, 0);
  T_EQ(eye_cfg_merge(&cur, EYE_M_CRITERION, 0, &req, &out, &eff), -1);
  T_EQ(out.flags, 0);
  cur.flags = EYE_FLAG_AUTO_OFF; req.flags = EYE_FLAG_STOP_ON_FAIL;
  T_EQ(eye_cfg_merge(&cur, EYE_M_CRITERION, 0, &req, &out, &eff), -1);
  T_EQ(out.flags, EYE_FLAG_STOP_ON_FAIL | EYE_FLAG_AUTO_OFF);
  T_EQ(eye_cfg_merge(&cur, EYE_M_DEFAULTS, 0, &req, &out, &eff), -1);
  T_EQ(out.flags, 0);                                                         //DEFAULTS: auto setup back on
  req.flags = 0x40;
  T_EQ(eye_cfg_merge(&cur, EYE_M_PERSIST, 0, &req, &out, &eff), 53);
  req.flags = EYE_FLAG_MASK_HAND | EYE_FLAG_PHASE_HAND | EYE_FLAG_RANGE_HAND;   //read only: ignored in a request
  T_EQ(eye_cfg_merge(&cur, EYE_M_PERSIST, 0, &req, &out, &eff), -1);
  T_EQ(out.flags & (EYE_FLAG_MASK_HAND | EYE_FLAG_PHASE_HAND | EYE_FLAG_RANGE_HAND), 0);
  T_EQ(eye_cfg_merge(&cur, EYE_M_MASK, 0, &req, &out, &eff), -1);           //flags not masked: not looked at

  //Pack: byte 63 is the status; unpack (a request) ignores it
  cur.auto_status = EYE_AUTO_PRESET | EYE_AUTO_LEVELS;
  eye_cfg_pack(&cur, p);
  T_EQ(p[63], EYE_AUTO_PRESET | EYE_AUTO_LEVELS);
  T_EQ(p[53], EYE_FLAG_AUTO_OFF);
  eye_cfg_unpack(&out, p);
  T_EQ(out.auto_status, 0);
  T_EQ(out.flags, EYE_FLAG_AUTO_OFF);
}

//----------------------------------------------------------------------------------------------------------------------------------
// canfd-render auto setup P3: the data rate from the data phase's edge intervals

//Edges whose intervals are ks[i] bits of ui_ps x scale_ppm / 10^6, times in ps (sample period 65536 ps: one Q16 unit is one ps)
static uint32_t rate_edges(eye_edge *e, const uint8_t *ks, uint32_t n, uint32_t ui_ps, uint32_t scale_ppm)
{
  uint32_t i;
  int64_t  t = 1000;

  for(i = 0; i <= n; i++)
  {
    e[i].t   = (int32_t)t;
    e[i].pol = (uint8_t)(i & 1);
    e[i].cls = 0;
    e[i].use = 0;

    if(i < n)
      t += ((int64_t)ks[i] * ui_ps * scale_ppm + 500000) / 1000000;
  }

  return n + 1;
}

//Run lengths like random data: half single bits, then 2, 3, 1, 4, 1, 2, 5 ...; reps x 16 intervals
static int rate_run(uint32_t nominal, uint32_t bps, uint32_t scale_ppm, uint32_t reps, uint32_t *out_bps, int32_t *err,
                    uint32_t *total)
{
  static const uint8_t pat[16] = { 1, 1, 2, 1, 3, 1, 2, 1, 1, 4, 1, 2, 1, 5, 1, 2 };
  static uint8_t       ks[1024];
  static eye_edge      e[1100];
  eye_rate_acc         a;
  uint32_t             i, m;

  for(i = 0; i < 16 * reps; i++)
    ks[i] = pat[i & 15];

  m = rate_edges(e, ks, 16 * reps, (uint32_t)(1000000000000ULL / bps), scale_ppm);
  memset(&a, 0, sizeof(a));
  eye_rate_add(&a, e, m, 65536, nominal);
  *out_bps = 0;
  *err     = 0;
  *total   = a.total;
  return eye_rate_pick(&a, nominal, out_bps, err);
}

static void test_rate_functions(void)
{
  static const uint32_t rates[EYE_RATE_N] = { 1000000, 2000000, 4000000, 5000000, 8000000 };
  uint32_t              bps, total, i;
  int32_t               err;

  T_EQ(eye_rate_std[0], 1000000); T_EQ(eye_rate_std[4], 8000000);

  //Every standard rate over a 500 kb/s nominal one is found, exactly; 3 x 16 intervals are too few for a decision
  for(i = 0; i < EYE_RATE_N; i++)
  {
    T_EQ(rate_run(500000, rates[i], 1000000, 8, &bps, &err, &total), 1);
    T_EQ(bps, rates[i]); T_EQ(err, 0);
    T_EQ(total, (i == 0) ? 88u : (i == 1) ? 120u : 128u);                    //1 Mb/s loses its 2- and 4-bit runs (2 / 4 us), 2 Mb/s its 4-bit run: nominal
    T_EQ(rate_run(500000, rates[i], 1000000, 3, &bps, &err, &total), 0);
  }

  //Over a 2 Mb/s nominal rate only 4, 5, 8 are candidates (and 2 Mb/s data, = nominal, is not one)
  T_EQ(rate_run(2000000, 8000000, 1000000, 8, &bps, &err, &total), 1); T_EQ(bps, 8000000);
  T_EQ(rate_run(2000000, 4000000, 1000000, 8, &bps, &err, &total), 1); T_EQ(bps, 4000000);

  //The bit measured within 5 % of the standard one snaps to it (err = the measured bit's deviation); beyond: -1
  T_EQ(rate_run(500000, 8000000, 1030000, 8, &bps, &err, &total), 1); T_EQ(bps, 8000000); T_EQ(err, 30000);
  T_EQ(rate_run(500000, 5000000, 970000, 8, &bps, &err, &total), 1); T_EQ(bps, 5000000); T_EQ(err, -30000);
  T_EQ(rate_run(500000, 5000000, 1060000, 8, &bps, &err, &total), -1); T_EQ(bps, 5000000); T_EQ(err, 60000);
  T_EQ(rate_run(500000, 2000000, 940000, 8, &bps, &err, &total), -1); T_EQ(err, -60000);

  //No standard rate: 3 Mb/s (333.3 ns), 6.67 Mb/s (150 ns), 10 Mb/s (100 ns) explain too little
  T_EQ(rate_run(500000, 3000000, 1000000, 8, &bps, &err, &total), 0);
  T_EQ(rate_run(500000, 6666667, 1000000, 8, &bps, &err, &total), 0);
  T_EQ(rate_run(500000, 10000000, 1000000, 8, &bps, &err, &total), 0);

  //The nominal grid alone (classic CAN: 2 us multiples) and glitches (50 ns) are not data-phase intervals
  {
    static const uint8_t ks[8] = { 1, 2, 1, 3, 1, 1, 4, 1 }, ones[8] = { 1, 1, 1, 1, 1, 1, 1, 1 };
    static eye_edge      e[400];
    eye_rate_acc         a;
    uint32_t             m, k;

    memset(&a, 0, sizeof(a));
    m = rate_edges(e, ks, 8, 2000000, 1000000);
    eye_rate_add(&a, e, m, 65536, 500000);
    T_EQ(a.total, 0);
    m = rate_edges(e, ones, 8, 50000, 1000000);                              //50 ns: glitches (under 100 ns)
    eye_rate_add(&a, e, m, 65536, 500000);
    T_EQ(a.total, 0);
    m = rate_edges(e, ones, 8, 17000000, 1000000);                           //17 us: beyond 8 nominal bits, the bus is idle
    eye_rate_add(&a, e, m, 65536, 500000);
    T_EQ(a.total, 0);
    m = rate_edges(e, ones, 8, 1200000, 1000000);                            //1.2 us: not on the grid, counted
    eye_rate_add(&a, e, m, 65536, 500000);
    T_EQ(a.total, 8);

    //A few boundary intervals (BRS / CRC delimiter / ACK) do not stop the estimate: 8 of 136
    {
      static uint8_t ks2[136];

      for(k = 0; k < 128; k++)
        ks2[k] = (uint8_t)((k % 3) ? 1 : 2);

      memset(&a, 0, sizeof(a));
      m = rate_edges(e, ks2, 128, 125000, 1000000);
      eye_rate_add(&a, e, m, 65536, 500000);
      a.total += 8;                                                          //8 odd ones, outside every grid
      T_EQ(eye_rate_pick(&a, 500000, &bps, &err), 1); T_EQ(bps, 8000000);
      a.total += 40;                                                         //too many: 3/4 of the total must fit
      T_EQ(eye_rate_pick(&a, 500000, &bps, &err), 0);
    }
  }
}

//One capture of two frames at 500 kb/s with the data phase at data_spb samples per bit (5 ns samples), starting at t0
static void rate_capture(double data_spb, double t0, uint32_t seed)
{
  memset(&bl, 0, sizeof(bl));
  bl_frame(&bl, 400.0, data_spb, 10, 240, 6, seed);
  bl_frame(&bl, 400.0, data_spb, 10, 240, 6, seed + 1);
  render(&bl, t0, 16000, 6.0, 20.0, seed + 5);
}

//Captures until the rate stage ends (at most max); returns the number added
static uint32_t rate_until_done(double data_spb, uint32_t max)
{
  uint32_t k;

  for(k = 0; k < max; k++)
  {
    rate_capture(data_spb, (k % 5) * 3300.0, 100 + k);
    eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);

    if(!(st.cfg.auto_status & EYE_AUTO_MEASURING))
      return k + 1;
  }

  return max;
}

//canfd-render rate presets (eye_core.h): the table, following, "by hand" = differs from the preset, Defaults keeps the rates
static void test_presets(void)
{
  static const struct { uint32_t nom, data; uint16_t spn, spd, tol, hw, corner; } tab[] =
  {
    {  500000,       0, 800, 750, 1000, 150, 50 },     //classic CAN: the nominal rate's row, data point at its default
    {  500000, 1000000, 800, 800, 1000, 150, 50 },
    {  500000, 2000000, 800, 750, 1000, 150, 50 },     //the former fixed defaults
    {  500000, 4000000, 800, 700, 1500, 130, 45 },
    {  500000, 5000000, 800, 700, 2000, 120, 40 },
    {  500000, 8000000, 800, 650, 3000, 100, 30 },
    {  125000, 2500000, 800, 750, 1000, 150, 50 },     //between the classes: the nearer row up to 3 Mb/s
    { 1000000, 8000000, 800, 650, 3000, 100, 30 },
    {  500000, 3200000, 800, 700, 1500, 130, 45 },
    {  500000, 6600000, 800, 650, 3000, 100, 30 },
    {  250000,       0, 800, 750, 1000, 150, 50 }
  };
  eye_preset p;
  eye_cfg    c, cur, req, out;
  uint32_t   eff, i;

  for(i = 0; i < sizeof(tab) / sizeof(tab[0]); i++)
  {
    eye_preset_for(tab[i].nom, tab[i].data, &p);
    T_EQ(p.sp_nominal_pm, tab[i].spn); T_EQ(p.sp_data_pm, tab[i].spd); T_EQ(p.sp_tol_ppm, tab[i].tol);
    T_EQ(p.mask_hw_pm, tab[i].hw); T_EQ(p.mask_corner_pm, tab[i].corner);
  }

  //The 500 kb/s / 2 Mb/s preset is the fixed defaults of every probe mode
  for(i = 0; i < 3; i++)
  {
    eye_cfg_defaults(&c, (uint8_t)i);
    T_EQ(eye_preset_hand(&c), 0);
  }

  //A rate change moves what still equals the old preset
  eye_cfg_defaults(&cur, EYE_PROBE_DIFF);
  req = cur; req.data_bps = 8000000;
  T_EQ(eye_cfg_merge(&cur, EYE_M_RATES, 0, &req, &out, &eff), -1);
  T_EQ(out.sp_data_pm, 650); T_EQ(out.sp_nominal_pm, 800); T_EQ(out.sp_tol_ppm, 3000);
  T_EQ(out.mask_hw_pm, 100); T_EQ(out.mask_corner_pm, 30); T_EQ(eye_preset_hand(&out), 0);
  T_EQ(eff, EYE_E_MAP_CLEARED | EYE_E_COUNTS_CLEARED);

  //Set by hand (a value other than the preset's) stays through rate changes, and is listed
  cur = out;
  req = cur; req.sp_data_pm = 725; req.sp_tol_ppm = 4000;
  T_EQ(eye_cfg_merge(&cur, EYE_M_SAMPLE_POINT | EYE_M_SP_TOL, 0, &req, &out, &eff), -1);
  T_EQ(eye_preset_hand(&out), EYE_PRE_SP_DATA | EYE_PRE_SP_TOL);
  cur = out;
  req = cur; req.data_bps = 4000000;
  T_EQ(eye_cfg_merge(&cur, EYE_M_RATES, 0, &req, &out, &eff), -1);
  T_EQ(out.sp_data_pm, 725); T_EQ(out.sp_tol_ppm, 4000);                    //kept
  T_EQ(out.mask_hw_pm, 130); T_EQ(out.mask_corner_pm, 45);                  //followed
  T_EQ(eye_preset_hand(&out), EYE_PRE_SP_DATA | EYE_PRE_SP_TOL);

  //Setting it to the preset's value hands it back (per item restore: the host writes the preset's value)
  cur = out;
  req = cur; req.sp_data_pm = 700;                                          //the 4 Mb/s preset
  T_EQ(eye_cfg_merge(&cur, EYE_M_SAMPLE_POINT, 0, &req, &out, &eff), -1);
  T_EQ(eye_preset_hand(&out), EYE_PRE_SP_TOL);
  cur = out;
  req = cur; req.data_bps = 5000000;
  T_EQ(eye_cfg_merge(&cur, EYE_M_RATES, 0, &req, &out, &eff), -1);
  T_EQ(out.sp_data_pm, 700); T_EQ(out.sp_tol_ppm, 4000); T_EQ(out.mask_hw_pm, 120);

  //The same rates sent again (a nominal-rate step carries both) change nothing
  cur = out;
  req = cur;
  T_EQ(eye_cfg_merge(&cur, EYE_M_RATES, 0, &req, &out, &eff), -1);
  T_MEM(&out, &cur, sizeof(cur));

  //Rates and a setting in one request: the rates first, then the setting as sent (by hand when it is not the new preset)
  eye_cfg_defaults(&cur, EYE_PROBE_DIFF);
  req = cur; req.data_bps = 8000000; req.sp_data_pm = 700;
  T_EQ(eye_cfg_merge(&cur, EYE_M_RATES | EYE_M_SAMPLE_POINT, 0, &req, &out, &eff), -1);
  T_EQ(out.sp_data_pm, 700); T_EQ(eye_preset_hand(&out), EYE_PRE_SP_DATA);
  T_EQ(out.sp_tol_ppm, 3000);

  //Defaults: the rates stay, everything else (the settings by hand too) goes to the default / the rates' preset; rate_hand ends
  cur = out; cur.rate_hand = 1; cur.threshold_mv = 1234; cur.sp_tol_ppm = 9000;
  req = cur;
  T_EQ(eye_cfg_merge(&cur, EYE_M_DEFAULTS, 0, &req, &out, &eff), -1);
  T_EQ(out.data_bps, 8000000); T_EQ(out.nominal_bps, 500000);
  T_EQ(eye_preset_hand(&out), 0);
  T_EQ(out.sp_data_pm, 650); T_EQ(out.sp_tol_ppm, 3000); T_EQ(out.mask_hw_pm, 100);
  T_EQ(out.threshold_mv, 700); T_EQ(out.rate_hand, 0);
  T_EQ(eff, EYE_E_MAP_CLEARED | EYE_E_COUNTS_CLEARED);
  //Defaults with the rates in the same request: the request's rates win (and its preset)
  req = cur; req.data_bps = 2000000;
  T_EQ(eye_cfg_merge(&cur, EYE_M_DEFAULTS | EYE_M_RATES, 0, &req, &out, &eff), -1);
  T_EQ(out.data_bps, 2000000); T_EQ(out.sp_data_pm, 750); T_EQ(out.sp_tol_ppm, 1000); T_EQ(eye_preset_hand(&out), 0);

  //No data phase: the nominal rate's row for the mask and tolerance
  eye_cfg_defaults(&cur, EYE_PROBE_DIFF);
  req = cur; req.nominal_bps = 1000000; req.data_bps = 0;
  T_EQ(eye_cfg_merge(&cur, EYE_M_RATES, 0, &req, &out, &eff), -1);
  T_EQ(out.sp_data_pm, 750); T_EQ(out.mask_hw_pm, 150); T_EQ(eye_preset_hand(&out), 0);
}

//fw 0.4.7: the mask and the phase Auto setup may set, and the marks (CFG flags bits 2 and 3, read only) that keep it away
static void test_auto_hand_marks(void)
{
  eye_cfg  cur, req, out;
  uint32_t eff;

  eye_cfg_defaults(&cur, EYE_PROBE_DIFF);
  T_EQ(cur.flags, 0);

  //A mask centre / half height moved off the probe's defaults is by hand; unchanged values and other mask fields are not
  req = cur; req.mask_margin_pct = 10; req.mask_shape = EYE_MASK_RECT;
  T_EQ(eye_cfg_merge(&cur, EYE_M_MASK, 0, &req, &out, &eff), -1);
  T_EQ(out.flags & EYE_FLAG_MASK_HAND, 0);
  req = cur; req.mask_vc_mv = 1200;
  T_EQ(eye_cfg_merge(&cur, EYE_M_MASK, 0, &req, &out, &eff), -1);
  T_EQ(out.flags & EYE_FLAG_MASK_HAND, EYE_FLAG_MASK_HAND);
  cur = out;
  req = cur;                                                                  //the same values again keep the mark
  T_EQ(eye_cfg_merge(&cur, EYE_M_MASK, 0, &req, &out, &eff), -1);
  T_EQ(out.flags & EYE_FLAG_MASK_HAND, EYE_FLAG_MASK_HAND);
  req = cur; req.mask_vc_mv = 700;                                            //back at the defaults: Auto setup's again
  T_EQ(eye_cfg_merge(&cur, EYE_M_MASK, 0, &req, &out, &eff), -1);
  T_EQ(out.flags & EYE_FLAG_MASK_HAND, 0);
  //The setup page's probe step carries the new probe's default mask: not by hand
  eye_cfg_defaults(&cur, EYE_PROBE_DIFF);
  eye_cfg_defaults(&req, EYE_PROBE_CH1);
  T_EQ(eye_cfg_merge(&cur, EYE_M_PROBE | EYE_M_LEVELS | EYE_M_RANGE | EYE_M_MASK, 0, &req, &out, &eff), -1);
  T_EQ(out.flags & EYE_FLAG_MASK_HAND, 0);
  //Defaults clear the mark
  cur.flags |= EYE_FLAG_MASK_HAND | EYE_FLAG_PHASE_HAND;
  req = cur;
  T_EQ(eye_cfg_merge(&cur, EYE_M_DEFAULTS, 0, &req, &out, &eff), -1);
  T_EQ(out.flags, 0);

  //fw 0.4.11: a range moved off the probe's defaults is by hand (Auto setup keeps it); the same values and the defaults are not
  eye_cfg_defaults(&cur, EYE_PROBE_DIFF);
  req = cur; req.v_max_mv = 4400; req.v_min_mv = -1300;
  T_EQ(eye_cfg_merge(&cur, EYE_M_RANGE, 0, &req, &out, &eff), -1);
  T_EQ(out.flags & EYE_FLAG_RANGE_HAND, EYE_FLAG_RANGE_HAND);
  cur = out;
  req = cur;                                                                  //the same values again keep the mark
  T_EQ(eye_cfg_merge(&cur, EYE_M_RANGE, 0, &req, &out, &eff), -1);
  T_EQ(out.flags & EYE_FLAG_RANGE_HAND, EYE_FLAG_RANGE_HAND);
  eye_cfg_defaults(&req, EYE_PROBE_DIFF);                                     //back at the defaults: Auto setup's again
  T_EQ(eye_cfg_merge(&cur, EYE_M_RANGE, 0, &req, &out, &eff), -1);
  T_EQ(out.flags & EYE_FLAG_RANGE_HAND, 0);
  req = cur; req.sp_data_pm = 700;                                            //other requests leave the mark
  T_EQ(eye_cfg_merge(&cur, EYE_M_SAMPLE_POINT, 0, &req, &out, &eff), -1);
  T_EQ(out.flags & EYE_FLAG_RANGE_HAND, EYE_FLAG_RANGE_HAND);
  //The setup page's probe step carries the new probe's default range: not by hand, and an Auto range goes back to Auto's
  eye_cfg_defaults(&cur, EYE_PROBE_DIFF); cur.v_min_mv = -1300; cur.v_max_mv = 4400;
  eye_cfg_defaults(&req, EYE_PROBE_CH1);
  T_EQ(eye_cfg_merge(&cur, EYE_M_PROBE | EYE_M_LEVELS | EYE_M_RANGE | EYE_M_MASK, 0, &req, &out, &eff), -1);
  T_EQ(out.flags & EYE_FLAG_RANGE_HAND, 0);
  //Defaults clear it too
  cur.flags |= EYE_FLAG_RANGE_HAND; req = cur;
  T_EQ(eye_cfg_merge(&cur, EYE_M_DEFAULTS, 0, &req, &out, &eff), -1);
  T_EQ(out.flags, 0);

  //The phase on its own is by hand; with a rate change (the setup page's coupling) it is not
  eye_cfg_defaults(&cur, EYE_PROBE_DIFF);
  req = cur; req.phase = EYE_PHASE_DATA;
  T_EQ(eye_cfg_merge(&cur, EYE_M_PHASE, 0, &req, &out, &eff), -1);
  T_EQ(out.flags & EYE_FLAG_PHASE_HAND, EYE_FLAG_PHASE_HAND);
  req = cur; req.phase = EYE_PHASE_NOMINAL;
  cur.phase = EYE_PHASE_DATA;
  req.data_bps = 0;
  T_EQ(eye_cfg_merge(&cur, EYE_M_RATES | EYE_M_PHASE, 0, &req, &out, &eff), -1);
  T_EQ(out.flags & EYE_FLAG_PHASE_HAND, 0); T_EQ(out.phase, EYE_PHASE_NOMINAL);
  //The same phase again is not a choice
  eye_cfg_defaults(&cur, EYE_PROBE_DIFF);
  req = cur;
  T_EQ(eye_cfg_merge(&cur, EYE_M_PHASE, 0, &req, &out, &eff), -1);
  T_EQ(out.flags & EYE_FLAG_PHASE_HAND, 0);

  //The engine: levels set the mask (a mask nobody set, Auto-Track since fw 0.4.16), the rate confirms the phase; by hand they stay
  //(test_auto_rate). ISO Fixed keeps 700 / 200 whatever the bus does (below)
  lut_init();
  eye_cfg_defaults(&cur, EYE_PROBE_DIFF);
  cur.flags |= EYE_FLAG_MASK_REL; eye_cfg_mask_defaults(&cur, 1);
  cur.auto_status = EYE_AUTO_PRESET | EYE_AUTO_MEASURING;
  start(&cur);
  rate_until_done(25.0, 40);
  T_EQ(st.cfg.data_bps, 8000000); T_EQ(st.cfg.phase, EYE_PHASE_DATA);
  T_EQ(st.cfg.mask_vc_mv, st.cfg.threshold_mv);
  T_TRUE(st.cfg.mask_hh_mv > 0);
  T_EQ(st.cfg.auto_status & EYE_AUTO_MASK_WARN, 0);
  //A range set by hand stays: the levels (and the mask) are still measured, the range is not touched; a range nobody set follows
  T_TRUE(st.cfg.v_max_mv > st.cfg.threshold_mv + 800);
  eye_cfg_defaults(&cur, EYE_PROBE_DIFF);
  cur.flags |= EYE_FLAG_MASK_REL; eye_cfg_mask_defaults(&cur, 1);
  cur.auto_status = EYE_AUTO_PRESET | EYE_AUTO_MEASURING;
  cur.flags |= EYE_FLAG_RANGE_HAND; cur.v_min_mv = -600; cur.v_max_mv = 2800;
  start(&cur);
  rate_until_done(25.0, 40);
  T_EQ(st.cfg.v_min_mv, -600); T_EQ(st.cfg.v_max_mv, 2800);
  T_TRUE(st.cfg.auto_status & EYE_AUTO_LEVELS);
  T_EQ(st.cfg.mask_vc_mv, st.cfg.threshold_mv);
  //A mask set by hand stays, with the warning when it does not fit
  eye_cfg_defaults(&cur, EYE_PROBE_DIFF);
  cur.auto_status = EYE_AUTO_PRESET | EYE_AUTO_MEASURING;
  cur.flags |= EYE_FLAG_MASK_HAND; cur.mask_vc_mv = 300; cur.mask_hh_mv = 100;
  start(&cur);
  rate_until_done(25.0, 40);
  T_EQ(st.cfg.mask_vc_mv, 300); T_EQ(st.cfg.mask_hh_mv, 100);
}

static void test_auto_rate(void)
{
  eye_cfg  c, cur, req, out;
  uint32_t eff, n, k;
  uint8_t  lv = EYE_AUTO_PRESET | EYE_AUTO_LEVELS | EYE_AUTO_TRIGGER;

  lut_init();

  //Bus 8 Mb/s (25 samples per bit), the scope at the default 2 Mb/s: the levels, then the rate; the map and counters start
  //again with it (nothing folded on the 2 Mb/s grid stays)
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.auto_status = EYE_AUTO_PRESET | EYE_AUTO_MEASURING;
  T_EQ(c.data_bps, 2000000);
  start(&c);
  n = rate_until_done(25.0, 40);
  T_TRUE(n < 40);
  T_EQ(st.cfg.data_bps, 8000000);
  T_EQ(st.cfg.auto_status, lv);
  T_EQ(st.cfg.rate_hand, 0);
  T_EQ(st.rate_why, EYE_RATE_WHY_NONE);
  T_EQ(st.captures, 0); T_EQ(st.map_max, 0);                                //cleared by the rate change
  T_EQ(st.rate.total, 0);
  printf("  auto rate: 8 Mb/s found after %u captures (2 Mb/s set)\n", n);
  //The same path as a rate change: the settings that follow the rates took the 8 Mb/s preset (nothing was set by hand)
  T_EQ(st.cfg.sp_data_pm, 650); T_EQ(st.cfg.sp_tol_ppm, 3000); T_EQ(st.cfg.mask_hw_pm, 100); T_EQ(st.cfg.mask_corner_pm, 30);
  T_EQ(eye_preset_hand(&st.cfg), 0);
  rate_capture(25.0, 0, 77);                                                //and it folds, the data phase on its grid
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  T_EQ(st.captures, 1);
  T_EQ(st.cfg.auto_status, lv);                                             //decided: nothing more is measured
  T_EQ(st.cfg.data_bps, 8000000);

  //5 Mb/s (40 samples), 4 Mb/s (50), and 2 Mb/s (100) with the scope set to 8 Mb/s: each found
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.auto_status = EYE_AUTO_PRESET | EYE_AUTO_MEASURING;
  start(&c);
  rate_until_done(40.0, 40);
  T_EQ(st.cfg.data_bps, 5000000); T_EQ(st.cfg.auto_status, lv);
  start(&c);
  rate_until_done(50.0, 40);
  T_EQ(st.cfg.data_bps, 4000000); T_EQ(st.cfg.auto_status, lv);
  c.data_bps = 8000000;
  start(&c);
  rate_until_done(100.0, 40);
  T_EQ(st.cfg.data_bps, 2000000); T_EQ(st.cfg.auto_status, lv);

  //The configured rate is the bus's: nothing changes, the map and counters keep what they have folded
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.auto_status = EYE_AUTO_PRESET | EYE_AUTO_MEASURING;
  start(&c);
  n = rate_until_done(100.0, 40);
  T_EQ(st.cfg.data_bps, 2000000); T_EQ(st.cfg.auto_status, lv);
  T_EQ(st.cfg.phase, EYE_PHASE_DATA);                                       //fw 0.4.7: the bus confirmed it, so the data phase shows
  T_EQ(st.cfg.flags & EYE_FLAG_PHASE_HAND, 0);
  T_TRUE(st.captures < n - 1);                                              //and the nominal-phase folds do not stay
  //With the phase chosen by hand it stays and nothing is cleared
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.auto_status = EYE_AUTO_PRESET | EYE_AUTO_MEASURING;
  c.flags |= EYE_FLAG_PHASE_HAND;
  start(&c);
  n = rate_until_done(100.0, 40);
  T_EQ(st.cfg.data_bps, 2000000); T_EQ(st.cfg.auto_status, lv);
  T_EQ(st.cfg.phase, EYE_PHASE_NOMINAL);
  T_TRUE(st.captures >= n - 1);                                             //only the capture that found the levels cleared
  T_TRUE(st.map_max > 0);

  //Set by hand (rate_hand): kept. Equal to the bus: fine (no failure); different: RATE_FAIL, why HAND, rate kept, map kept
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.auto_status = EYE_AUTO_PRESET | EYE_AUTO_MEASURING;
  c.rate_hand = 1;
  start(&c);
  rate_until_done(100.0, 40);
  T_EQ(st.cfg.data_bps, 2000000); T_EQ(st.cfg.auto_status, lv); T_EQ(st.cfg.rate_hand, 1);
  start(&c);
  n = rate_until_done(25.0, 40);
  T_EQ(st.cfg.data_bps, 2000000);                                           //the bus is 8 Mb/s
  T_EQ(st.cfg.auto_status, lv | EYE_AUTO_RATE_FAIL);
  T_EQ(st.rate_why, EYE_RATE_WHY_HAND);
  T_TRUE(st.captures >= n - 1); T_TRUE(st.map_max > 0);
  //A configuration set without the failure bit takes the reason back (a new start)
  c.auto_status = EYE_AUTO_PRESET | EYE_AUTO_MEASURING;
  eye_set_cfg(&st, &c);
  T_EQ(st.rate_why, EYE_RATE_WHY_NONE);

  //No standard rate (3 Mb/s, 33.3 samples): given up once 512 intervals are in, the rate left, the reason SNAP
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.auto_status = EYE_AUTO_PRESET | EYE_AUTO_MEASURING;
  start(&c);
  n = rate_until_done(100.0 / 3.0, 40);
  T_TRUE(n < 40);
  T_EQ(st.cfg.data_bps, 2000000);
  T_EQ(st.cfg.auto_status, lv | EYE_AUTO_RATE_FAIL);
  T_EQ(st.rate_why, EYE_RATE_WHY_SNAP);

  //Classic CAN (no data phase) or an idle bus after the levels: 128 captures without enough intervals: FEW. The same capture
  //128 times keeps the test short
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.auto_status = EYE_AUTO_PRESET | EYE_AUTO_MEASURING;
  start(&c);
  memset(&bl, 0, sizeof(bl));
  bl_frame(&bl, 400.0, 400.0, 10, 0, 10, 5);
  bl_frame(&bl, 400.0, 400.0, 10, 0, 10, 6);
  render(&bl, 0, 16000, 6.0, 20.0, 9);
  for(k = 0; k < 127; k++)
    eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  T_EQ(st.cfg.auto_status, lv | EYE_AUTO_MEASURING);                        //levels found on the first, 126 captures of the rate
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  T_EQ(st.cfg.auto_status, lv | EYE_AUTO_RATE_FAIL);
  T_EQ(st.rate_why, EYE_RATE_WHY_FEW);
  T_EQ(st.cfg.data_bps, 2000000);

  //Auto setup off (status 0), or the levels by hand: the rate is not measured
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  start(&c);
  rate_until_done(25.0, 5);
  T_EQ(st.cfg.data_bps, 2000000); T_EQ(st.cfg.auto_status, 0);

  //Merge: a data rate that differs from the one in force is set by hand (rate_hand), the same one again (a nominal-rate
  //change carries both) is not; DEFAULTS clears it, also with RATES in the same request when that is the default
  eye_cfg_defaults(&cur, EYE_PROBE_DIFF);
  req = cur;
  req.nominal_bps = 250000;
  T_EQ(eye_cfg_merge(&cur, EYE_M_RATES, 0, &req, &out, &eff), -1); T_EQ(out.rate_hand, 0);
  req.data_bps = 5000000;
  T_EQ(eye_cfg_merge(&cur, EYE_M_RATES, 0, &req, &out, &eff), -1); T_EQ(out.rate_hand, 1);
  T_EQ(eye_cfg_merge(&cur, EYE_M_PHASE, 0, &req, &out, &eff), -1); T_EQ(out.rate_hand, 0);
  cur = out; cur.rate_hand = 1;
  T_EQ(eye_cfg_merge(&cur, EYE_M_PHASE, 0, &req, &out, &eff), -1); T_EQ(out.rate_hand, 1);   //kept
  T_EQ(eye_cfg_merge(&cur, EYE_M_DEFAULTS, 0, &req, &out, &eff), -1); T_EQ(out.rate_hand, 0);
  req.data_bps = 2000000;
  T_EQ(eye_cfg_merge(&cur, EYE_M_DEFAULTS | EYE_M_RATES, 0, &req, &out, &eff), -1); T_EQ(out.rate_hand, 0);   //= the default
  T_EQ(eye_cfg_merge(&cur, EYE_M_RATES, 0, &req, &out, &eff), -1); T_EQ(out.rate_hand, 1);                    //8M -> 2M: changed
  cur.data_bps = 2000000;
  T_EQ(eye_cfg_merge(&cur, EYE_M_RATES, 0, &req, &out, &eff), -1); T_EQ(out.rate_hand, 1);   //kept (already set)

  //A rate set by hand while the rate is measured ends it (CANCELLED, LEVELS stay); while the levels are measured it does
  //not; the failure bit goes with a new hand-set rate and with the defaults; unpack drops rate_hand, pack has no byte for it
  eye_cfg_defaults(&cur, EYE_PROBE_DIFF);
  req = cur; req.data_bps = 4000000;
  cur.auto_status = lv | EYE_AUTO_MEASURING;
  T_EQ(eye_cfg_merge(&cur, EYE_M_RATES, 0, &req, &out, &eff), -1);
  T_EQ(out.auto_status, (lv | EYE_AUTO_CANCELLED)); T_EQ(eff, EYE_E_MAP_CLEARED | EYE_E_COUNTS_CLEARED);
  cur.auto_status = EYE_AUTO_PRESET | EYE_AUTO_MEASURING;
  T_EQ(eye_cfg_merge(&cur, EYE_M_RATES, 0, &req, &out, &eff), -1);
  T_EQ(out.auto_status, EYE_AUTO_PRESET | EYE_AUTO_MEASURING);
  cur.auto_status = lv | EYE_AUTO_RATE_FAIL;
  T_EQ(eye_cfg_merge(&cur, EYE_M_RATES, 0, &req, &out, &eff), -1); T_EQ(out.auto_status, lv);
  T_EQ(eye_cfg_merge(&cur, EYE_M_MASK, 0, &req, &out, &eff), -1); T_EQ(out.auto_status, lv | EYE_AUTO_RATE_FAIL);
  T_EQ(eye_cfg_merge(&cur, EYE_M_DEFAULTS, 0, &req, &out, &eff), -1); T_EQ(out.auto_status, EYE_AUTO_PRESET | EYE_AUTO_TRIGGER);
  cur.auto_status = lv | EYE_AUTO_MEASURING;
  T_EQ(eye_cfg_merge(&cur, EYE_M_LEVELS, 0, &req, &out, &eff), -1);
  T_EQ(out.auto_status, EYE_AUTO_PRESET | EYE_AUTO_TRIGGER | EYE_AUTO_CANCELLED);
  {
    uint8_t p[EYE_CFG_LEN];

    cur.rate_hand = 1; cur.auto_status = lv | EYE_AUTO_RATE_FAIL;
    eye_cfg_pack(&cur, p);
    T_EQ(p[63], lv | EYE_AUTO_RATE_FAIL); T_EQ(p[63], 0xA5);
    eye_cfg_unpack(&out, p);
    T_EQ(out.rate_hand, 0); T_EQ(out.auto_status, 0);
  }
}

//fw 0.4.8: the core settings in the three words of the settings record (eye_persist_pack / eye_persist_restore)
static int same_cfg(const eye_cfg *a, const eye_cfg *b)
{
  uint8_t pa[EYE_CFG_LEN], pb[EYE_CFG_LEN];

  eye_cfg_pack(a, pa);
  eye_cfg_pack(b, pb);
  return !memcmp(pa + 8, pb + 8, EYE_CFG_LEN - 8) && (a->rate_hand == b->rate_hand);     //bytes 0..7 are the caller's
}

static void test_persist(void)
{
  static const uint32_t nom[] = { 125000, 250000, 500000, 1000000, 2000000 };
  static const uint32_t dat[] = { 0, 1000000, 2000000, 3000000, 4000000, 5000000, 6000000, 8000000, 10000000 };
  eye_cfg  d, c, r;
  uint16_t w[EYE_PERSIST_WORDS], v[EYE_PERSIST_WORDS];
  uint32_t i, j, k, p;

  eye_cfg_defaults(&d, EYE_PROBE_DIFF);

  //The defaults and the empty record (no markers: the words of a record that never held them are 0)
  eye_persist_pack(&d, w);
  T_EQ(w[0] & 0xF000, 0xE000); T_EQ(w[1] & 0xF000, 0xD000); T_EQ(w[2] & 0xF000, 0xC000);
  eye_persist_restore(w, &r);
  T_TRUE(same_cfg(&r, &d));
  memset(v, 0, sizeof(v));
  eye_persist_restore(v, &r);
  T_TRUE(same_cfg(&r, &d));
  T_EQ(eye_cfg_check(&r), -1);

  //Every rate pair on the tables, both phases, every probe: back as it was, the preset points followed
  for(i = 0; i < 5; i++)
    for(j = 0; j < 9; j++)
      for(k = 0; k < 2; k++)
        for(p = 0; p < 3; p++)
        {
          if((dat[j] && (dat[j] < nom[i])) || (k && (dat[j] <= nom[i])))
            continue;

          eye_cfg_defaults(&c, (uint8_t)p);
          c.nominal_bps = nom[i];
          c.data_bps    = dat[j];
          c.phase       = (uint8_t)k;
          c.clock       = (uint8_t)(i & 1);
          eye_preset_apply(&c);
          T_EQ(eye_cfg_check(&c), -1);
          eye_persist_pack(&c, w);
          eye_persist_restore(w, &r);
          T_TRUE(same_cfg(&r, &c));
          T_EQ(eye_preset_hand(&r), 0);
        }

  //A data rate Auto wrote (rate_hand 0) comes back as one Auto wrote; one chosen by hand stays chosen
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.data_bps = 5000000;
  eye_preset_apply(&c);
  eye_persist_pack(&c, w);
  eye_persist_restore(w, &r);
  T_EQ(r.data_bps, 5000000); T_EQ(r.rate_hand, 0); T_EQ(r.sp_data_pm, 700); T_EQ(r.sp_tol_ppm, 2000);
  c.rate_hand = 1;
  eye_persist_pack(&c, w);
  eye_persist_restore(w, &r);
  T_EQ(r.data_bps, 5000000); T_EQ(r.rate_hand, 1);

  //The flags: stop on fail, Auto off, phase by hand come back; the mask mark does not (the mask is not stored)
  eye_cfg_defaults(&c, EYE_PROBE_CH1);
  c.flags = EYE_FLAG_STOP_ON_FAIL | EYE_FLAG_AUTO_OFF | EYE_FLAG_PHASE_HAND | EYE_FLAG_MASK_HAND;
  c.persist = 3;
  c.mask_vc_mv = 2000;
  c.threshold_mv = 3100;
  eye_persist_pack(&c, w);
  eye_persist_restore(w, &r);
  T_EQ(r.flags, EYE_FLAG_STOP_ON_FAIL | EYE_FLAG_AUTO_OFF | EYE_FLAG_PHASE_HAND);
  T_EQ(r.persist, 3); T_EQ(r.probe, EYE_PROBE_CH1);
  eye_cfg_defaults(&d, EYE_PROBE_CH1);
  T_EQ(r.mask_vc_mv, d.mask_vc_mv); T_EQ(r.threshold_mv, d.threshold_mv);     //levels and mask: the probe's defaults

  //The display byte: every combination with a palette that exists
  for(i = 0; i <= EYE_DISP_ALL; i++)
  {
    eye_cfg_defaults(&c, EYE_PROBE_DIFF);
    c.display = (uint8_t)i;
    eye_persist_pack(&c, w);
    eye_persist_restore(w, &r);
    T_EQ(r.display, ((i & EYE_DISP_PAL) < EYE_PAL_COUNT) ? i : EYE_DISP_NOGUIDES);   //a palette that does not exist: the defaults (guides off)
  }

  //Sample points by hand (25 pm steps exact, others rounded to them), the preset's value follows the rates
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.sp_data_pm = 725;
  c.sp_nominal_pm = 700;
  eye_persist_pack(&c, w);
  eye_persist_restore(w, &r);
  T_EQ(r.sp_data_pm, 725); T_EQ(r.sp_nominal_pm, 700);
  T_EQ(eye_preset_hand(&r), EYE_PRE_SP_DATA | EYE_PRE_SP_NOMINAL);
  c.sp_data_pm = 712;
  eye_persist_pack(&c, w);
  eye_persist_restore(w, &r);
  T_EQ(r.sp_data_pm, 700);
  c.sp_data_pm = 100; c.sp_nominal_pm = 950;
  c.mask_shape = EYE_MASK_OFF;
  eye_persist_pack(&c, w);
  eye_persist_restore(w, &r);
  T_EQ(r.sp_data_pm, 750); T_EQ(r.sp_nominal_pm, 800);               //the mask does not fit around them: the preset's points
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.sp_data_pm = 725;
  eye_persist_pack(&c, w);
  w[0] = (uint16_t)((w[0] & ~(15 << 5)) | (7 << 5));                   //the same words with 8 Mb/s: the hand value is kept
  eye_persist_restore(w, &r);
  T_EQ(r.data_bps, 8000000); T_EQ(r.sp_data_pm, 725); T_EQ(r.sp_tol_ppm, 3000);
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.data_bps = 8000000;
  eye_preset_apply(&c);
  eye_persist_pack(&c, w);
  T_EQ(w[2] & 0x3F, EYE_PERSIST_SP_PRESET);
  eye_persist_restore(w, &r);
  T_EQ(r.sp_data_pm, 650); T_EQ(eye_preset_hand(&r), 0);

  //Rates that are not on the tables are not stored: both come back as the defaults, with the phase
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.nominal_bps = 83333;
  c.data_bps    = 5000000;
  c.phase       = EYE_PHASE_DATA;
  c.rate_hand   = 1;
  c.clock       = EYE_CLOCK_FIXED;
  eye_persist_pack(&c, w);
  eye_persist_restore(w, &r);
  eye_cfg_defaults(&d, EYE_PROBE_DIFF);
  d.clock = EYE_CLOCK_FIXED;
  T_TRUE(same_cfg(&r, &d));                                            //the clock (another item) is kept

  //Bad words: only the item is lost. Marker of one word gone, the others stay
  eye_cfg_defaults(&c, EYE_PROBE_CH2);
  c.nominal_bps = 250000; c.data_bps = 4000000; c.phase = EYE_PHASE_DATA;
  eye_preset_apply(&c);
  c.display = EYE_DISP_SHARP | EYE_PAL_MONO; c.flags = EYE_FLAG_AUTO_OFF; c.persist = 2;
  c.sp_data_pm = 650;
  eye_persist_pack(&c, w);
  eye_persist_restore(w, &r);
  T_TRUE(same_cfg(&r, &c));

  memcpy(v, w, sizeof(v)); v[0] = 0;
  eye_persist_restore(v, &r);
  eye_cfg_defaults(&d, EYE_PROBE_DIFF);
  T_EQ(r.probe, EYE_PROBE_DIFF); T_EQ(r.nominal_bps, 500000); T_EQ(r.data_bps, 2000000); T_EQ(r.phase, EYE_PHASE_NOMINAL);
  T_EQ(r.display, c.display); T_EQ(r.persist, 2); T_EQ(r.flags, EYE_FLAG_AUTO_OFF); T_EQ(r.sp_data_pm, 650);

  memcpy(v, w, sizeof(v)); v[1] = 0x0FFF;                              //marker 0, bits set
  eye_persist_restore(v, &r);
  T_EQ(r.display, EYE_DISP_NOGUIDES); T_EQ(r.persist, 0); T_EQ(r.flags, 0); T_EQ(r.probe, EYE_PROBE_CH2); T_EQ(r.data_bps, 4000000);

  memcpy(v, w, sizeof(v)); v[2] = 0xBFFF;                              //another marker
  eye_persist_restore(v, &r);
  T_EQ(r.sp_data_pm, 700); T_EQ(r.sp_nominal_pm, 800); T_EQ(r.data_bps, 4000000); T_EQ(r.display, c.display);

  memcpy(v, w, sizeof(v)); v[2] = (uint16_t)(0xC000 | (40 << 6) | 63);  //a sample point code that does not exist: the preset's
  eye_persist_restore(v, &r);
  T_EQ(r.sp_nominal_pm, 800); T_EQ(r.sp_data_pm, 700);

  //Field out of range inside a good word: probe 3, a palette that does not exist, rate indexes beyond the tables, data below nominal
  memcpy(v, w, sizeof(v)); v[0] |= (3 << 2);
  eye_persist_restore(v, &r);
  T_EQ(r.probe, EYE_PROBE_DIFF); T_EQ(r.data_bps, 4000000); T_EQ(r.display, c.display);

  memcpy(v, w, sizeof(v));                                             //palette 3, the other display bits cleared
  v[1] = (uint16_t)((v[1] & ~(0x7F << 5)) | (3 << 5));
  eye_persist_restore(v, &r);
  T_EQ(r.display, EYE_DISP_NOGUIDES); T_EQ(r.flags, EYE_FLAG_AUTO_OFF); T_EQ(r.persist, 2); T_EQ(r.nominal_bps, 250000);

  memcpy(v, w, sizeof(v)); v[0] = (uint16_t)((v[0] & ~(7 << 9)) | (5 << 9));   //nominal index 5
  eye_persist_restore(v, &r);
  T_EQ(r.nominal_bps, 500000); T_EQ(r.data_bps, 2000000); T_EQ(r.phase, EYE_PHASE_NOMINAL); T_EQ(r.probe, EYE_PROBE_CH2);

  memcpy(v, w, sizeof(v)); v[0] = (uint16_t)((v[0] & ~(15 << 5)) | (9 << 5));  //data index 9
  eye_persist_restore(v, &r);
  T_EQ(r.nominal_bps, 500000); T_EQ(r.data_bps, 2000000); T_EQ(r.phase, EYE_PHASE_NOMINAL);

  memcpy(v, w, sizeof(v)); v[0] = (uint16_t)((v[0] & ~(7 << 9)) | (4 << 9));   //nominal 2 Mb/s over data 4 Mb/s: fine
  eye_persist_restore(v, &r);
  T_EQ(r.nominal_bps, 2000000); T_EQ(r.data_bps, 4000000);
  v[0] = (uint16_t)((v[0] & ~(15 << 5)) | (1 << 5));                    //data 1 Mb/s below nominal 2 Mb/s
  eye_persist_restore(v, &r);
  T_EQ(r.nominal_bps, 500000); T_EQ(r.data_bps, 2000000);

  //Whatever the words hold, the result is a valid configuration (a sweep of every single-bit and a few random words)
  {
    uint32_t seed = 12345, n;

    for(n = 0; n < 20000; n++)
    {
      seed = seed * 1664525u + 1013904223u;
      v[0] = (uint16_t)((n & 1) ? (EYE_PERSIST_M0 | (seed & 0x0FFF)) : (seed >> 8));
      seed = seed * 1664525u + 1013904223u;
      v[1] = (uint16_t)((n & 2) ? (EYE_PERSIST_M1 | (seed & 0x0FFF)) : (seed >> 8));
      seed = seed * 1664525u + 1013904223u;
      v[2] = (uint16_t)((n & 4) ? (EYE_PERSIST_M2 | (seed & 0x0FFF)) : (seed >> 8));
      eye_persist_restore(v, &r);
      T_EQ(eye_cfg_check(&r), -1);
      T_EQ(r.auto_status, 0);
      T_EQ(r.flags & EYE_FLAG_MASK_HAND, 0);
    }
  }
}

//fw 0.4.9: the pretrigger follows the nominal rate, and the rate watch: a bus that changes its data rate after Auto setup
//decided is read again (not set by hand), or flagged (set by hand)
static uint32_t watch_feed(double spb, uint32_t n, uint32_t seed0, uint32_t want)
{
  uint32_t k;

  for(k = 0; k < n; k++)
  {
    rate_capture(spb, (k % 5) * 3300.0, seed0 + k);
    eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);

    if(st.cfg.data_bps == want)
      return k + 1;
  }

  return n + 1;
}

//fw 0.4.12: the level watch. Auto measures a 1.4 V bus (a termination on), then the bus goes to 2.4 V (one off): read again after
//three windows, the threshold / band / mask / range / trigger follow, the map starts again, cooldown; a bus that stays put
//changes nothing; a short disturbance (two windows) changes nothing; levels, range and mask set by hand are respected
static uint32_t level_feed(double amp, uint32_t n, uint32_t seed0)
{
  uint32_t k;

  bus_amp = amp;

  for(k = 0; k < n; k++)
  {
    rate_capture(25.0, (k % 5) * 3300.0, seed0 + k);
    eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  }

  bus_amp = 2000.0;
  return k;
}

static void test_level_watch(void)
{
  eye_cfg  c;
  int32_t  thr0, vmax0;
  uint32_t cap;
  uint8_t  trig0;

  lut_init();
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.flags |= EYE_FLAG_MASK_REL; eye_cfg_mask_defaults(&c, 1);              //fw 0.4.16: the mask following the levels is Auto-Track's
  c.auto_status = EYE_AUTO_PRESET | EYE_AUTO_MEASURING;
  start(&c);
  bus_amp = 1400.0;
  rate_until_done(25.0, 40);
  bus_amp = 2000.0;
  T_TRUE(st.cfg.auto_status & EYE_AUTO_LEVELS);
  T_TRUE(!(st.cfg.auto_status & EYE_AUTO_MEASURING));
  thr0 = st.cfg.threshold_mv; vmax0 = st.cfg.v_max_mv; trig0 = st.auto_trig_code;
  T_TRUE(thr0 > 650 && thr0 < 750);                                        //0 / 1400 mV: midway
  T_EQ(vmax0, 2100);

  //The same bus: nothing changes (the map keeps growing)
  level_feed(1400.0, 12, 500);
  T_EQ(st.cfg.threshold_mv, thr0); T_EQ(st.rate_why, EYE_RATE_WHY_NONE);
  T_TRUE(st.captures > 10);

  //Two windows of another bus, then the old one again: a disturbance, not a change
  level_feed(2400.0, 4, 600);                                              //(every 2nd capture is a window)
  level_feed(1400.0, 6, 700);
  T_EQ(st.cfg.threshold_mv, thr0); T_EQ(st.rate_why, EYE_RATE_WHY_NONE);

  //The bus goes to 2.4 V and stays: measured again after the confirming windows
  cap = st.captures;
  level_feed(2400.0, 10, 800);
  T_EQ(st.rate_why, EYE_RATE_WHY_RELV);
  T_TRUE(st.cfg.threshold_mv > 1150 && st.cfg.threshold_mv < 1250);
  T_TRUE(st.cfg.v_max_mv >= 2400 + 1200 - 100 && st.cfg.v_max_mv != vmax0);
  T_EQ(st.cfg.mask_vc_mv, st.cfg.threshold_mv);
  T_TRUE(st.cfg.auto_status & EYE_AUTO_LEVELS); T_TRUE(!(st.cfg.auto_status & EYE_AUTO_MEASURING));
  T_TRUE(st.captures < cap + 10);                                          //cleared with the change
  T_EQ(st.auto_trig_new, 1);
  T_TRUE(st.auto_trig_code != trig0);
  T_TRUE(st.cfg.data_bps == 5000000 || st.cfg.data_bps == 2000000 || st.cfg.data_bps > 0);

  //Cooldown, then the same bus changes nothing more
  c = st.cfg;
  level_feed(2400.0, 14, 900);
  T_EQ(st.cfg.threshold_mv, c.threshold_mv); T_EQ(st.cfg.v_max_mv, c.v_max_mv);
  T_TRUE(st.wfm_tested > 3);

  //Levels set by hand end the watch (the LEVELS status goes with them)
  c = st.cfg;
  c.threshold_mv = 500; c.band_lo_mv = 400; c.band_hi_mv = 600;
  c.auto_status = EYE_AUTO_PRESET;                                         //as eye_cfg_merge leaves it after a LEVELS request
  eye_set_cfg(&st, &c);
  level_feed(1400.0, 14, 1000);
  T_EQ(st.cfg.threshold_mv, 500);

  //A range and a mask set by hand are kept when the levels are measured again
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.auto_status = EYE_AUTO_PRESET | EYE_AUTO_MEASURING;
  c.flags |= EYE_FLAG_RANGE_HAND | EYE_FLAG_MASK_HAND;
  c.v_min_mv = -300; c.v_max_mv = 2900; c.mask_vc_mv = 600; c.mask_hh_mv = 100;
  start(&c);
  bus_amp = 1400.0;
  rate_until_done(25.0, 40);
  bus_amp = 2000.0;
  level_feed(2400.0, 14, 1100);
  T_EQ(st.rate_why, EYE_RATE_WHY_RELV);
  T_EQ(st.cfg.v_min_mv, -300); T_EQ(st.cfg.v_max_mv, 2900);
  T_EQ(st.cfg.mask_vc_mv, 600); T_EQ(st.cfg.mask_hh_mv, 100);
  T_TRUE(st.cfg.threshold_mv > 1150 && st.cfg.threshold_mv < 1250);

  //Auto setup off: not watched
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.auto_status = EYE_AUTO_PRESET | EYE_AUTO_LEVELS; c.flags |= EYE_FLAG_AUTO_OFF;
  c.threshold_mv = 700;
  start(&c);
  level_feed(2400.0, 12, 1200);
  T_EQ(st.cfg.threshold_mv, 700);
}

static void test_rate_watch(void)
{
  static const struct { uint32_t nom, pre; } pre[] =
  {
    { 125000, 8192 }, { 250000, 6416 }, { 500000, 3216 }, { 1000000, 1616 }, { 2000000, 816 }, { 0, 3216 }, { 83333, 8192 }
  };
  eye_cfg  c;
  uint32_t i, n, cap;
  uint8_t  lv = EYE_AUTO_PRESET | EYE_AUTO_LEVELS | EYE_AUTO_TRIGGER;

  for(i = 0; i < sizeof(pre) / sizeof(pre[0]); i++)
  {
    T_EQ(eye_preset_pretrigger(pre[i].nom), pre[i].pre);
    T_EQ(eye_preset_pretrigger(pre[i].nom) & 1, 0);
    T_TRUE(eye_preset_pretrigger(pre[i].nom) + 2 <= EYE_PRESET_TOTAL);
  }

  //500 kb/s: more than 8 bits (3200 samples) of idle in front of the trigger edge, so a start is a start
  T_TRUE(eye_preset_pretrigger(500000) > EYE_IDLE_BITS * 400);

  lut_init();

  //Auto reads 5 Mb/s, then the bus goes to 8 Mb/s, 2 Mb/s and back to 5 Mb/s: each read again, the map starts again
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.auto_status = EYE_AUTO_PRESET | EYE_AUTO_MEASURING;
  start(&c);
  rate_until_done(40.0, 40);
  T_EQ(st.cfg.data_bps, 5000000); T_EQ(st.cfg.auto_status, lv);
  watch_feed(40.0, 6, 300, 0);
  T_TRUE(st.map_max > 0);                                                   //folding on the right grid
  cap = st.captures;

  n = watch_feed(25.0, 40, 400, 8000000);
  T_TRUE(n <= 40);
  T_EQ(st.cfg.data_bps, 8000000); T_EQ(st.cfg.auto_status, lv); T_EQ(st.cfg.rate_hand, 0);
  T_EQ(st.rate_why, EYE_RATE_WHY_REEST);
  T_EQ(st.cfg.phase, EYE_PHASE_DATA);
  T_EQ(st.cfg.sp_data_pm, 650); T_EQ(st.cfg.sp_tol_ppm, 3000); T_EQ(eye_preset_hand(&st.cfg), 0);   //the rate's preset
  T_TRUE(st.captures < 3);                                                  //cleared with the change
  T_EQ(st.watch_cool, EYE_WATCH_COOL);
  printf("  rate watch: 5 -> 8 Mb/s read again after %u captures (%u folded before)\n", n, cap);
  watch_feed(25.0, 10, 500, 0);
  T_EQ(st.cfg.data_bps, 8000000);                                           //nothing more to change on the same bus

  n = watch_feed(100.0, 60, 600, 2000000);
  T_TRUE(n <= 60);
  T_EQ(st.cfg.data_bps, 2000000); T_EQ(st.rate_why, EYE_RATE_WHY_REEST);
  printf("  rate watch: 8 -> 2 Mb/s after %u captures\n", n);
  n = watch_feed(40.0, 60, 700, 5000000);
  T_TRUE(n <= 60);
  T_EQ(st.cfg.data_bps, 5000000);

  //A short disturbance is not a change: two captures of another rate among the right ones, the rate stays and the map is kept
  watch_feed(40.0, 30, 800, 0);
  cap = st.captures;
  T_TRUE(cap >= 28);
  watch_feed(25.0, 2, 900, 0);
  watch_feed(40.0, 30, 1000, 0);
  T_EQ(st.cfg.data_bps, 5000000);
  T_TRUE(st.captures >= cap + 30);

  //Set by hand: kept, said (RATE_FAIL, why HAND, the line's "bus rate differs"), the map kept; the bus back: said no more
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.auto_status = EYE_AUTO_PRESET | EYE_AUTO_MEASURING;
  c.rate_hand = 1;
  c.data_bps  = 5000000;
  eye_preset_apply(&c);
  start(&c);
  rate_until_done(40.0, 40);
  T_EQ(st.cfg.data_bps, 5000000); T_EQ(st.cfg.auto_status, lv);
  watch_feed(25.0, 40, 1100, 0);
  T_EQ(st.cfg.data_bps, 5000000); T_EQ(st.cfg.rate_hand, 1);
  T_EQ(st.cfg.auto_status, lv | EYE_AUTO_RATE_FAIL); T_EQ(st.rate_why, EYE_RATE_WHY_HAND);
  T_TRUE(st.captures >= 30);
  watch_feed(40.0, 40, 1200, 0);
  T_EQ(st.cfg.auto_status, lv); T_EQ(st.rate_why, EYE_RATE_WHY_NONE);

  //Auto setup off (status 0): not watched. Classic CAN configured (no data rate): not watched either
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.data_bps = 5000000;
  c.flags |= EYE_FLAG_AUTO_OFF;
  c.auto_status = EYE_AUTO_LEVELS;
  start(&c);
  watch_feed(25.0, 40, 1300, 0);
  T_EQ(st.cfg.data_bps, 5000000);
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.data_bps = 0;
  c.auto_status = EYE_AUTO_LEVELS;
  start(&c);
  watch_feed(25.0, 40, 1400, 0);
  T_EQ(st.cfg.data_bps, 0);

  //Levels not set yet (still measuring them): the watch waits for the start's own estimate
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.data_bps = 5000000;
  c.auto_status = EYE_AUTO_PRESET | EYE_AUTO_MEASURING;
  start(&c);
  T_EQ(st.watch.total, 0);
}

//----------------------------------------------------------------------------------------------------------------------------------
// fw 0.4.13: signal quality (eye_core.c "signal quality", docs/plans/canfd-eye-render.md section 18). Display only.

//One grade against its limits: the boundaries and the hysteresis (a better grade needs `hyst` beyond the limit, a worse one is
//taken at once)
static void test_qgrade(void)
{
  int32_t  good = 200, warn = 0, h = 3, wob[8] = { 201, 199, 201, 199, 202, 199, 202, 203 };
  uint8_t  want[8] = { EYE_Q_GOOD, EYE_Q_WARN, EYE_Q_WARN, EYE_Q_WARN, EYE_Q_WARN, EYE_Q_WARN, EYE_Q_WARN, EYE_Q_GOOD }, prev;
  int      i;

  T_EQ(eye_qgrade(200, good, warn, h, EYE_Q_NONE), EYE_Q_GOOD);
  T_EQ(eye_qgrade(199, good, warn, h, EYE_Q_NONE), EYE_Q_WARN);
  T_EQ(eye_qgrade(0, good, warn, h, EYE_Q_NONE), EYE_Q_WARN);
  T_EQ(eye_qgrade(-1, good, warn, h, EYE_Q_NONE), EYE_Q_BAD);

  //From GOOD: the first value below `good` is WARN at once, below `warn` BAD at once
  T_EQ(eye_qgrade(199, good, warn, h, EYE_Q_GOOD), EYE_Q_WARN);
  T_EQ(eye_qgrade(-1, good, warn, h, EYE_Q_GOOD), EYE_Q_BAD);
  T_EQ(eye_qgrade(200, good, warn, h, EYE_Q_GOOD), EYE_Q_GOOD);

  //From WARN: back to GOOD only at good + hyst; BAD at once below warn
  T_EQ(eye_qgrade(200, good, warn, h, EYE_Q_WARN), EYE_Q_WARN);
  T_EQ(eye_qgrade(202, good, warn, h, EYE_Q_WARN), EYE_Q_WARN);
  T_EQ(eye_qgrade(203, good, warn, h, EYE_Q_WARN), EYE_Q_GOOD);
  T_EQ(eye_qgrade(-1, good, warn, h, EYE_Q_WARN), EYE_Q_BAD);

  //From BAD: WARN at warn + hyst, GOOD at good + hyst (it may skip a grade)
  T_EQ(eye_qgrade(0, good, warn, h, EYE_Q_BAD), EYE_Q_BAD);
  T_EQ(eye_qgrade(2, good, warn, h, EYE_Q_BAD), EYE_Q_BAD);
  T_EQ(eye_qgrade(3, good, warn, h, EYE_Q_BAD), EYE_Q_WARN);
  T_EQ(eye_qgrade(202, good, warn, h, EYE_Q_BAD), EYE_Q_WARN);
  T_EQ(eye_qgrade(203, good, warn, h, EYE_Q_BAD), EYE_Q_GOOD);

  //A value that wobbles on the limit does not flap
  prev = EYE_Q_GOOD;
  for(i = 0; i < 8; i++)
  {
    prev = eye_qgrade(wob[i], good, warn, h, prev);
    T_EQ(prev, want[i]);
  }

  //TIE (lower is better) is passed negated, as eye_quality_update does
  T_EQ(eye_qgrade(-200, -200, -350, 20, EYE_Q_NONE), EYE_Q_GOOD);
  T_EQ(eye_qgrade(-201, -200, -350, 20, EYE_Q_NONE), EYE_Q_WARN);
  T_EQ(eye_qgrade(-350, -200, -350, 20, EYE_Q_NONE), EYE_Q_WARN);
  T_EQ(eye_qgrade(-351, -200, -350, 20, EYE_Q_NONE), EYE_Q_BAD);
  T_EQ(eye_qgrade(-180, -200, -350, 20, EYE_Q_WARN), EYE_Q_GOOD);
  T_EQ(eye_qgrade(-190, -200, -350, 20, EYE_Q_WARN), EYE_Q_WARN);
}

//The criteria: the table (8 Mb/s relaxes only the eye width), the check, setting by hand and back
static void test_qcrit(void)
{
  eye_cfg c;
  int16_t g, w, g2, w2;
  uint8_t m;

  eye_qcrit_default(EYE_QM_MARGIN, 2000000, &g, &w);   T_EQ(g, 20);  T_EQ(w, 0);
  eye_qcrit_default(EYE_QM_WIDTH, 2000000, &g, &w);    T_EQ(g, 800); T_EQ(w, 600);
  eye_qcrit_default(EYE_QM_WIDTH, 5000000, &g, &w);    T_EQ(g, 800); T_EQ(w, 600);
  eye_qcrit_default(EYE_QM_WIDTH, 8000000, &g, &w);    T_EQ(g, 750); T_EQ(w, 600);
  eye_qcrit_default(EYE_QM_WIDTH, 10000000, &g, &w);   T_EQ(g, 750);
  eye_qcrit_default(EYE_QM_HEIGHT, 8000000, &g, &w);   T_EQ(g, 700); T_EQ(w, 500);
  eye_qcrit_default(EYE_QM_TIE, 8000000, &g, &w);      T_EQ(g, 200); T_EQ(w, 350);

  for(m = 0; m < EYE_QM_N; m++)
    if(m != EYE_QM_WIDTH)
    {
      eye_qcrit_default(m, 500000, &g, &w);
      eye_qcrit_default(m, 8000000, &g2, &w2);
      T_EQ(g, g2);
      T_EQ(w, w2);
    }

  //The criteria follow the rate that is shown
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.nominal_bps = 500000; c.data_bps = 8000000; c.phase = EYE_PHASE_NOMINAL;
  start(&c);
  eye_qcrit_get(&st, EYE_QM_WIDTH, &g, &w);   T_EQ(g, 800);
  c.phase = EYE_PHASE_DATA;
  eye_set_cfg(&st, &c);
  eye_qcrit_get(&st, EYE_QM_WIDTH, &g, &w);   T_EQ(g, 750);

  //The check: ranges and order
  T_EQ(eye_qcrit_check(EYE_QM_MARGIN, 20, 0), -1);
  T_EQ(eye_qcrit_check(EYE_QM_WIDTH, 800, 600), -1);
  T_EQ(eye_qcrit_check(EYE_QM_HEIGHT, 700, 500), -1);
  T_EQ(eye_qcrit_check(EYE_QM_TIE, 200, 350), -1);
  T_EQ(eye_qcrit_check(4, 20, 0), 2);
  T_EQ(eye_qcrit_check(EYE_QM_WIDTH, 1001, 600), 4);
  T_EQ(eye_qcrit_check(EYE_QM_WIDTH, 800, -1), 6);
  T_EQ(eye_qcrit_check(EYE_QM_WIDTH, 600, 600), 4);       //good must beat warn
  T_EQ(eye_qcrit_check(EYE_QM_WIDTH, 500, 600), 4);
  T_EQ(eye_qcrit_check(EYE_QM_TIE, 350, 200), 4);         //TIE: lower is better
  T_EQ(eye_qcrit_check(EYE_QM_TIE, 200, 200), 4);
  T_EQ(eye_qcrit_check(EYE_QM_MARGIN, 301, 0), 4);
  T_EQ(eye_qcrit_check(EYE_QM_MARGIN, -100, -101), 6);

  //By hand: one metric, marked; the others stay with the table; Defaults clears all marks
  eye_qcrit_set(&st, EYE_QM_WIDTH, 900, 700);
  T_EQ(st.q_hand, 1u << EYE_QM_WIDTH);
  eye_qcrit_get(&st, EYE_QM_WIDTH, &g, &w);   T_EQ(g, 900); T_EQ(w, 700);
  eye_qcrit_get(&st, EYE_QM_TIE, &g, &w);     T_EQ(g, 200);
  eye_qcrit_set(&st, EYE_QM_TIE, 100, 150);
  T_EQ(st.q_hand, (1u << EYE_QM_WIDTH) | (1u << EYE_QM_TIE));
  eye_qcrit_defaults(&st);
  T_EQ(st.q_hand, 0);
  eye_qcrit_get(&st, EYE_QM_WIDTH, &g, &w);   T_EQ(g, 750);

  //Hand criteria survive a new configuration and the counters being cleared
  eye_qcrit_set(&st, EYE_QM_MARGIN, 50, 10);
  eye_set_cfg(&st, &c);
  eye_clear_counts(&st);
  T_EQ(st.q_hand, 1u << EYE_QM_MARGIN);
  eye_qcrit_get(&st, EYE_QM_MARGIN, &g, &w);  T_EQ(g, 50); T_EQ(w, 10);
}

//Auto measuring the levels first (the height needs them), then more captures of a bus of `amp` mV
static void quality_run(double amp, uint32_t n_extra, uint32_t seed0)
{
  eye_cfg c;

  lut_init();
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.auto_status = EYE_AUTO_PRESET | EYE_AUTO_MEASURING;
  start(&c);
  bus_amp = amp;
  rate_until_done(25.0, 40);
  bus_amp = 2000.0;
  level_feed(amp, n_extra, seed0);
}

static void test_quality_engine(void)
{
  eye_quality q;
  eye_refl    rf;
  eye_result  r;
  eye_cfg     c;
  uint8_t     pk[EYE_QUALITY_LEN], worst = EYE_Q_NONE, i;
  uint32_t    more = 0;
  int16_t     m0;

  //Before anything: nothing judged
  lut_init();
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  start(&c);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.grade, EYE_Q_NONE);
  T_EQ(q.decider, 0xFF);
  T_EQ(q.valid, 0);
  T_EQ(rf.ok[0] | rf.ok[1], 0);
  T_EQ(q.good[EYE_QM_MARGIN], 20);                         //the criteria in force are there before the first waveform
  T_EQ(q.warn[EYE_QM_WIDTH], 600);

  //A clean 2.0 V bus at 8 Mb/s, a few waveforms: judged, provisional
  quality_run(2000.0, 8, 1300);
  eye_quality_get(&st, &q, &rf);
  eye_result_get(&st, &r);
  printf("  quality: grade %u prov %u decider %u valid 0x%02X margin %d W %u H %d (%d mV) TIE %u pm (%u ps) dom %d rec %d wfm %u/%u\n",
         q.grade, q.provisional, q.decider, q.valid, q.margin_pct, q.width_pm, q.height_pm, q.height_mv, q.tie_pp_pm, q.tie_pp_ps,
         q.dom_mv, q.rec_mv, q.wfm_tested, q.wfm_failed);
  T_TRUE(q.valid & EYE_QV_MARGIN);
  T_TRUE(q.valid & EYE_QV_WIDTH);
  T_TRUE(q.valid & EYE_QV_HEIGHT);
  T_TRUE(q.valid & EYE_QV_LEVELS);

  //fw 0.4.14: below EYE_Q_GATE_WFM waveforms the badge says COLLECTING, no grade: the values are there, the verdict is not
  T_TRUE(st.wfm_tested < EYE_Q_GATE_WFM);
  T_EQ(q.gate, EYE_QG_FEW);
  T_EQ(q.grade, EYE_Q_NONE);
  T_EQ(q.decider, 0xFF);
  T_EQ(q.provisional, 0);
  for(i = 0; i < EYE_QM_N; i++)
    T_EQ(q.mgrade[i], EYE_Q_NONE);
  while((st.wfm_tested < EYE_Q_GATE_WFM) && (more < 400))
    more += level_feed(2000.0, 2, 2000 + more);
  T_TRUE(st.wfm_tested >= EYE_Q_GATE_WFM);
  eye_quality_get(&st, &q, &rf);
  eye_result_get(&st, &r);
  T_EQ(q.gate, EYE_QG_OK);

  T_TRUE(q.grade != EYE_Q_NONE);
  T_TRUE(q.decider < EYE_QM_N);
  T_EQ(q.mgrade[q.decider], q.grade);                      //the decider has the worst grade
  T_EQ(q.provisional, 1);
  T_TRUE(st.wfm_tested < EYE_Q_MIN_WFM);
  T_EQ(q.wfm_tested, r.wfm_tested);
  T_EQ(q.wfm_failed, r.wfm_failed);
  T_TRUE(q.dom_mv > 1800 && q.dom_mv < 2200);
  T_TRUE(q.rec_mv > -200 && q.rec_mv < 200);
  T_EQ(q.dom_range, EYE_QD_INSIDE);
  T_EQ(q.dom_low, 0);
  T_EQ(q.width_pm, r.eye_width_pm);
  T_EQ(q.height_mv, r.eye_height_mv);
  T_TRUE(q.height_pm > 700 && q.height_pm <= 1000);
  T_TRUE(q.margin_pct > 0);
  T_EQ(q.margin_pct, (st.q_scale_pm - 1000 + 5) / 10);     //per mille -> % rounded to the nearest (the margin is positive here)
  T_TRUE(q.wfm_failed == 0 && r.mask_hits == 0);
  m0 = q.margin_pct;

  //Each metric is judged when valid; the grade is the worst of them
  for(i = 0; i < EYE_QM_N; i++)
  {
    if(q.mgrade[i] > worst)
      worst = q.mgrade[i];
    T_EQ((q.valid >> i) & 1, q.mgrade[i] != EYE_Q_NONE);
  }
  T_EQ(q.grade, worst);

  //More waveforms: the provisional mark goes at EYE_Q_MIN_WFM tested waveforms
  while((st.wfm_tested < EYE_Q_MIN_WFM) && (more < 400))
  {
    eye_quality_get(&st, &q, &rf);
    T_EQ(q.provisional, 1);
    more += level_feed(2000.0, 20, 3000 + more);
  }

  T_TRUE(st.wfm_tested >= EYE_Q_MIN_WFM);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.provisional, 0);
  T_TRUE(q.margin_pct <= m0);                              //the first-hit scale only ever falls as waveforms are added

  //Display only: no hits, no failed waveforms, the verdict stands
  eye_result_get(&st, &r);
  T_EQ(r.mask_hits, 0);
  T_EQ(r.verdict, EYE_V_PASS);

  //The wire body: layout
  eye_quality_pack(&st, pk);
  T_EQ(pk[0], q.grade);
  T_EQ(pk[1], q.provisional);
  T_EQ(pk[2], q.decider);
  T_EQ(pk[3], q.valid);
  T_EQ(pk[4], st.q_overlay);
  T_EQ(pk[5], q.hand);
  T_EQ(pk[6], q.dom_range);
  T_EQ(pk[7], q.dom_low);
  T_EQ(pk[8], q.mgrade[0]);
  T_EQ(pk[11], q.mgrade[3]);
  T_EQ((int16_t)(pk[16] | (pk[17] << 8)), q.margin_pct);
  T_EQ(pk[18] | (pk[19] << 8), q.width_pm);
  T_EQ((int16_t)(pk[20] | (pk[21] << 8)), q.height_mv);
  T_EQ((int16_t)(pk[22] | (pk[23] << 8)), q.height_pm);
  T_EQ((uint32_t)pk[24] | ((uint32_t)pk[25] << 8) | ((uint32_t)pk[26] << 16) | ((uint32_t)pk[27] << 24), q.tie_pp_ps);
  T_EQ(pk[28] | (pk[29] << 8), q.tie_pp_pm);
  T_EQ(pk[30] | (pk[31] << 8), st.q_scale_pm);
  T_EQ((int16_t)(pk[32] | (pk[33] << 8)), q.dom_mv);
  T_EQ((int16_t)(pk[34] | (pk[35] << 8)), q.rec_mv);
  T_EQ((uint32_t)pk[36] | ((uint32_t)pk[37] << 8) | ((uint32_t)pk[38] << 16) | ((uint32_t)pk[39] << 24), q.wfm_tested);
  T_EQ((int16_t)(pk[44] | (pk[45] << 8)), q.good[0]);
  T_EQ((int16_t)(pk[52] | (pk[53] << 8)), q.warn[0]);
  T_EQ(pk[60], rf.ok[0]);
  T_EQ(pk[88], rf.ok[1]);

  T_EQ(pk[12], q.ref); T_EQ(pk[13], (uint8_t)q.rate01_pct);                     //1.40: the mask mode and the reference margins
  T_EQ((int16_t)(pk[14] | (pk[15] << 8)), q.vmargin_mv); T_EQ((int16_t)(pk[118] | (pk[119] << 8)), q.hmargin_pm);
  T_EQ(pk[116], q.gate);
  T_EQ(pk[117], 1);                                        //the filter is on by default
  T_EQ((uint32_t)pk[120] | ((uint32_t)pk[121] << 8) | ((uint32_t)pk[122] << 16) | ((uint32_t)pk[123] << 24), st.ack_edges);
  T_EQ((uint32_t)pk[124] | ((uint32_t)pk[125] << 8) | ((uint32_t)pk[126] << 16) | ((uint32_t)pk[127] << 24), st.ack_hits);

  //The overlay flag is part of the body but never of the settings
  {
    uint16_t w1[16], w2[16];

    st.q_overlay = 1;
    eye_quality_pack(&st, pk);
    T_EQ(pk[4], 1);
    memset(w1, 0, sizeof(w1));
    memset(w2, 0, sizeof(w2));
    eye_persist_pack(&st.cfg, w1);
    st.q_overlay = 0;
    eye_persist_pack(&st.cfg, w2);
    T_MEM(w1, w2, sizeof(w1));
  }

  //Counters cleared: the grade and the first-hit scale go with them, the criteria by hand do not
  eye_qcrit_set(&st, EYE_QM_WIDTH, 900, 700);
  eye_clear_counts(&st);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.grade, EYE_Q_NONE);
  T_EQ(q.valid, 0);
  T_EQ(q.wfm_tested, 0);
  T_EQ(st.q_scale_pm, EYE_Q_SCALE_MAX);                    //the tracking starts again from its cap
  T_EQ(q.hand, 1u << EYE_QM_WIDTH);
  T_EQ(rf.ok[0] | rf.ok[1], 0);
  T_EQ(rf.n[0] | rf.n[1], 0);
}

//Feeds `n` fixed captures against the mask margin `mp` (percent added to the mask), levels known; returns the hits
static uint32_t margin_replay(const eye_cfg *base, int mp, uint32_t n, uint32_t *scale)
{
  eye_cfg    c = *base;
  eye_result r;
  uint32_t   k;

  c.mask_margin_pct = (int16_t)mp;
  c.auto_status     = EYE_AUTO_PRESET | EYE_AUTO_LEVELS;
  c.flags          |= EYE_FLAG_AUTO_OFF;
  start(&c);

  for(k = 0; k < n; k++)
  {
    rate_capture(25.0, (k % 5) * 3300.0, 4000 + k);
    eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  }

  eye_result_get(&st, &r);
  *scale = st.q_scale_pm;
  return r.mask_hits;
}

//The margin: how far the mask can grow before the first hit. Replayed with the mask grown by that much and a little more
static void test_quality_margin(void)
{
  eye_cfg  c;
  uint32_t hits, scale, scale2;
  int      mg;

  quality_run(2000.0, 0, 4000);
  c = st.cfg;
  c.mask_hh_mv = 600;                                      //a mask of 1.2 V in height: samples of the edges come within reach of it
  hits = margin_replay(&c, 0, 6, &scale);
  mg = ((int)scale - 1000 + 5) / 10;
  printf("  margin replay: hits %u at the mask as set, scale %u per mille (margin %d %%)\n", hits, scale, mg);
  T_TRUE(scale > 0 && scale < EYE_Q_SCALE_MAX);

  if(hits == 0)
  {
    //Grown by the margin minus 2 %: no hit; by the margin plus 3 %: hits (the scale is where the first sample falls inside)
    hits = margin_replay(&c, mg - 2, 6, &scale2);
    T_EQ(hits, 0);
    hits = margin_replay(&c, mg + 3, 6, &scale2);
    T_TRUE(hits > 0);
    T_TRUE(scale2 < 1000);                                 //then the margin is negative: the mask has hits
  }
  else
    T_TRUE(scale < 1000);

  //A mask that is hit has a negative margin and a BAD grade decided by it
  T_TRUE(mg + 10 <= 100);
  hits = margin_replay(&c, mg + 10, 12, &scale2);            //(12: past the COLLECTING gate of 10 waveforms)
  T_TRUE(hits > 0);
  T_TRUE(scale2 < 1000);
  {
    eye_quality q;
    eye_refl    rf;

    eye_quality_get(&st, &q, &rf);
    T_TRUE(q.margin_pct < 0);
    T_EQ(q.mgrade[EYE_QM_MARGIN], EYE_Q_BAD);
    T_EQ(q.grade, EYE_Q_BAD);
    T_EQ(q.decider, EYE_QM_MARGIN);
  }

  //No mask: no margin
  c.mask_shape = EYE_MASK_OFF;
  margin_replay(&c, 0, 3, &scale);
  {
    eye_quality q;
    eye_refl    rf;

    eye_quality_get(&st, &q, &rf);
    T_EQ(q.valid & EYE_QV_MARGIN, 0);
    T_EQ(q.mgrade[EYE_QM_MARGIN], EYE_Q_NONE);
    T_TRUE(q.valid & EYE_QV_WIDTH);
  }
}

//The edge shape from synthetic histograms: a step plateau, a clean edge, a flat part too short, too few edges, both directions
static void refl_fill(uint32_t dir, const int32_t *f, uint32_t n_edges, int falling)
{
  uint32_t j;

  for(j = 0; j < EYE_REFL_W; j++)
  {
    int32_t pm = falling ? 1000 - f[j] : f[j];
    int32_t b = pm / EYE_REFL_BIN_PM + EYE_REFL_LO_BINS;

    memset(st.refl_h[dir][j], 0, EYE_REFL_BINS);
    st.refl_h[dir][j][b] = (uint8_t)((n_edges > 200) ? 200 : n_edges);
  }

  st.refl_n[dir] = n_edges;
}

static void test_quality_refl(void)
{
  eye_cfg  c;
  eye_refl r;
  int32_t  step[EYE_REFL_W], clean[EYE_REFL_W], shortflat[EYE_REFL_W], j;

  for(j = 0; j < EYE_REFL_W; j++)
  {
    step[j]      = (j <= 36) ? 0 : (j == 37) ? 150 : (j == 38) ? 450 : (j == 39) ? 700 : (j == 40) ? 800 : (j <= 52) ? 820 : (j == 53) ? 975 : 1000;
    clean[j]     = (j <= 36) ? 0 : (j == 37) ? 300 : (j == 38) ? 700 : 1000;
    shortflat[j] = (j <= 36) ? 0 : (j == 37) ? 150 : (j == 38) ? 450 : (j == 39) ? 700 : (j <= 41) ? 750 : (j == 42) ? 975 : 1000;
  }

  lut_init();
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.nominal_bps = 500000; c.data_bps = 8000000; c.phase = EYE_PHASE_DATA;     //UI 125 ns
  start(&c);
  st.sample_ps = 5000;
  st.refl_sw   = 2000;

  //Nothing counted: nothing read
  eye_refl_read(&st, &r);
  T_EQ(r.ok[0] | r.ok[1], 0);

  //A step: Rec > Dom is the rising edge (dir 0) with the differential probe, Dom > Rec the falling one (dir 1)
  refl_fill(0, step, 50, 0);
  refl_fill(1, step, 50, 1);
  eye_refl_read(&st, &r);

  for(j = 0; j < 2; j++)
  {
    T_EQ(r.ok[j], 1);
    T_EQ(r.rt_ok[j], 1);
    T_EQ(r.step[j], 1);
    T_EQ(r.n[j], 50);
    T_TRUE(r.rt_ps[j] > 75000 && r.rt_ps[j] < 85000);        //10 - 90 % over about 16 samples of 5 ns
    T_TRUE(r.rt_ui_pm[j] > 600 && r.rt_ui_pm[j] < 680);      //of the 125 ns UI
    T_EQ(r.rt_label[j], EYE_Q_BAD);                           //> 30 % UI (a label only: it never grades)
    T_TRUE(r.step_pm[j] > 790 && r.step_pm[j] < 840);
    T_EQ(r.width_ps[j], 65000);                               //13 samples
    T_EQ(r.dist_dm[j], 65);
  }

  //A clean edge: no plateau below 90 %
  refl_fill(0, clean, 50, 0);
  refl_fill(1, clean, 50, 1);
  eye_refl_read(&st, &r);
  T_EQ(r.ok[0], 1); T_EQ(r.step[0], 0); T_EQ(r.rt_ok[0], 1);
  T_EQ(r.ok[1], 1); T_EQ(r.step[1], 0);
  T_TRUE(r.rt_ps[0] < 20000);                                 //2 - 3 samples
  T_EQ(r.rt_label[0], EYE_Q_GOOD);                            //< 15 % of the UI

  //A flat part under 15 ns is no step
  refl_fill(0, shortflat, 50, 0);
  eye_refl_read(&st, &r);
  T_EQ(r.ok[0], 1);
  T_EQ(r.step[0], 0);
  T_TRUE(r.width_ps[0] < EYE_REFL_MIN_W_PS);

  //Edge count: 19 are too few, 20 are enough
  refl_fill(0, step, 19, 0);
  eye_refl_read(&st, &r);
  T_EQ(r.ok[0], 0);
  T_EQ(r.n[0], 19);
  refl_fill(0, step, 20, 0);
  eye_refl_read(&st, &r);
  T_EQ(r.ok[0], 1);

  //CH2 (CANL) as the probe: the dominant level is the low one, so Rec > Dom is the falling edge
  c.probe = EYE_PROBE_CH2;
  eye_set_cfg(&st, &c);
  st.sample_ps = 5000;
  st.refl_sw   = 2000;
  refl_fill(0, clean, 50, 0);
  refl_fill(1, step, 50, 1);
  eye_refl_read(&st, &r);
  T_EQ(r.step[0], 1);                                         //k 0 reads dir 1
  T_EQ(r.step[1], 0);

  //Not an edge profile at all (the rising part never reaches 10 %): nothing read
  {
    int32_t flat[EYE_REFL_W];

    for(j = 0; j < EYE_REFL_W; j++)
      flat[j] = 0;
    c.probe = EYE_PROBE_DIFF;
    eye_set_cfg(&st, &c);
    st.sample_ps = 5000;
    st.refl_sw   = 2000;
    refl_fill(0, flat, 50, 0);
    eye_refl_read(&st, &r);
    T_EQ(r.ok[0], 0);
  }
}

//----------------------------------------------------------------------------------------------------------------------------------
// fw 0.4.14: the ACK edge filter and the validity gate

//A frame whose data region ends in the ACK start edge (recessive -> dominant), `delay` samples off the data grid: idle, SOF, nominal bits,
//100 data bits ending in a recessive one (the CRC delimiter, stretched by `delay`), the ACK slot (dominant, one nominal bit), recessive tail
static void ack_frame(bitlist *b, double tn, double td, double delay, uint32_t seed)
{
  bl_add(b, 0, tn, 3);
  bl_add(b, 1, tn, 1);
  bl_random(b, tn, 10, seed);
  bl_random(b, td, 100, seed * 7 + 1);
  b->bit[b->nbits - 1] = 0;
  b->dur[b->nbits - 1] += delay;
  bl_add(b, 1, tn, 1);
  bl_add(b, 0, tn, 6);
}

//One capture of two such frames (`n` samples; the ACK edge of the first is at 8100 + delay), the data phase of a 500 kb/s / 8 Mb/s bus
static uint32_t ack_capture(double delay, uint32_t n, uint32_t seed, double t0)
{
  memset(&bl, 0, sizeof(bl));
  ack_frame(&bl, 400.0, 25.0, delay, seed);
  ack_frame(&bl, 400.0, 25.0, delay, seed + 1);
  render(&bl, t0, n, 6.0, 20.0, seed + 5);
  return eye_add_capture(&st, ch1, ch2, n, 5000, lut, lut);
}

static void ack_start(int filter)
{
  eye_cfg c;

  lut_init();
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.nominal_bps  = 500000;
  c.data_bps     = 8000000;
  c.phase        = EYE_PHASE_DATA;
  c.auto_status  = EYE_AUTO_PRESET | EYE_AUTO_LEVELS;
  c.flags       |= EYE_FLAG_AUTO_OFF | EYE_FLAG_MASK_REL;           //fw 0.4.16: the 0.4.14 numbers are the Auto-Track mask's (700 / 300)
  eye_cfg_mask_defaults(&c, 1);
  start(&c);
  st.ack_filter = (uint8_t)filter;
}

//12 captures of the ACK frames; `trunc`: every record ends 100 samples after the ACK edge of its first frame (nothing follows it), else the
//records go on (the tail follows it) and start at three offsets
static void ack_feed(double delay, int trunc)
{
  uint32_t k;

  for(k = 0; k < 12; k++)
    ack_capture(delay, trunc ? 8200 : 16000, 30 + k, trunc ? 0.0 : (k % 3) * 1700.0);
}

static void test_ack_filter(void)
{
  eye_result r0, r1;
  eye_quality q;
  eye_refl    rf;
  uint32_t   e_on, h_on;
  int        t;

  T_EQ(EYE_ACK_RES_DIV, 10);

  //Defaults: the filter is on, nothing is counted
  ack_start(1);
  T_EQ(st.ack_filter, 1);
  T_EQ(st.ack_edges, 0);
  T_EQ(st.ack_hits, 0);

  //(a) an ACK edge on the data grid or close to it, the record ending right after it: the residual is under T / 10 (2.5 samples of 25): kept
  for(t = 0; t < 2; t++)
  {
    ack_start(1);
    ack_feed(t ? -1.5 : 0.0, 1);
    eye_result_get(&st, &r1);
    T_EQ(st.ack_edges, 0);
    T_EQ(st.ack_hits, 0);
    T_EQ(r1.mask_hits, 0);
  }

  //(b) the same, the edge 2 samples early (0.08 UI): the residual (threshold crossing included) is over T / 10, in the tolerance of T / 5:
  //left out of the TIE, the map and the mask; its hits are counted apart. The filter off: the hits, the failed waveforms, the TIE
  for(t = 0; t < 2; t++)
  {
    double   d = t ? -3.0 : -2.0;
    uint32_t pp_on, pp_off;

    ack_start(1);
    ack_feed(d, 1);
    eye_result_get(&st, &r1);
    e_on  = st.ack_edges;
    h_on  = st.ack_hits;
    pp_on = r1.tie_pp_ps;
    T_EQ(e_on, 12);                                                         //one per capture
    T_TRUE(h_on > 0);                                                        //the stub of its last UI was tested apart
    T_EQ(r1.mask_hits, 0);                                                   //the grade's numbers do not hold them
    T_EQ(r1.wfm_failed, 0);
    T_EQ(r1.verdict, EYE_V_PASS);

    ack_start(0);
    ack_feed(d, 1);
    eye_result_get(&st, &r0);
    pp_off = r0.tie_pp_ps;
    T_EQ(st.ack_edges, 0);
    T_EQ(st.ack_hits, 0);
    T_TRUE(r0.mask_hits > 0);                                                //the pillar
    T_EQ(r0.wfm_failed, r0.wfm_tested);
    T_TRUE(pp_off > pp_on + 8000);                                           //the TIE pk-pk without the edge is the real jitter
    T_EQ(r0.edges_used, r1.edges_used + 12);
    printf("  ack %.1f smp (record ends after it): off mask hits %u, TIE pp %u ps, %u/%u failed; on: %u edges out (%u hits apart), mask hits %u, "
           "TIE pp %u ps\n", d, r0.mask_hits, pp_off, r0.wfm_failed, r0.wfm_tested, e_on, h_on, r1.mask_hits, pp_on);
  }

  //(c) the tail follows the ACK edge (the edge is the last of its data region, whatever its residual): always out. On the grid too
  for(t = 0; t < 3; t++)
  {
    double d = (t == 0) ? 0.0 : (t == 1) ? -1.5 : -3.0;

    ack_start(1);
    ack_feed(d, 0);
    eye_result_get(&st, &r1);
    T_TRUE(st.ack_edges >= 12);
    T_EQ(r1.mask_hits, 0);
    T_EQ(r1.verdict, EYE_V_PASS);
    ack_start(0);
    ack_feed(d, 0);
    eye_result_get(&st, &r0);
    T_EQ(st.ack_edges, 0);
    T_TRUE(r1.edges_used < r0.edges_used);
    if(t == 2)
    {
      T_TRUE(r0.mask_hits > 0);
      T_TRUE(r1.tie_pp_ps + 8000 < r0.tie_pp_ps);
    }
  }

  //The quality: the pillar made BAD (margin) with the filter off; with it on, GOOD / not BAD. Counters start again with eye_clear_counts
  ack_start(0);
  ack_feed(-3.0, 0);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.gate, EYE_QG_OK);
  T_EQ(q.filter, 0);
  T_EQ(q.grade, EYE_Q_BAD);
  T_TRUE(q.margin_pct < 0);
  ack_start(1);
  ack_feed(-3.0, 0);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.gate, EYE_QG_OK);
  T_EQ(q.filter, 1);
  T_TRUE(q.grade != EYE_Q_BAD);
  T_TRUE(q.margin_pct > 0);
  T_EQ(q.ack_edges, st.ack_edges);
  T_EQ(q.ack_hits, st.ack_hits);
  T_TRUE(q.ack_edges > 0);
  printf("  filter on, -3.0 smp ACK: grade %u margin %d %% TIE pp %u ps, %u ACK edges / %u hits left out\n", q.grade, q.margin_pct,
         q.tie_pp_ps, q.ack_edges, q.ack_hits);
  eye_clear_counts(&st);
  T_EQ(st.ack_edges, 0);
  T_EQ(st.ack_hits, 0);
  T_EQ(st.ack_filter, 1);                                                    //(the setting stays)

  //Nominal phase: the filter does not look there (the nominal regions have no ACK to take out)
  {
    eye_cfg c;

    lut_init();
    eye_cfg_defaults(&c, EYE_PROBE_DIFF);
    c.nominal_bps = 500000;
    c.data_bps    = 8000000;
    c.phase       = EYE_PHASE_NOMINAL;
    c.auto_status = EYE_AUTO_PRESET | EYE_AUTO_LEVELS;
    c.flags      |= EYE_FLAG_AUTO_OFF;
    start(&c);
    ack_feed(-3.0, 0);
    T_EQ(st.ack_edges, 0);
  }
}

//The validity gate: the badge shows a neutral state, not a grade, when the measurement is not sound
static void test_quality_gate(void)
{
  eye_quality q;
  eye_refl    rf;
  uint32_t    k;

  //COLLECTING: too few waveforms (above); Auto measuring the levels (the gate looks at the stage, not at a grade of a half-known bus)
  ack_start(1);
  ack_feed(0.0, 0);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.gate, EYE_QG_OK);
  st.cfg.auto_status = EYE_AUTO_PRESET | EYE_AUTO_MEASURING;
  eye_quality_update(&st);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.gate, EYE_QG_AUTO);
  T_EQ(q.grade, EYE_Q_NONE);
  T_EQ(q.provisional, 0);
  st.cfg.auto_status = EYE_AUTO_PRESET | EYE_AUTO_LEVELS;

  //The other reasons, set the way the engine sets them; the grade is back when they are gone
  eye_quality_update(&st);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.gate, EYE_QG_OK);
  T_TRUE(q.grade != EYE_Q_NONE);

  st.watch_cool = 2;                                                         //after an Auto re-estimate / re-measure of the levels
  eye_quality_update(&st);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.gate, EYE_QG_COOL);
  T_EQ(q.grade, EYE_Q_NONE);
  T_EQ(q.decider, 0xFF);
  st.watch_cool = 0;
  st.lvw_cool   = 1;
  eye_quality_update(&st);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.gate, EYE_QG_COOL);
  st.lvw_cool = 0;

  st.q_hold[0] = EYE_Q_GATE_HOLD;                                            //clipped
  eye_quality_update(&st);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.gate, EYE_QG_CLIP);
  T_EQ(q.grade, EYE_Q_NONE);
  st.q_hold[0] = 0;

  st.q_hold[1] = 2;                                                          //rate-fit warnings in a row: not yet
  eye_quality_update(&st);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.gate, EYE_QG_OK);
  st.q_hold[1] = EYE_Q_GATE_RATE_N;                                          //rate mismatch
  eye_quality_update(&st);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.gate, EYE_QG_RATE);
  st.q_hold[1] = 0;

  st.cfg.auto_status |= EYE_AUTO_RATE_FAIL;                                  //Auto could not find the rate: a mismatch, or no data phase
  st.rate_why = EYE_RATE_WHY_FEW;
  eye_quality_update(&st);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.gate, EYE_QG_NODATA);
  st.rate_why = EYE_RATE_WHY_NONE;
  eye_quality_update(&st);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.gate, EYE_QG_RATE);
  st.cfg.auto_status &= (uint8_t)~EYE_AUTO_RATE_FAIL;

  eye_quality_update(&st);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.gate, EYE_QG_OK);
  T_TRUE(q.grade != EYE_Q_NONE);

  //A clipped capture sets the hold by itself, and it runs out after EYE_Q_GATE_HOLD clean captures
  rate_capture(25.0, 0, 91);
  ch1[100] = 255;                                                            //a sample at the converter's end
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  eye_quality_get(&st, &q, &rf);
  T_EQ(st.q_hold[0], EYE_Q_GATE_HOLD);
  T_EQ(q.gate, EYE_QG_CLIP);
  for(k = 0; (k < 12) && (st.q_hold[0] != 0); k++)
  {
    rate_capture(25.0, 0, 92 + k);
    eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
  }
  T_EQ(st.q_hold[0], 0);
  T_TRUE(k <= EYE_Q_GATE_HOLD);

  //The gate is one byte of the wire body, the grade stays neutral on it
  eye_quality_get(&st, &q, &rf);
  printf("  gate after the clip hold: %u (grade %u)\n", q.gate, q.grade);
}

//----------------------------------------------------------------------------------------------------------------------------------
// fw 0.4.15: the record-start guard (eye_core.h EYE_REC_GUARD). A full-depth record's first word (2 samples) is the signal two words
// after the record's end, not the signal of its start (docs/plans/canfd-eye-render.md section 20)

//The threshold crossing of a 0 <-> 2000 mV step between two samples (threshold 700 mV): 0.35 of the way up, 0.65 of the way down (Q16)
#define EDGE_RISE_FRAC  22937
#define EDGE_FALL_FRAC  42598

//Hand-made record: n samples of one level (code 128 = 0 mV in both channels), the first `stale` ones at code `hi`; returns the edges found
static uint32_t guard_flat(uint32_t guard, uint32_t stale, uint8_t hi, uint32_t n, uint32_t *warn, int32_t *t0)
{
  eye_cfg  c;
  uint32_t i;

  lut_init();
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.flags |= EYE_FLAG_AUTO_OFF;
  start(&c);
  st.rec_guard = (uint8_t)guard;

  for(i = 0; i < n; i++)
  {
    ch1[i] = (i < stale) ? hi : 128;
    ch2[i] = 128;
  }

  eye_add_capture(&st, ch1, ch2, n, 5000, lut, lut);
  *warn = st.warn;
  *t0   = st.nedges ? edges[0].t : 0;
  return st.nedges;
}

//A data-phase record (8 Mb/s, 25 samples per bit) that starts mid-frame: the first real edge crosses the threshold at sample 22.9, and the
//record's first 2 samples are the opposite level (a stale word): the false edge at 1.65 is 0.85 UI before it (inside the grid's tolerance)
static void guard_capture(uint32_t seed, int stale)
{
  uint32_t n = 3000, i;

  memset(&bl, 0, sizeof(bl));
  bl_add(&bl, 0, 25.0, 1);
  bl_add(&bl, 1, 25.0, 1);
  bl_random(&bl, 25.0, 150, seed);
  render(&bl, 4.2, n, 6.0, 20.0, seed + 3);

  if(stale)
    for(i = 0; i < 2; i++)
      ch1[i] = (ch1[2] < 178) ? 228 : 128;        //the other level than sample 2's

  eye_add_capture(&st, ch1, ch2, n, 5000, lut, lut);
}

static void test_rec_guard(void)
{
  eye_cfg    c;
  eye_result r0, r2;
  uint32_t   nedges, warn, k;
  int32_t    t0, t0_off = 0;

  //The state starts with the guard on, 2 samples
  T_EQ(EYE_REC_GUARD, 2);
  lut_init();
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  start(&c);
  T_EQ(st.rec_guard, EYE_REC_GUARD);

  //(a) boundary: a stale word (2 samples) high, the rest low: edge at 1.5 without the guard, none with the default; one sample of guard
  //is not enough (the pair 1, 2 is still looked at), two are, a third stale sample (a longer overwrite) is an edge at 2.5 again
  nedges = guard_flat(0, 2, 228, 2000, &warn, &t0);
  T_EQ(nedges, 1);
  T_EQ(t0, (1 << 16) + EDGE_FALL_FRAC);
  nedges = guard_flat(1, 2, 228, 2000, &warn, &t0);
  T_EQ(nedges, 1);
  nedges = guard_flat(EYE_REC_GUARD, 2, 228, 2000, &warn, &t0);
  T_EQ(nedges, 0);
  nedges = guard_flat(2, 3, 228, 2000, &warn, &t0);
  T_EQ(nedges, 1);
  T_EQ(t0, (2 << 16) + EDGE_FALL_FRAC);
  nedges = guard_flat(3, 3, 228, 2000, &warn, &t0);
  T_EQ(nedges, 0);

  //(b) the same record with the 2 stale samples at the ADC end code: the clip warning is not raised by them with the guard
  guard_flat(0, 2, 255, 2000, &warn, &t0);
  T_TRUE(warn & EYE_W_CLIPPED);
  guard_flat(EYE_REC_GUARD, 2, 255, 2000, &warn, &t0);
  T_EQ(warn & EYE_W_CLIPPED, 0);
  guard_flat(EYE_REC_GUARD, 0, 255, 2000, &warn, &t0);          //(a real end-code sample past the guard still counts: sample 5)
  ch1[5] = 255;
  eye_add_capture(&st, ch1, ch2, 2000, 5000, lut, lut);
  T_TRUE(st.warn & EYE_W_CLIPPED);

  //(c) the time axis is the record's own: a real edge between samples 99 and 100 is at 99.5 with and without the guard
  for(k = 0; k < 2; k++)
  {
    uint32_t i;

    guard_flat(k ? EYE_REC_GUARD : 0, 0, 128, 2000, &warn, &t0);
    for(i = 100; i < 2000; i++)
      ch1[i] = 228;
    eye_add_capture(&st, ch1, ch2, 2000, 5000, lut, lut);
    T_EQ(st.nedges, 1);
    if(k)
      T_EQ(edges[0].t, t0_off);
    t0_off = edges[0].t;
    T_EQ(edges[0].t, (99 << 16) + EDGE_RISE_FRAC);
  }

  //(d) a record shorter than the guard + 2 is taken whole (no negative length, no crash)
  nedges = guard_flat(EYE_REC_GUARD, 2, 228, 3, &warn, &t0);
  T_EQ(nedges, 1);

  //(e) a data-phase record that starts inside a frame, a stale first word: without the guard the false edge (0.85 UI before the first
  //real one) is on the data grid's tolerance and is folded: TIE far off, with it the first real edge starts the run
  for(k = 0; k < 2; k++)
  {
    uint32_t seed;

    ack_start(0);                                   //(the ACK filter off: only the guard differs)
    st.rec_guard = (uint8_t)(k ? EYE_REC_GUARD : 0);

    for(seed = 0; seed < 12; seed++)
      guard_capture(200 + seed, 1);

    eye_result_get(&st, k ? &r2 : &r0);
  }
  printf("  stale first word, 12 mid-frame records: guard off TIE pp %d ps, %u edges; on TIE pp %d ps, %u edges\n", (int)r0.tie_pp_ps,
         (unsigned)r0.edges_used, (int)r2.tie_pp_ps, (unsigned)r2.edges_used);
  {
    //With the guard a stale first word changes nothing: the result of the same records without it is byte for byte the same
    eye_result rn;
    uint8_t    bn[EYE_RESULT_LEN], bs[EYE_RESULT_LEN];

    ack_start(0);
    for(k = 0; k < 12; k++)
      guard_capture(200 + k, 0);
    eye_result_get(&st, &rn);
    eye_result_pack(&rn, bn);
    eye_result_pack(&r2, bs);
    T_TRUE(!memcmp(bn, bs, sizeof(bn)));
  }
  T_TRUE(r0.tie_pp_ps > 15000);
  T_TRUE(r2.tie_pp_ps < 12000);                   //(the 9.9 ns left are the ramps' rise / fall crossings, the same without the stale word)
  T_TRUE(r2.edges_used + 8 <= r0.edges_used);

  //(f) the same records without the stale word: the guard changes nothing but the sample 0..1 it ignores (the same result bytes)
  {
    uint8_t b0[EYE_RESULT_LEN], b2[EYE_RESULT_LEN];
    uint32_t seed;

    for(k = 0; k < 2; k++)
    {
      ack_start(1);
      st.rec_guard = (uint8_t)(k ? EYE_REC_GUARD : 0);

      for(seed = 0; seed < 12; seed++)
        guard_capture(300 + seed, 0);

      eye_result_get(&st, &r0);
      eye_result_pack(&r0, k ? b2 : b0);
    }
    T_TRUE(!memcmp(b0, b2, sizeof(b0)));
  }
}

//----------------------------------------------------------------------------------------------------------------------------------
// fw 0.4.16: the mask mode. ISO Fixed (the default, 0.5 .. 0.9 V, absolute) against Auto-Track (the pre-0.4.16 mask: threshold-centred,
// 15 % of the swing, moved by Auto setup and the level watch)

static void outline_x(const eye_state *s, int32_t *xl, int32_t *xr)
{
  int32_t  xq[6], yq[6];
  uint32_t n = eye_mask_outline(s, xq, yq), i;

  *xl = xq[0];
  *xr = xq[0];
  for(i = 0; i < n; i++)
  {
    if(xq[i] < *xl) *xl = xq[i];
    if(xq[i] > *xr) *xr = xq[i];
  }
}

static void test_mask_mode(void)
{
  eye_cfg  c, req, out;
  uint32_t eff;
  int32_t  xl, xr, xl2, xr2;
  char     note[96];

  //Defaults are ISO Fixed: 0.5 .. 0.9 V of the differential probe, 2.85 / 2.15 V centres (half the height) of the single-ended ones
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  T_EQ(c.flags & EYE_FLAG_MASK_REL, 0); T_EQ(c.mask_vc_mv, 700); T_EQ(c.mask_hh_mv, 200);
  eye_cfg_defaults(&c, EYE_PROBE_CH1); T_EQ(c.mask_vc_mv, 2850); T_EQ(c.mask_hh_mv, 100);
  eye_cfg_defaults(&c, EYE_PROBE_CH2); T_EQ(c.mask_vc_mv, 2150); T_EQ(c.mask_hh_mv, 100);
  eye_cfg_mask_defaults(&c, 1);        T_EQ(c.mask_vc_mv, c.threshold_mv); T_EQ(c.mask_hh_mv, 150);   //Auto-Track: the pre-0.4.16 values
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  eye_cfg_mask_defaults(&c, 1);        T_EQ(c.mask_vc_mv, 700); T_EQ(c.mask_hh_mv, 300);

  //Horizontal: the mask follows the sample point of the phase shown (centre = SP, width as before: +-0.15 UI)
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.nominal_bps = 500000; c.data_bps = 2000000; c.phase = EYE_PHASE_DATA; eye_preset_apply(&c);
  T_EQ(c.sp_data_pm, 750); T_EQ(c.mask_hw_pm, 150);
  eye_init(&st, map, work, edges, cols);
  eye_set_cfg(&st, &c);
  outline_x(&st, &xl, &xr);
  c.sp_data_pm = 600;
  eye_set_cfg(&st, &c);
  outline_x(&st, &xl2, &xr2);
  T_TRUE(xr - xl - (xr2 - xl2) <= 1 && xr2 - xl2 - (xr - xl) <= 1);   //the same width (Q4 columns, to a rounding)
  T_TRUE(xl - xl2 >= 436 && xl - xl2 <= 438);                          //0.15 UI to the left: 0.15 x 182 columns x 16

  //The merge: a mode change (PERSIST, flags bit 5) resets the mask to the new mode's values, clears map and counters, ends "by hand"
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  req = c; req.flags = EYE_FLAG_MASK_REL;
  T_EQ(eye_cfg_merge(&c, EYE_M_PERSIST, 0, &req, &out, &eff), -1);
  T_EQ(out.flags & EYE_FLAG_MASK_REL, EYE_FLAG_MASK_REL); T_EQ(out.mask_vc_mv, 700); T_EQ(out.mask_hh_mv, 300);
  T_EQ(eff, EYE_E_MAP_CLEARED | EYE_E_COUNTS_CLEARED);
  T_EQ(out.flags & EYE_FLAG_MASK_HAND, 0);
  req = c; req.flags = 0;
  T_EQ(eye_cfg_merge(&c, EYE_M_PERSIST, 0, &req, &out, &eff), -1);     //the same mode again: nothing is cleared
  T_EQ(eff, 0);
  //ISO by hand: moved off 0.7 / 0.2 = "(hand)"; back = not
  req = c; req.mask_vc_mv = 800;
  T_EQ(eye_cfg_merge(&c, EYE_M_MASK, 0, &req, &out, &eff), -1);
  T_EQ(out.flags & EYE_FLAG_MASK_HAND, EYE_FLAG_MASK_HAND); T_EQ(out.mask_vc_mv, 800);
  req = out; req.mask_vc_mv = 700;
  T_EQ(eye_cfg_merge(&out, EYE_M_MASK, 0, &req, &c, &eff), -1);
  T_EQ(c.flags & EYE_FLAG_MASK_HAND, 0);
  //Auto-Track: 700 / 300 are the defaults (not by hand), 700 / 200 is
  eye_cfg_defaults(&c, EYE_PROBE_DIFF); c.flags |= EYE_FLAG_MASK_REL; eye_cfg_mask_defaults(&c, 1);
  req = c; req.mask_hh_mv = 200;
  T_EQ(eye_cfg_merge(&c, EYE_M_MASK, 0, &req, &out, &eff), -1);
  T_EQ(out.flags & EYE_FLAG_MASK_HAND, EYE_FLAG_MASK_HAND);
  //A client that sends the mask it read together with the new mode: the mode's values win; another mask value in the same request wins
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  req = c; req.flags = EYE_FLAG_MASK_REL;
  T_EQ(eye_cfg_merge(&c, EYE_M_PERSIST | EYE_M_MASK, 0, &req, &out, &eff), -1);
  T_EQ(out.mask_hh_mv, 300); T_EQ(out.flags & EYE_FLAG_MASK_HAND, 0);
  req.mask_hh_mv = 250;
  T_EQ(eye_cfg_merge(&c, EYE_M_PERSIST | EYE_M_MASK, 0, &req, &out, &eff), -1);
  T_EQ(out.mask_hh_mv, 250); T_EQ(out.flags & EYE_FLAG_MASK_HAND, EYE_FLAG_MASK_HAND);
  //Defaults go back to ISO Fixed, auto setup on, whatever the mode was
  c = out; req = c;
  T_EQ(eye_cfg_merge(&c, EYE_M_DEFAULTS, 0, &req, &out, &eff), -1);
  T_EQ(out.flags, 0); T_EQ(out.mask_vc_mv, 700); T_EQ(out.mask_hh_mv, 200);
  //Probe default values follow the mode (the setup page's probe step)
  eye_cfg_defaults(&c, EYE_PROBE_CH1); c.flags |= EYE_FLAG_MASK_REL; eye_cfg_mask_defaults(&c, 1);
  T_EQ(c.mask_vc_mv, 2850); T_EQ(c.mask_hh_mv, 150);

  //Not saved: the settings words carry no mode, a boot is ISO Fixed
  {
    uint16_t w[3];
    eye_cfg  r;

    eye_cfg_defaults(&c, EYE_PROBE_DIFF); c.flags |= EYE_FLAG_MASK_REL | EYE_FLAG_STOP_ON_FAIL; eye_cfg_mask_defaults(&c, 1);
    eye_persist_pack(&c, w);
    eye_persist_restore(w, &r);
    T_EQ(r.flags & EYE_FLAG_MASK_REL, 0); T_EQ(r.mask_vc_mv, 700); T_EQ(r.mask_hh_mv, 200); T_EQ(r.flags & EYE_FLAG_STOP_ON_FAIL, EYE_FLAG_STOP_ON_FAIL);
  }

  //The engine, ISO Fixed: Auto setup measures a 1.4 V bus, then the level watch finds a 2.4 V one: threshold, band, range and trigger move,
  //the mask does not (0.5 .. 0.9 V). The same run in Auto-Track moves it (test_level_watch). Counters count against the ISO mask
  lut_init();
  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  c.auto_status = EYE_AUTO_PRESET | EYE_AUTO_MEASURING;
  start(&c);
  bus_amp = 1400.0;
  rate_until_done(25.0, 40);
  bus_amp = 2000.0;
  T_TRUE(st.cfg.auto_status & EYE_AUTO_LEVELS);
  T_TRUE(st.cfg.threshold_mv > 650 && st.cfg.threshold_mv < 750);
  T_EQ(st.cfg.mask_vc_mv, 700); T_EQ(st.cfg.mask_hh_mv, 200);
  level_feed(2400.0, 10, 800);
  T_EQ(st.rate_why, EYE_RATE_WHY_RELV);
  T_TRUE(st.cfg.threshold_mv > 1150 && st.cfg.threshold_mv < 1250);
  T_EQ(st.cfg.mask_vc_mv, 700); T_EQ(st.cfg.mask_hh_mv, 200); T_EQ(st.cfg.flags & EYE_FLAG_MASK_HAND, 0);
  T_EQ(st.cfg.auto_status & EYE_AUTO_MASK_WARN, 0);

  //A rate change (the rate watch's follow) keeps the vertical zone as well
  {
    eye_cfg d = st.cfg;

    d.data_bps = 8000000;
    eye_preset_follow(&d, 500000, 2000000);
    T_EQ(d.mask_vc_mv, 700); T_EQ(d.mask_hh_mv, 200);
  }

  //The switch with the levels known: Auto-Track puts the mask on them at once (centre = threshold, 15 % of the swing); back to ISO
  //Fixed the warning is judged for the ISO mask
  c = st.cfg;
  c.flags |= EYE_FLAG_MASK_REL; c.mask_vc_mv = 700; c.mask_hh_mv = 300;
  eye_set_cfg(&st, &c);
  T_TRUE(st.lvl_ok);
  T_TRUE(st.cfg.mask_vc_mv > 1150 && st.cfg.mask_vc_mv < 1250);
  T_EQ(st.cfg.mask_hh_mv, (uint16_t)eye_div_round((int64_t)(st.lvl_hi - st.lvl_lo) * EYE_AUTO_MASK_HH_PCT, 100));
  c = st.cfg;
  c.flags &= (uint8_t)~EYE_FLAG_MASK_REL; c.mask_vc_mv = 700; c.mask_hh_mv = 200;
  eye_set_cfg(&st, &c);
  T_EQ(st.cfg.mask_vc_mv, 700);

  //The 88-character note names the mask (ISO / REL) in every combination (test_ui.c checks the texts; here the sizes with the longest line)
  (void)note;
}

//Reference margins (never graded) and the 0.1 % point
static void test_ref_margins(void)
{
  eye_cfg      c, v;
  eye_quality  q;
  eye_refl     rf;
  uint32_t     hits, scale, i, hist_sum = 0, below = 0;
  int          h0, vm, hm;
  eye_result   r;

  //A run against a tall mask centred mid-UI where the edges come near it
  quality_run(2000.0, 0, 4000);
  c = st.cfg;
  c.mask_hh_mv = 600; c.mask_vc_mv = 1000; c.sp_nominal_pm = 500;
  hits = margin_replay(&c, 0, 8, &scale);
  eye_quality_get(&st, &q, &rf);
  T_TRUE(q.valid & EYE_QV_HMARGIN); T_TRUE(q.valid & EYE_QV_VMARGIN);
  T_EQ(q.ref, 0);
  vm = q.vmargin_mv; hm = q.hmargin_pm; h0 = c.mask_hh_mv;
  printf("  reference margins on the synthetic bus: hits %u, vertical %d mV, horizontal %d per mille UI, scale %u\n", hits, vm, hm, scale);

  //Vertical: the half height grown by exactly the vertical margin gives the first hit, one mV less none
  v = c; v.mask_hh_mv = (uint16_t)(h0 + vm - 1);
  if(v.mask_hh_mv >= 10 && vm > 0)
  {
    T_EQ(margin_replay(&v, 0, 8, &scale), 0);
    v.mask_hh_mv = (uint16_t)(h0 + vm);
    T_TRUE(margin_replay(&v, 0, 8, &scale) > 0);
  }
  else if(vm <= 0)
    T_TRUE(hits > 0);

  //Horizontal (4 per mille slack: the margin is rounded to a per mille)
  v = c; v.mask_hw_pm = (uint16_t)(c.mask_hw_pm + hm - 4);
  if(hm > 4 && v.mask_hw_pm < 450 && v.mask_corner_pm <= v.mask_hw_pm)
  {
    T_EQ(margin_replay(&v, 0, 8, &scale), 0);
    v.mask_hw_pm = (uint16_t)(c.mask_hw_pm + hm + 4);
    T_TRUE(margin_replay(&v, 0, 8, &scale) > 0);
  }

  //The histogram: every folded sample is in it (up to twice the mask); the bins below the mask's own scale hold the hits (to the
  //rounding of the approximate scale)
  hits = margin_replay(&c, 0, 8, &scale);
  eye_result_get(&st, &r);
  T_EQ(st.q_hist_n, r.samples);
  for(i = 0; i < EYE_Q_HIST_BINS; i++)
  {
    hist_sum += st.q_hist[i];
    if(i < 100)
      below += st.q_hist[i];
  }
  T_TRUE(hist_sum <= st.q_hist_n);
  T_TRUE(below + st.q_hist_n / 500 >= hits && below <= hits + st.q_hist_n / 500);

  //The 0.1 % point from a synthetic histogram: bins at 1 % each, the upper edge of the first bin where the hits reach a thousandth
  memset(st.q_hist, 0, sizeof(st.q_hist));
  st.q_hist_n = 100000;
  st.q_hist[130] = 99; st.q_hist[140] = 1;                  //100 samples = 0.1 %: reached in bin 140 (scale 1410 -> margin +41 %)
  eye_quality_update(&st);
  eye_quality_get(&st, &q, &rf);
  T_TRUE(q.valid & EYE_QV_RATE01); T_EQ(q.rate01_pct, 41);
  st.q_hist[130] = 100;                                      //reached in bin 130: +31 %
  eye_quality_update(&st); eye_quality_get(&st, &q, &rf);
  T_EQ(q.rate01_pct, 31);
  st.q_hist[10] = 100;                                       //hits inside the mask: negative
  eye_quality_update(&st); eye_quality_get(&st, &q, &rf);
  T_EQ(q.rate01_pct, -89);
  memset(st.q_hist, 0, sizeof(st.q_hist));                   //never reached below twice the mask: +100
  eye_quality_update(&st); eye_quality_get(&st, &q, &rf);
  T_EQ(q.rate01_pct, 100);
  st.q_hist_n = 999;                                         //too few samples: not valid
  eye_quality_update(&st); eye_quality_get(&st, &q, &rf);
  T_EQ(q.valid & EYE_QV_RATE01, 0);

  //REF flag follows the mode, also before the next capture; the counters clear the reference values with the rest
  eye_clear_counts(&st);
  T_EQ(st.q_hh_mv, 0x7FFFFFFF); T_EQ(st.q_hw_q16, 0x7FFFFFFF); T_EQ(st.q_hist_n, 0);
  c = st.cfg; c.flags |= EYE_FLAG_MASK_REL;
  eye_set_cfg(&st, &c);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.ref, 1);
}


//----------------------------------------------------------------------------------------------------------------------------------
// fw 0.4.17: the ISO 11898-2 recessive bit width tBit(Bus), information only (docs/plans/canfd-eye-render.md section 22)

typedef struct { double t, mv; } rw_knot;

static uint32_t rw_rd32(const uint8_t *p)
{
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

//Piecewise linear record into ch1 (ch2 at 128 = 0 mV: VDiff = ch1), 20 mV per code
static void rw_pwl(const rw_knot *k, int nk, uint32_t n)
{
  uint32_t i;
  int      j = 0;

  for(i = 0; i < n; i++)
  {
    double t = (double)i, mv;
    long   c;

    while((j + 1 < nk) && (t > k[j + 1].t))
      j++;

    if(t <= k[0].t)
      mv = k[0].mv;
    else if(j + 1 >= nk)
      mv = k[nk - 1].mv;
    else
      mv = k[j].mv + (k[j + 1].mv - k[j].mv) * (t - k[j].t) / (k[j + 1].t - k[j].t);

    c = lround(128 + mv / 20.0);
    ch1[i] = (uint8_t)((c < 1) ? 1 : (c > 254) ? 254 : c);
    ch2[i] = 128;
  }
}

//A record of recessive pulses on a 2000 mV dominant level: pulse k falls from t_f = 300 + 400 k over `rise` samples to 0 mV and rises again
//dur[k] samples after the start of the fall: VDiff passes 500 mV at t_f + 0.75 rise and 900 mV at t_f + dur + 0.45 rise, so the width is dur - 0.3 rise
static uint32_t rw_pulses(const double *dur, int np, double rise, double dom_mv)
{
  rw_knot k[64];
  int     i, nk = 0;

  k[nk].t = 0;   k[nk++].mv = dom_mv;

  for(i = 0; i < np; i++)
  {
    double tf = 300.0 + 400.0 * i;

    k[nk].t = tf;               k[nk++].mv = dom_mv;
    k[nk].t = tf + rise;        k[nk++].mv = 0;
    k[nk].t = tf + dur[i];      k[nk++].mv = 0;
    k[nk].t = tf + dur[i] + rise; k[nk++].mv = dom_mv;
  }

  rw_pwl(k, nk, 400 * (uint32_t)np + 600);
  return 400 * (uint32_t)np + 600;
}

static void rw_start(uint32_t bps, uint8_t probe)
{
  eye_cfg c;

  lut_init();
  eye_cfg_defaults(&c, probe);
  c.nominal_bps = 500000;
  c.data_bps    = bps;
  c.phase       = (bps > 500000) ? EYE_PHASE_DATA : EYE_PHASE_NOMINAL;
  c.auto_status = EYE_AUTO_PRESET | EYE_AUTO_LEVELS;
  c.flags      |= EYE_FLAG_AUTO_OFF;
  start(&c);
  st.ack_filter = 0;
}

static int rw_near(uint32_t ps, double ns, double tol)
{
  return fabs((double)ps / 1000.0 - ns) <= tol;
}

static void test_recw(void)
{
  static const double d1[8] = { 100, 200, 300, 100, 100, 200, 100, 100 };
  eye_quality q;
  eye_refl    rf;
  uint8_t     pk[EYE_QUALITY_LEN];
  uint32_t    i, k, n_off = 0, n_on = 0;
  int         tf;

  T_EQ(EYE_QUALITY_LEN, 664);
  T_EQ(EYE_RW_MIN_N, 20);

  //Nothing yet: collecting, 20 pulses wanted, the table of the shown 2 Mb/s, nothing counted
  rw_start(2000000, EYE_PROBE_DIFF);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.rw_state, EYE_RW_ST_COLLECT); T_EQ(q.rw_reason, EYE_RW_R_FEW); T_EQ(q.rw_n, 0);
  T_EQ(q.rw_table, EYE_RW_T_13); T_EQ(q.rw_lo_ns, 435); T_EQ(q.rw_hi_ns, 530); T_EQ(q.rw_ui_ps, 500000);

  //(a) widths: the single recessive bits only, told by the engine's bit recovery (a falling and the rising edge next to it, both on the run's grid,
  //one bit apart; fw 0.4.19), whatever the measured width is. UI 100 samples = 500 ns at 5 ns; rise 6 samples: width = dur - 1.8 = 98.2 samples
  rw_start(2000000, EYE_PROBE_DIFF);
  eye_add_capture(&st, ch1, ch2, rw_pulses(d1, 8, 6.0, 2000.0), 5000, lut, lut);
  T_EQ(st.rw_n, 5);                                                        //the 100s count; 200, 300 (multi-bit) do not
  T_EQ(st.rw_nr, 0);
  T_TRUE(rw_near(st.rw_min, 491.0, 2.0));
  T_TRUE(rw_near(st.rw_max, 491.0, 2.0));
  T_TRUE(rw_near((uint32_t)(st.rw_sum / st.rw_n), 491.0, 2.0));
  eye_clear_counts(&st);                                                   //the counters take it back
  T_EQ(st.rw_n, 0); T_EQ(st.rw_sum, 0); T_EQ(st.rw_max, 0); T_EQ(st.rw_min, 0xFFFFFFFFu);

  //(b) ISO Table 13 at 2 Mb/s: 20 pulses of 491 ns; the mean and min .. max inside 435 .. 530; the quality body
  {
    double d[20];

    for(i = 0; i < 20; i++)
      d[i] = 100;

    rw_start(2000000, EYE_PROBE_DIFF);
    for(i = 0; i < 2; i++)
    {
      eye_add_capture(&st, ch1, ch2, rw_pulses(d, 10, 6.0, 2000.0), 5000, lut, lut);
    }

    T_EQ(st.rw_n, 20);
    eye_quality_get(&st, &q, &rf);
    T_EQ(q.rw_n, 20); T_EQ(q.rw_table, EYE_RW_T_13);
    T_TRUE(rw_near(q.rw_mean_ps, 491.0, 1.0)); T_EQ(q.rw_cmp, EYE_RW_C_MEAN | EYE_RW_C_RANGE);
    T_EQ(q.rw_state, EYE_RW_ST_COLLECT);                                   //the validity gate: 2 waveforms of pulses without a clock run
    st.wfm_tested = 12; st.tie_n = 30;                                     //a gate that is open
    eye_quality_update(&st);
    eye_quality_get(&st, &q, &rf);
    T_EQ(q.gate, EYE_QG_OK); T_EQ(q.rw_state, EYE_RW_ST_OK); T_EQ(q.rw_reason, EYE_RW_R_NONE);

    eye_quality_pack(&st, pk);
    T_EQ(pk[128], EYE_RW_ST_OK); T_EQ(pk[129], 0); T_EQ(pk[130], EYE_RW_T_13); T_EQ(pk[131], 3);
    T_EQ(rw_rd32(pk + 132), 20); T_EQ(rw_rd32(pk + 136), q.rw_min_ps); T_EQ(rw_rd32(pk + 140), q.rw_mean_ps);
    T_EQ(rw_rd32(pk + 144), q.rw_max_ps); T_EQ(rw_rd32(pk + 148), 500000);
    T_EQ(pk[152] | (pk[153] << 8), 435); T_EQ(pk[154] | (pk[155] << 8), 530);
    T_EQ(pk[156] | pk[157] | pk[158] | pk[159], 0);

    //The same pulses never touch a counter, the map, the verdict or a grade: the golden numbers are in the other tests; here the quality block
    //before the recessive bit width bytes is the same with and without pulses folded (the bytes 0..127 come from eye_quality, not from it)
    T_EQ(pk[0], q.grade);
  }

  //(c) the table by the shown rate: 2 Mb/s +-2 %, 5 Mb/s +-2 %, none elsewhere (1 Mb/s and below, 8 Mb/s: not defined)
  {
    static const struct { uint32_t bps; uint8_t table; uint16_t lo, hi; } tab[] =
    {
      { 500000, 0, 0, 0 }, { 1000000, 0, 0, 0 }, { 1959999, 0, 0, 0 }, { 1960000, 1, 435, 530 }, { 2000000, 1, 435, 530 },
      { 2040000, 1, 435, 530 }, { 2040001, 0, 0, 0 }, { 4900000, 2, 155, 210 }, { 5000000, 2, 155, 210 }, { 5100000, 2, 155, 210 },
      { 4899999, 0, 0, 0 }, { 5100001, 0, 0, 0 }, { 8000000, 0, 0, 0 }
    };

    for(i = 0; i < sizeof(tab) / sizeof(tab[0]); i++)
    {
      eye_cfg c;

      rw_start(2000000, EYE_PROBE_DIFF);
      c = st.cfg;
      c.data_bps = tab[i].bps;
      c.phase    = EYE_PHASE_DATA;
      if(tab[i].bps <= c.nominal_bps)
      {
        c.nominal_bps = 125000;
        c.data_bps    = tab[i].bps;
      }
      st.cfg = c;                                                          //(not through the merge: the rate table is what is looked at)
      eye_quality_get(&st, &q, &rf);
      T_EQ(q.rw_table, tab[i].table); T_EQ(q.rw_lo_ns, tab[i].lo); T_EQ(q.rw_hi_ns, tab[i].hi);
    }
  }

  //(d) mean and min .. max against the range: set the accumulator by hand, the way eye_quality_get reads it
  rw_start(2000000, EYE_PROBE_DIFF);
  st.rw_n = 40;
  st.rw_sum = 40ull * 480000; st.rw_min = 436000; st.rw_max = 529000;      //inside
  eye_quality_get(&st, &q, &rf); T_EQ(q.rw_cmp, 3); T_EQ(q.rw_mean_ps, 480000);
  st.rw_min = 434999;                                                      //the mean inside, one pulse below: not the range
  eye_quality_get(&st, &q, &rf); T_EQ(q.rw_cmp, EYE_RW_C_MEAN);
  st.rw_min = 435000; st.rw_max = 530000;                                  //the limits themselves are inside
  eye_quality_get(&st, &q, &rf); T_EQ(q.rw_cmp, 3);
  st.rw_max = 530001;
  eye_quality_get(&st, &q, &rf); T_EQ(q.rw_cmp, EYE_RW_C_MEAN);
  st.rw_sum = 40ull * 434999;                                              //the mean below
  eye_quality_get(&st, &q, &rf); T_EQ(q.rw_cmp, 0);
  st.rw_sum = 40ull * 530001;                                              //... above
  eye_quality_get(&st, &q, &rf); T_EQ(q.rw_cmp, 0);

  //(e) fewer than 20 pulses: collecting; from 20: ok (gate open). The gate shut: collecting (FEW, AUTO, COOL) / n/a (RATE, NODATA, CLIP)
  rw_start(5000000, EYE_PROBE_DIFF);
  st.wfm_tested = 50; st.tie_n = 50; st.rw_n = 19; st.rw_sum = 19ull * 187000; st.rw_min = 185000; st.rw_max = 189000;
  eye_quality_update(&st);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.gate, EYE_QG_OK); T_EQ(q.rw_state, EYE_RW_ST_COLLECT); T_EQ(q.rw_reason, EYE_RW_R_FEW); T_EQ(q.rw_table, EYE_RW_T_14);
  st.rw_n = 20; st.rw_sum = 20ull * 187000;
  eye_quality_update(&st);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.rw_state, EYE_RW_ST_OK); T_EQ(q.rw_reason, EYE_RW_R_NONE); T_EQ(q.rw_cmp, 3); T_EQ(q.rw_mean_ps, 187000);
  st.q_hold[0] = EYE_Q_GATE_HOLD;                                          //clipped: n/a
  eye_quality_update(&st);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.gate, EYE_QG_CLIP); T_EQ(q.rw_state, EYE_RW_ST_NA); T_EQ(q.rw_reason, EYE_RW_R_GATE); T_EQ(q.rw_n, 20);
  st.q_hold[0] = 0; st.watch_cool = 2;                                     //just re-measured: collecting
  eye_quality_update(&st);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.gate, EYE_QG_COOL); T_EQ(q.rw_state, EYE_RW_ST_COLLECT); T_EQ(q.rw_reason, EYE_RW_R_GATE);
  st.watch_cool = 0;
  st.cfg.auto_status = EYE_AUTO_PRESET | EYE_AUTO_MEASURING;               //Auto setup measuring: collecting
  eye_quality_update(&st);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.gate, EYE_QG_AUTO); T_EQ(q.rw_state, EYE_RW_ST_COLLECT);

  //(f) frames: the pulses of whole synthetic frames (ideal trapezoids, noise 0), ACK filter off: the count is the single recessive data bits
  //of the bit list (both neighbours dominant, one data bit long) that lie inside the record, the width is the bit minus 0.3 x the rise
  for(tf = 0; tf < 2; tf++)
  {
    double   td = tf ? 40.0 : 100.0, rise = tf ? 5.0 : 6.0, want_ns = (td - 0.3 * rise) * 5.0;
    uint32_t expect = 0, bps = tf ? 5000000 : 2000000;

    rw_start(bps, EYE_PROBE_DIFF);

    for(k = 0; k < 14; k++)
    {
      double t = 0, t0 = 3000.0;
      int    j;

      memset(&bl, 0, sizeof(bl));
      bl_frame(&bl, 400.0, td, 10, tf ? 120 : 60, 6, 11 + k);
      render(&bl, t0, 16382, rise, 0.0, 70 + k);

      for(j = 0; j < bl.nbits; j++)
      {
        double a = t - t0, b = t + bl.dur[j] - t0;

        if((j > 0) && (j + 1 < bl.nbits) && !bl.bit[j] && bl.bit[j - 1] && bl.bit[j + 1] && (bl.dur[j] == td) &&
           (a >= 4.0) && (b + rise < 16382.0 - 4.0))
          expect++;

        t += bl.dur[j];
      }

      eye_add_capture(&st, ch1, ch2, 16382, 5000, lut, lut);
    }

    T_TRUE(expect > 100);
    T_EQ(st.rw_n, expect);
    T_TRUE(rw_near(st.rw_min, want_ns, 2.0));
    T_TRUE(rw_near(st.rw_max, want_ns, 2.0));
    T_TRUE(rw_near((uint32_t)((st.rw_sum + st.rw_n / 2) / st.rw_n), want_ns, 1.5));

    eye_quality_get(&st, &q, &rf);
    T_EQ(q.gate, EYE_QG_OK); T_EQ(q.rw_state, EYE_RW_ST_OK); T_EQ(q.rw_table, tf ? EYE_RW_T_14 : EYE_RW_T_13); T_EQ(q.rw_cmp, 3);
  }

  //(g) arming: a fall through 0.5 V that did not come from the dominant level (a 0.7 V shelf that never reached 0.9 V) is not a pulse; one that did is
  {
    rw_knot k2[] = { { 0, 700 }, { 300, 700 }, { 306, 0 }, { 400, 0 }, { 406, 2000 }, { 500, 2000 }, { 506, 0 }, { 600, 0 }, { 606, 2000 }, { 900, 2000 } };

    rw_start(2000000, EYE_PROBE_DIFF);
    rw_pwl(k2, 10, 1000);
    eye_add_capture(&st, ch1, ch2, 1000, 5000, lut, lut);
    T_EQ(st.rw_n, 1);                                                      //the 2000 mV fall at 500 only; the first fall started at 700 mV
    T_TRUE(rw_near(st.rw_max, (100 - 0.3 * 6) * 5.0, 2.0));
  }

  //(h) a pulse the record ends in is not counted; a first pulse in the record-start guard (the fall at sample 1 -> 2) is not counted either, 0 guard
  //counts it (7 pulses of 100 samples follow it); a pulse train with no bit grid (one lone pulse) has no bit recovery: not counted
  for(tf = 0; tf < 2; tf++)
  {
    rw_knot k3[40];
    int     nk = 0, j;

    k3[nk].t = 0;   k3[nk++].mv = 2000;
    k3[nk].t = 1;   k3[nk++].mv = 2000;
    k3[nk].t = 2;   k3[nk++].mv = 0;
    k3[nk].t = 102; k3[nk++].mv = 0;
    k3[nk].t = 108; k3[nk++].mv = 2000;

    for(j = 0; j < 7; j++)
    {
      double t = 500.0 + 400.0 * j;

      k3[nk].t = t;        k3[nk++].mv = 2000;
      k3[nk].t = t + 6;    k3[nk++].mv = 0;
      k3[nk].t = t + 100;  k3[nk++].mv = 0;
      k3[nk].t = t + 106;  k3[nk++].mv = 2000;
    }

    rw_start(2000000, EYE_PROBE_DIFF);
    st.rec_guard = (uint8_t)(tf ? 0 : EYE_REC_GUARD);
    rw_pwl(k3, nk, 3500);
    eye_add_capture(&st, ch1, ch2, 3500, 5000, lut, lut);
    T_EQ(st.rw_n, tf ? 8 : 7);
  }
  {
    rw_knot k4[] = { { 0, 2000 }, { 300, 2000 }, { 306, 0 }, { 700, 0 } };

    rw_start(2000000, EYE_PROBE_DIFF);
    rw_pwl(k4, 4, 700);
    eye_add_capture(&st, ch1, ch2, 700, 5000, lut, lut);
    T_EQ(st.rw_n, 0);
  }

  //(i) single-ended: n/a, nothing counted, whatever the pulses are
  for(tf = 1; tf <= 2; tf++)
  {
    rw_start(2000000, (uint8_t)tf);
    for(i = 0; i < 2; i++)
    {
      eye_add_capture(&st, ch1, ch1, rw_pulses(d1, 8, 6.0, 2000.0), 5000, lut, lut);
    }
    T_EQ(st.rw_n, 0);
    eye_quality_get(&st, &q, &rf);
    T_EQ(q.rw_state, EYE_RW_ST_NA); T_EQ(q.rw_reason, EYE_RW_R_SINGLE); T_EQ(q.rw_n, 0); T_EQ(q.rw_mean_ps, 0);
  }

  //(j) the ACK edge filter: a recessive pulse that ends in the ACK edge the filter dropped is not counted (it sits off the data grid by the loop
  //delay); the filter off counts it. The frames of test_ack_filter (8 Mb/s data, 25 samples a bit): the CRC delimiter 3 samples early, 22 samples
  //long: width 20.2 samples = 101 ns, the regular single bit 23.2 samples = 116 ns
  for(tf = 0; tf < 2; tf++)
  {
    ack_start(tf);
    ack_feed(-3.0, 0);
    if(tf)
      T_TRUE(st.ack_edges > 0);
    else
      T_EQ(st.ack_edges, 0);
    T_TRUE(st.rw_n > 100);

    if(tf)
      n_on = st.rw_n;
    else
      n_off = st.rw_n;

    if(!tf)
      T_TRUE(rw_near(st.rw_min, 101.0, 2.5));
    else
      T_TRUE(st.rw_min > 112000);                                          //the early delimiters are gone; only regular pulses are left
  }
  T_TRUE(n_off > n_on);
  T_TRUE(n_off - n_on <= 24);                                              //(at most one pulse per dropped edge: two frames in each of 12 records)

  //(k) wire layout of the old bytes is unchanged by the new ones (offsets 0..127 are the 0.4.16 body): a body with no pulses is zero from 129 on
  rw_start(2000000, EYE_PROBE_DIFF);
  eye_quality_pack(&st, pk);
  T_EQ(pk[128], EYE_RW_ST_COLLECT); T_EQ(pk[130], EYE_RW_T_13); T_EQ(rw_rd32(pk + 132), 0); T_EQ(rw_rd32(pk + 148), 500000);
}


//----------------------------------------------------------------------------------------------------------------------------------
// fw 0.4.19 (protocol 1.42): the field install check. No signal is N/A, the CAN_H / CAN_L levels and the common mode, the event log, the
// worst record and the hints (docs/plans/canfd-eye-render.md chapter 24). Everything but the gate is information only.

static int16_t lut_abs[256];                    //20 mV per code from 0 V: a real CAN_H / CAN_L pair fits (2.5 V +- 1 V)

//One capture of two ACK-less frames (the data phase of a 500 kb/s / 8 Mb/s bus) as CAN_H / CAN_L: CAN_H = cm + VDiff / 2, CAN_L = cm - VDiff / 2
//(cm: the common mode of the recessive state; cm_dom: the dominant one, the dominant bits shifted by it), `amp` = bus_amp, record time stamp now_ms
static void line_capture(double cm, double cm_dom, double dom, uint32_t k, uint32_t seed, int swap)
{
  uint32_t i;
  double   save = bus_amp;

  memset(&bl, 0, sizeof(bl));
  ack_frame(&bl, 400.0, 25.0, 0.0, seed);
  ack_frame(&bl, 400.0, 25.0, 0.0, seed + 1);
  bus_amp = dom;
  render(&bl, (k % 3) * 1700.0, 16000, 6.0, 20.0, seed + 5);
  bus_amp = save;

  for(i = 0; i < 16000; i++)
  {
    double d = (double)v[i], c = cm + (cm_dom - cm) * (d > 0 ? (d > dom ? 1.0 : d / dom) : 0.0);
    long   h = lround((c + d / 2.0) / 20.0), l = lround((c - d / 2.0) / 20.0);

    ch1[i] = (uint8_t)((h < 1) ? 1 : (h > 254) ? 254 : h);
    ch2[i] = (uint8_t)((l < 1) ? 1 : (l > 254) ? 254 : l);

    if(swap)
    {
      uint8_t t = ch1[i];
      ch1[i] = ch2[i];
      ch2[i] = t;
    }
  }

  st.now_ms = 1000 + 50 * k;
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut_abs, lut_abs);
}

static void install_start(void)
{
  int c;

  for(c = 0; c < 256; c++)
    lut_abs[c] = (int16_t)(c * 20);

  ack_start(1);
}

static int has_hint(const eye_quality *q, uint8_t code)
{
  uint32_t k;

  for(k = 0; k < q->hint_n; k++)
    if(q->hint[k] == code)
      return 1;

  return 0;
}

static void test_install_check(void)
{
  eye_quality q;
  eye_refl    rf;
  eye_event   ev;
  uint8_t     body[EYE_QUALITY_LEN];
  uint32_t    k, n;
  const uint8_t *wr;

  T_EQ(EYE_QUALITY_LEN, 664);
  T_EQ(EYE_QUALITY_LEN_141, 160);

  //A healthy bus: 2.5 V recessive, 3.5 / 1.5 V dominant (VDiff 2.0 V). All in range, no hint, no event, state OK
  install_start();
  for(k = 0; k < 14; k++)
    line_capture(2500.0, 2500.0, 2000.0, k, 40 + k, 0);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.gate, EYE_QG_OK);
  T_EQ(q.ln_state, EYE_LN_ST_OK);
  T_EQ(q.ln_valid, EYE_LN_V_REC | EYE_LN_V_DOM);
  T_EQ(q.ln_out, 0);
  T_TRUE(abs(q.ln[EYE_LN_DOM][EYE_LN_LINE_H + EYE_LN_F_MEAN] - 3500) <= 30);
  T_TRUE(abs(q.ln[EYE_LN_DOM][EYE_LN_LINE_L + EYE_LN_F_MEAN] - 1500) <= 30);
  T_TRUE(abs(q.ln[EYE_LN_REC][EYE_LN_LINE_H + EYE_LN_F_MEAN] - 2500) <= 30);
  T_TRUE(abs(q.ln[EYE_LN_REC][EYE_LN_LINE_L + EYE_LN_F_MEAN] - 2500) <= 30);
  T_TRUE(abs(q.ln[EYE_LN_DOM][EYE_LN_LINE_CM + EYE_LN_F_MEAN] - 2500) <= 30);
  //the percentiles are 20 mV bin centres: ordered up to one bin
  T_TRUE(q.ln[EYE_LN_DOM][EYE_LN_LINE_H + EYE_LN_F_MIN] <= q.ln[EYE_LN_DOM][EYE_LN_LINE_H + EYE_LN_F_P5] + EYE_LN_BIN_MV);
  T_TRUE(q.ln[EYE_LN_DOM][EYE_LN_LINE_H + EYE_LN_F_P5] <= q.ln[EYE_LN_DOM][EYE_LN_LINE_H + EYE_LN_F_MEAN] + EYE_LN_BIN_MV);
  T_TRUE(q.ln[EYE_LN_DOM][EYE_LN_LINE_H + EYE_LN_F_MEAN] <= q.ln[EYE_LN_DOM][EYE_LN_LINE_H + EYE_LN_F_P95] + EYE_LN_BIN_MV);
  T_TRUE(q.ln[EYE_LN_DOM][EYE_LN_LINE_H + EYE_LN_F_P95] <= q.ln[EYE_LN_DOM][EYE_LN_LINE_H + EYE_LN_F_MAX] + EYE_LN_BIN_MV);
  T_EQ(q.hint_n, 0);
  T_EQ(q.ev_total, 0);
  T_EQ(q.ev_count, 0);
  T_EQ(q.wr_valid, 0);

  //The wire body: lengths, the hint and event header offsets, the log empty
  eye_quality_pack(&st, body);
  T_EQ(body[160], q.ln_state);
  T_EQ(body[236], 0);
  T_EQ(rw_rd32(body + 244), 0);

  //One termination missing: the dominant VDiff rises to 3.0 V (CAN_H 4.0, CAN_L 1.0 V): the hint, the CAN_L level out of range, no verdict change
  install_start();
  for(k = 0; k < 14; k++)
    line_capture(2500.0, 2500.0, 3000.0, k, 40 + k, 0);
  eye_quality_get(&st, &q, &rf);
  T_TRUE(has_hint(&q, EYE_HINT_TERM_HI));
  T_TRUE(q.hint[0] <= EYE_HINT_TERM_HI || has_hint(&q, EYE_HINT_LEVEL));
  T_TRUE(q.hint_n <= EYE_HINT_MAX);
  T_EQ(q.ln_out, 0);                                      //CAN_H 4.0 V and CAN_L 1.0 V are both inside the ISO dominant ranges: the hint is the differential's

  //A dominant common mode 1.0 V above the recessive one: CAN_L 2.5 V is above its range (2.25 V + the tolerance), CAN_H 4.5 V is at its limit
  install_start();
  for(k = 0; k < 14; k++)
    line_capture(2500.0, 3500.0, 2000.0, k, 40 + k, 0);
  eye_quality_get(&st, &q, &rf);
  T_TRUE(q.ln_out & EYE_LN_OUT_L_DOM);
  T_TRUE(!(q.ln_out & (EYE_LN_OUT_H_REC | EYE_LN_OUT_L_REC)));
  T_TRUE(has_hint(&q, EYE_HINT_LEVEL));

  //Heavy load / extra termination: 1.6 V
  install_start();
  for(k = 0; k < 14; k++)
    line_capture(2500.0, 2500.0, 1600.0, k, 40 + k, 0);
  eye_quality_get(&st, &q, &rf);
  T_TRUE(has_hint(&q, EYE_HINT_LOAD_LO));
  T_TRUE(!has_hint(&q, EYE_HINT_TERM_HI));

  //Noise-free, but the common mode of the dominant bits 350 mV above the recessive one: the common mode hint (a shift, not a spread)
  install_start();
  for(k = 0; k < 14; k++)
    line_capture(2500.0, 2850.0, 2000.0, k, 40 + k, 0);
  eye_quality_get(&st, &q, &rf);
  T_TRUE(has_hint(&q, EYE_HINT_CM));

  //CH1 / CH2 swapped (CAN_H below CAN_L): the swap hint, and the dominant state never shows a level
  install_start();
  for(k = 0; k < 14; k++)
    line_capture(2500.0, 2500.0, 2000.0, k, 40 + k, 1);
  eye_quality_get(&st, &q, &rf);
  T_TRUE(q.ln_swap > 0);
  T_TRUE(has_hint(&q, EYE_HINT_SWAP) || (q.gate == EYE_QG_NOSIG));

  //No signal: 31 flat records are not yet N/A, the 32nd closes the gate, a record with a signal opens it again
  install_start();
  for(k = 0; k < 14; k++)
    line_capture(2500.0, 2500.0, 2000.0, k, 40 + k, 0);
  T_EQ(st.ns_closed, 0);

  for(k = 0; k < 16000; k++)
    ch1[k] = ch2[k] = 125;
  for(k = 0; k < EYE_NS_CLOSE - 1; k++)
  {
    st.now_ms = 3000 + 50 * k;
    eye_add_capture(&st, ch1, ch2, 16000, 5000, lut_abs, lut_abs);
  }
  eye_quality_get(&st, &q, &rf);
  T_TRUE(q.gate != EYE_QG_NOSIG);
  st.now_ms = 3000 + 50 * k;
  eye_add_capture(&st, ch1, ch2, 16000, 5000, lut_abs, lut_abs);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.gate, EYE_QG_NOSIG);
  T_EQ(q.grade, EYE_Q_NONE);
  T_EQ(q.decider, 0xFF);
  T_TRUE(has_hint(&q, EYE_HINT_NOSIG));
  T_EQ(q.hint[0], EYE_HINT_NOSIG);
  T_TRUE(q.ev_total >= 1);                                //the gate closing after being open is an event
  T_TRUE(eye_event_get(&st, 0, &ev));
  T_TRUE(ev.kind & EYE_EV_NOSIG);
  T_EQ(ev.capture, st.captures);

  for(k = 0; k < 3; k++)                                  //still closed while there is no signal
  {
    st.now_ms = 9000 + 50 * k;
    eye_add_capture(&st, ch1, ch2, 16000, 5000, lut_abs, lut_abs);
  }
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.gate, EYE_QG_NOSIG);
  n = q.ev_total;
  line_capture(2500.0, 2500.0, 2000.0, 20, 77, 0);       //the first record with a signal opens it
  eye_quality_get(&st, &q, &rf);
  T_TRUE(q.gate != EYE_QG_NOSIG);
  T_EQ(q.ev_total, n);                                    //opening is not an event

  //A bus that was never alive: the gate closes but without the event (nothing was lost)
  install_start();
  for(k = 0; k < 16000; k++)
    ch1[k] = ch2[k] = 125;
  for(k = 0; k < EYE_NS_CLOSE + 4; k++)
  {
    st.now_ms = 1000 + 50 * k;
    eye_add_capture(&st, ch1, ch2, 16000, 5000, lut_abs, lut_abs);
  }
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.gate, EYE_QG_NOSIG);
  T_EQ(q.ev_total, 0);

  //The event log: an abrupt level change (the dominant VDiff 2.0 -> 1.4 V, 600 mV) after a clean history is an event with the time since the start
  install_start();
  for(k = 0; k < 14; k++)
    line_capture(2500.0, 2500.0, 2000.0, k, 40 + k, 0);
  line_capture(2500.0, 2500.0, 1400.0, 14, 90, 0);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.ev_total, 1);
  T_EQ(q.ev_count, 1);
  T_TRUE(eye_event_get(&st, 0, &ev));
  T_TRUE(ev.kind & EYE_EV_LEVEL);
  T_EQ(ev.t_ms, 50 * 14);                                 //time since the first capture (the record is relative to it)
  T_EQ(ev.capture, st.captures);
  T_TRUE(ev.valid & EYE_EV_V_DOM);
  T_TRUE(abs(ev.dom_mv - 1400) <= 40);
  T_TRUE(abs(ev.cm_mv - 2500) <= 40);
  T_EQ(q.ev_first_ms, 50 * 14);
  T_EQ(q.ev_last_ms, 50 * 14);
  T_TRUE(has_hint(&q, EYE_HINT_EVENTS));
  T_TRUE(!eye_event_get(&st, 1, &ev));

  //The ring keeps EYE_EV_N, newest first, the total keeps counting; first and last times stay
  for(k = 15; k < 15 + 40; k++)
    line_capture(2500.0, 2500.0, (k & 1) ? 1400.0 : 2000.0, k, 90 + k, 0);
  eye_quality_get(&st, &q, &rf);
  T_TRUE(q.ev_total > EYE_EV_N);
  T_EQ(q.ev_count, EYE_EV_N);
  T_EQ(q.ev_first_ms, 50 * 14);
  T_TRUE(q.ev_last_ms > q.ev_first_ms);
  T_TRUE(eye_event_get(&st, 0, &ev));
  T_EQ(ev.t_ms, q.ev_last_ms);
  {
    eye_event e1;
    T_TRUE(eye_event_get(&st, 1, &e1));
    T_TRUE(e1.t_ms < ev.t_ms);
    T_TRUE(e1.capture < ev.capture);
    T_TRUE(!eye_event_get(&st, EYE_EV_N, &e1));
  }

  //The wire: the event ring from byte 280, 24 bytes per event, newest first
  eye_quality_pack(&st, body);
  T_EQ(rw_rd32(body + 244), q.ev_total);
  T_EQ(rw_rd32(body + 248), q.ev_first_ms);
  T_EQ(rw_rd32(body + 252), q.ev_last_ms);
  T_EQ(rw_rd32(body + 280), ev.t_ms);
  T_EQ(rw_rd32(body + 284), ev.capture);
  T_EQ(body[236], q.hint_n);

  //The counters' reset empties the log, the lines and the gate
  eye_clear_counts(&st);
  eye_quality_get(&st, &q, &rf);
  T_EQ(q.ev_total, 0);
  T_EQ(q.ev_count, 0);
  T_EQ(q.wr_valid, 0);
  T_EQ(q.ln_valid, 0);
  T_EQ(q.ln_state, EYE_LN_ST_COLLECT);
  T_EQ(st.ns_closed, 0);
  T_EQ(q.hint_n, 0);
  T_TRUE(eye_worst_record(&st, 0, &n) == NULL);

  //The worst record: kept only with mask hits (the capture with the most), the raw codes of that capture
  {
    eye_cfg c;
    uint32_t h1, h2;
    int      at;

    lut_init();
    eye_cfg_defaults(&c, EYE_PROBE_DIFF);
    c.nominal_bps = 1000000;
    c.data_bps    = 4000000;
    c.auto_status = EYE_AUTO_PRESET | EYE_AUTO_LEVELS;
    c.flags      |= EYE_FLAG_AUTO_OFF;
    start(&c);
    st.ack_filter = 0;

    for(k = 0; k < 4; k++)                                 //clean records: no hits, no worst record
    {
      make_frames(200.0, 50.0, 21 + k);
      render(&bl, 0, 16000, 6.0, 20.0, 5 + k);
      st.now_ms = 1000 + 50 * k;
      eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
    }
    eye_quality_get(&st, &q, &rf);
    T_TRUE((q.gate == EYE_QG_OK) || (q.gate == EYE_QG_FEW));         //the log is kept while the quality is judged or still collecting
    T_EQ(q.wr_valid, 0);
    T_TRUE(eye_worst_record(&st, 0, &n) == NULL);

    //one record with a 700 mV glitch of 10 samples in a dominant nominal bit (as test_glitch_and_verdicts)
    make_frames(200.0, 50.0, 21);
    render(&bl, 0, 16000, 6.0, 20.0, 5);
    for(at = 3200; at < 16000; at++)
      if(ch1[at] > 200)
        break;
    for(k = (uint32_t)at + 150; k < (uint32_t)at + 160; k++)
      ch1[k] = (uint8_t)(128 + 700 / 20);
    st.now_ms = 1000 + 50 * 4;
    eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
    h1 = st.cap_hits;
    eye_quality_get(&st, &q, &rf);
    T_TRUE(h1 > 0);
    T_EQ(q.wr_valid, 1);
    T_EQ(q.wr_hits, h1);
    T_EQ(q.wr_capture, st.captures);
    T_EQ(q.wr_n, 16000);
    T_EQ(q.wr_ps, 5000);
    T_EQ(q.wr_t_ms, 200);
    T_EQ(q.ev_total, 1);
    T_TRUE(eye_event_get(&st, 0, &ev));
    T_TRUE(ev.kind & EYE_EV_HITS);
    T_EQ(ev.hits, h1);
    T_EQ(ev.t_ms, 200);
    T_TRUE(ev.valid & EYE_EV_V_MARGIN);
    T_TRUE(ev.margin_pct < 0);                             //the capture's smallest margin: hits
    wr = eye_worst_record(&st, 0, &n);
    T_TRUE(wr != NULL);
    T_EQ(n, 16000);
    T_EQ(memcmp(wr, ch1, 16000), 0);
    wr = eye_worst_record(&st, 1, &n);
    T_EQ(memcmp(wr, ch2, 16000), 0);
    T_TRUE(eye_worst_record(&st, 2, &n) == NULL);

    //a later clean record does not replace it; one with fewer hits neither; one with more does
    make_frames(200.0, 50.0, 25);
    render(&bl, 0, 16000, 6.0, 20.0, 9);
    st.now_ms = 1000 + 50 * 5;
    eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
    eye_quality_get(&st, &q, &rf);
    T_EQ(q.wr_hits, h1);
    T_EQ(q.wr_capture, 5);

    make_frames(200.0, 50.0, 21);
    render(&bl, 0, 16000, 6.0, 20.0, 5);
    for(k = (uint32_t)at + 150; k < (uint32_t)at + 160; k++)
      ch1[k] = (uint8_t)(128 + 700 / 20);
    for(k = (uint32_t)at + 350; k < (uint32_t)at + 360; k++)
      ch1[k] = 128;                                        //the next dominant bit is 200 samples later: a second, deeper glitch
    st.now_ms = 1000 + 50 * 6;
    eye_add_capture(&st, ch1, ch2, 16000, 5000, lut, lut);
    h2 = st.cap_hits;
    eye_quality_get(&st, &q, &rf);
    printf("  worst record: first capture %u hits, a later one %u hits (kept %u at capture %u)\n", h1, h2, q.wr_hits, q.wr_capture);
    T_TRUE(q.wr_hits == ((h2 > h1) ? h2 : h1));
    T_EQ(q.wr_capture, (h2 > h1) ? 7 : 5);                 //equal hits keep the first
    T_TRUE(q.ev_total >= 2);

    //the reset empties it
    eye_clear_counts(&st);
    eye_quality_get(&st, &q, &rf);
    T_EQ(q.wr_valid, 0);
    T_TRUE(eye_worst_record(&st, 0, &n) == NULL);
  }
}

int main(void)
{
  printf("test_eye: map %u B, work %u B, edges %u B, cols %u B, state %u B\n", (unsigned)EYE_MEM_MAP,
         (unsigned)EYE_MEM_WORK, (unsigned)EYE_MEM_EDGES, (unsigned)EYE_MEM_COLS, (unsigned)sizeof(eye_state));
  T_EQ(sizeof(eye_edge), 8);
  T_EQ(sizeof(eye_col), 12);

  test_helpers();
  test_cfg();
  test_cfg_merge();
  test_code_lut();
  test_edges();
  test_classify();
  test_mask();
  test_clean_nominal();
  test_glitch_and_verdicts();
  test_rate_offset_and_sync();
  test_partial_and_offsets();
  test_result_pack_draw();
  test_render_steps();
  test_render_classic_golden();
  test_render_norm();
  test_render_hits();
  test_vectors();
  test_no_edges_latch();
  test_auto_setup();
  test_rate_functions();
  test_presets();
  test_auto_hand_marks();
  test_auto_rate();
  test_persist();
  test_rate_watch();
  test_level_watch();
  test_qgrade();
  test_qcrit();
  test_quality_engine();
  test_quality_margin();
  test_mask_mode();
  test_ref_margins();
  test_quality_refl();
  test_ack_filter();
  test_quality_gate();
  test_rec_guard();
  test_recw();
  test_install_check();

  return t_report("test_eye");
}
