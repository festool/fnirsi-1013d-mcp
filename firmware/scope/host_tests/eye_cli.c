// eye_cli.c - the eye engine (eye_core.c) as a filter for the Python reference check (mcp/tests/test_canfd_eye.py).
//
// stdin:  "EYE1", u32 n, u32 sample_ps, u32 captures, the 64-byte CFG body, lut1[256] i16, lut2[256] i16, then per capture
//         ch1[n] and ch2[n] codes (all little-endian)
// stdout: the 96-byte RESULT body, the map (EYE_W x EYE_H u16, row-major), the column statistics (EYE_UI_COLS x
//         {i16 min_hi, i16 max_lo, u32 band, u32 total}), u32 edges of the last capture
// canfd-render: with the argument "render" also the 728 x 400 RGB565 picture eye_render paints (the cfg's display byte;
//         pixels it leaves alone stay 0x0001), and the palette (256 u16)
// canfd-render auto setup: CFG byte 63 of the input is the starting status (EYE_AUTO_*; a request's byte 63 is ignored
//         on the scope, here it starts the measuring); last of all the final 64-byte CFG body (byte 63 = the status),
//         u8 auto_trig_code, u8 auto_trig_new, u32 auto_caps
// canfd-render auto setup P3: the argument "hand" marks data_bps as set by hand (eye_cfg.rate_hand: not on the wire); the
//         tail goes on with the data-rate estimate: u32 rate_caps, u32 total, then per standard rate u32 n1, u32 nfit,
//         u32 sk, u64 sd (EYE_RATE_N of them)
// fw 0.4.15: the argument "noguard" turns the record-start guard (EYE_REC_GUARD) off (it is on otherwise)
// fw 0.4.14: the argument "nofilter" turns the ACK edge filter off (it is on otherwise); the argument "acks" ends the plain output with u32 ack_edges, u32 ack_hits
// fw 0.4.13: the argument "quality" (with or instead of "hand") writes only the signal quality after the captures: the 664-byte
//         body (eye_quality_pack), the edge histograms (2 x EYE_REFL_W x EYE_REFL_BINS bytes), u32 refl_n[2], i16 lvl_lo, i16
//         lvl_hi, u8 lvl_ok, u8 q_prev[EYE_QM_N] (3 + 4 + 2 bytes), then the final 64-byte CFG body
// fw 0.4.19: the body is 664 bytes (EYE_QUALITY_LEN: line levels, hints, event log); the capture i is given eye_state.now_ms = 1000 + 50 i;
//         the quality output ends with the worst capture's raw record: u16 n (0 when none), ch1[n], ch2[n]

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "eye_core.h"

static uint16_t map[EYE_W * EYE_H];
static int16_t  work[EYE_MAX_SAMPLES];
static eye_edge edges[EYE_MAX_EDGES];
static eye_col  cols[EYE_UI_COLS];
static uint8_t  ch1[EYE_MAX_SAMPLES], ch2[EYE_MAX_SAMPLES];
static uint16_t fb[2 * EYE_H * 2 * EYE_W];

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

static int rd(void *p, size_t n) { return fread(p, 1, n, stdin) == n; }

static void wr16(uint32_t v) { uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) }; fwrite(b, 1, 2, stdout); }
static void wr32(uint32_t v) { wr16(v); wr16(v >> 16); }

int main(int argc, char **argv)
{
  eye_state  s;
  eye_cfg    c;
  eye_result r;
  uint8_t    hdr[16], cfg[EYE_CFG_LEN], lb[1024], out[EYE_RESULT_LEN];
  int16_t    lut1[256], lut2[256];
  uint32_t   n, ps, ncap, i;

  if(!rd(hdr, 16) || memcmp(hdr, "EYE1", 4) || !rd(cfg, sizeof(cfg)) || !rd(lb, sizeof(lb)))
  {
    fprintf(stderr, "eye_cli: bad input\n");
    return 2;
  }

  n    = rd32(hdr + 4);
  ps   = rd32(hdr + 8);
  ncap = rd32(hdr + 12);

  if(n > EYE_MAX_SAMPLES)
  {
    fprintf(stderr, "eye_cli: n > %u\n", EYE_MAX_SAMPLES);
    return 2;
  }

  for(i = 0; i < 256; i++)
  {
    lut1[i] = (int16_t)(lb[2 * i] | (lb[2 * i + 1] << 8));
    lut2[i] = (int16_t)(lb[512 + 2 * i] | (lb[512 + 2 * i + 1] << 8));
  }

  eye_init(&s, map, work, edges, cols);
  eye_cfg_unpack(&c, cfg);
  c.auto_status = cfg[63];

  if(eye_cfg_check(&c) >= 0)
  {
    fprintf(stderr, "eye_cli: CFG field at offset %d invalid\n", eye_cfg_check(&c));
    return 2;
  }

  for(i = 1; i < (uint32_t)argc; i++)
    if(!strcmp(argv[i], "hand"))
      c.rate_hand = 1;

  eye_set_cfg(&s, &c);
  s.state = EYE_ST_RUNNING;

  for(i = 1; i < (uint32_t)argc; i++)
    if(!strcmp(argv[i], "nofilter"))
      s.ack_filter = 0;                           //fw 0.4.14: the ACK edge filter off
    else if(!strcmp(argv[i], "noguard"))
      s.rec_guard = 0;                            //fw 0.4.15: the record-start guard off (what 0.4.14 did)

  for(i = 0; i < ncap; i++)
  {
    if(!rd(ch1, n) || !rd(ch2, n))
    {
      fprintf(stderr, "eye_cli: short capture %u\n", i);
      return 2;
    }

    s.now_ms = 1000 + 50 * i;                     //fw 0.4.19: the event log's clock (the Python helpers use the same)
    eye_add_capture(&s, ch1, ch2, n, ps, lut1, lut2);
  }

  for(i = 1; i < (uint32_t)argc; i++)
    if(!strcmp(argv[i], "quality"))
    {
      uint8_t qb[EYE_QUALITY_LEN];

      eye_quality_pack(&s, qb);
      fwrite(qb, 1, sizeof(qb), stdout);
      fwrite(s.refl_h, 1, sizeof(s.refl_h), stdout);
      wr32(s.refl_n[0]);
      wr32(s.refl_n[1]);
      wr16((uint16_t)s.lvl_lo);
      wr16((uint16_t)s.lvl_hi);
      fputc(s.lvl_ok, stdout);
      fwrite(s.q_prev, 1, EYE_QM_N, stdout);
      eye_cfg_pack(&s.cfg, cfg);
      fwrite(cfg, 1, sizeof(cfg), stdout);
      wr16(s.wr_valid ? s.wr_n : 0);              //fw 0.4.19: the worst capture's raw record: u16 n, ch1[n], ch2[n]
      if(s.wr_valid)
      {
        fwrite(s.wr_ch[0], 1, s.wr_n, stdout);
        fwrite(s.wr_ch[1], 1, s.wr_n, stdout);
      }
      return 0;
    }

  eye_result_get(&s, &r);
  eye_result_pack(&r, out);
  fwrite(out, 1, sizeof(out), stdout);

  for(i = 0; i < EYE_W * EYE_H; i++)
    wr16(map[i]);

  for(i = 0; i < EYE_UI_COLS; i++)
  {
    wr16((uint16_t)cols[i].min_hi);
    wr16((uint16_t)cols[i].max_lo);
    wr32(cols[i].band);
    wr32(cols[i].total);
  }

  wr32(s.nedges);

  if((argc > 1) && !strcmp(argv[1], "render"))
  {
    uint16_t pal[256];

    eye_palette(pal, s.cfg.display);
    for(i = 0; i < 4 * EYE_W * EYE_H; i++)
      fb[i] = 1;
    eye_render(&s, fb, 2 * EYE_W, pal);
    for(i = 0; i < 4 * EYE_W * EYE_H; i++)
      wr16(fb[i]);
    for(i = 0; i < 256; i++)
      wr16(pal[i]);
  }

  eye_cfg_pack(&s.cfg, cfg);
  fwrite(cfg, 1, sizeof(cfg), stdout);
  fwrite(&s.auto_trig_code, 1, 1, stdout);
  fwrite(&s.auto_trig_new, 1, 1, stdout);
  wr32(s.auto_caps);
  wr32(s.rate_caps);
  wr32(s.rate.total);

  for(i = 0; i < EYE_RATE_N; i++)
  {
    wr32(s.rate.n1[i]);
    wr32(s.rate.nfit[i]);
    wr32(s.rate.sk[i]);
    wr32((uint32_t)s.rate.sd[i]);
    wr32((uint32_t)((uint64_t)s.rate.sd[i] >> 32));
  }

  for(i = 1; i < (uint32_t)argc; i++)
    if(!strcmp(argv[i], "acks"))
    {
      wr32(s.ack_edges);                          //fw 0.4.14: what the ACK edge filter left out
      wr32(s.ack_hits);
    }

  return 0;
}
