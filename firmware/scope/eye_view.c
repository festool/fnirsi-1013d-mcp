//----------------------------------------------------------------------------------------------------------------------------------
// eye_view.c - CAN / CAN FD eye diagram and mask test view (see eye_view.h, docs/plans/canfd-eye-design.md section 6).
//
// Per UI pass while shown: a new capture (eye_view_new_data from pc_glue_ui_capture or the host capture path) is folded
// once by eye_core.c with the channels' code -> mV tables (GET_CHANNEL's scale, pc_channel_eye_lut) and the record's
// sample period; the map decays for the elapsed time when a persistence is set; the trace area is painted. Graded (the
// default, canfd-render, docs/plans/canfd-eye-render.md): dim grid, the decision guides (Dom / Th / Rec levels, the
// mask's extent, the sample point and its usable window, 0 / 1 UI ticks) under the traffic, the map as 2 x 2 pixel
// blocks through a log-scaled step palette, a density legend, the mask outline in amber (red once it has hits).
// Classic (CFG display bit 4): the picture before canfd-render. Then the recommended sample point, and the counters as
// text. RUN accumulates, STOP freezes (no new captures arrive).
//
// canfd-ui: the button row at the bottom right of the plot (Pause / Resume, Reset, Quality, Setup, Exit; ui_eye.h) and its touch
// (eye_view_touch, pc_glue_spectrum_touch); the actions run pc_hal_eye_ctrl, the function EYE_CTRL runs.
//
// Not benched: CPU time per capture, the record length the UI captures have (scopesettings.samplecount), the decimated
// records' 8-bit trace buffers, inverted channels (the table is not inverted) [U].
//----------------------------------------------------------------------------------------------------------------------------------

#include <stdint.h>
#include <string.h>

#include "eye_view.h"
#include "eye_core.h"
#include "types.h"
#include "variables.h"
#include "display_lib.h"
#include "fnirsi_1013d_scope.h"
#include "pc_hal.h"
#include "pc_cmds.h"
#include "spec_fmt.h"
#include "ui_fmt.h"
#include "ui_eye.h"
#include "ui_skin.h"
#include "touchpanel.h"

pc_session *pc_glue_session(void);       //pc_hal_scope.c

//The buffers (design section 5): 145,600 + 32,768 + 16,384 + 2,184 B in .bss, the two tables, the palette
static uint16_t  ev_map[EYE_W * EYE_H] __attribute__((aligned(8)));
static int16_t   ev_work[EYE_MAX_SAMPLES];
static eye_edge  ev_edges[EYE_MAX_EDGES];
static eye_col   ev_cols[EYE_UI_COLS];
static int16_t   ev_lut[2][256];
static uint16_t  ev_pal[EYE_PAL_COUNT][256];     //canfd-render: the graded ramps (EYE_LEVELS steps, eye_palette)
static uint16_t  ev_pal_classic[256];             //the Classic renderer's palette, as before canfd-render
static eye_state ev;
static eye_cfg   ev_boot;              //fw 0.4.8: the restored configuration until the engine is first used
static uint8_t   ev_boot_set;

static struct
{
  uint8  ready, fresh;
  uint32 last_ms, seed;
} evs;

#define EV_BLINK_MS 500                              //canfd-render: half a period of the mask hit blink

//Trace area: the map's 364 x 200 cells as 2 x 2 pixels
#define EV_X0      2
#define EV_Y0      49
#define EV_PW      (2 * EYE_W)
#define EV_PH      (2 * EYE_H)

//----------------------------------------------------------------------------------------------------------------------------------

//RGB565 of a 24-bit colour
static uint16_t ev_565(uint32_t r, uint32_t g, uint32_t b)
{
  return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

//Heat palette as canfd_eye.py _heat: dark blue, blue, cyan, green, yellow, red, white over 0.15 .. 1 (entry 0 = empty)
static void ev_palette_classic(void)
{
  static const uint8_t stops[7][3] = { { 0, 0, 40 }, { 0, 0, 255 }, { 0, 255, 255 }, { 0, 255, 0 }, { 255, 255, 0 },
                                       { 255, 0, 0 }, { 255, 255, 255 } };
  uint32_t i, c;

  ev_pal_classic[0] = 0;

  for(i = 1; i < 256; i++)
  {
    //x = 0.15 + 0.85 (i - 1) / 254 in 1/6 steps of the stops, Q8 fraction
    uint32_t pos = (6 * (153 * 254 + 867 * (i - 1)) * 256) / (1020 * 254), k = pos >> 8, f = pos & 255;
    uint32_t rgb[3];

    if(k >= 6)
    {
      k = 5;
      f = 256;
    }

    for(c = 0; c < 3; c++)
      rgb[c] = (stops[k][c] * (256 - f) + stops[k + 1][c] * f) >> 8;

    ev_pal_classic[i] = ev_565(rgb[0], rgb[1], rgb[2]);
  }
}

eye_state *eye_view_engine(void)
{
  if(!evs.ready)
  {
    eye_cfg c;

    eye_init(&ev, ev_map, ev_work, ev_edges, ev_cols);
    eye_cfg_defaults(&c, EYE_PROBE_DIFF);
    if(ev_boot_set)
      c = ev_boot;                      //fw 0.4.8: what the settings record held (eye_persist_restore)
    eye_set_cfg(&ev, &c);
    uint32 p;

    for(p = 0; p < EYE_PAL_COUNT; p++)
      eye_palette(ev_pal[p], (uint8)p);
    ev_palette_classic();
    evs.ready = 1;
  }

  return &ev;
}

void eye_view_settings_restore(const uint16_t *w)
{
  eye_persist_restore(w, &ev_boot);
  ev_boot_set = 1;

  if(evs.ready)
    eye_set_cfg(&ev, &ev_boot);
}

//Also called from the power-off interrupt: no initialisation of the engine, no waiting
void eye_view_settings_pack(uint16_t *w)
{
  eye_cfg c;

  if(evs.ready)
    c = ev.cfg;
  else if(ev_boot_set)
    c = ev_boot;
  else
    eye_cfg_defaults(&c, EYE_PROBE_DIFF);

  eye_persist_pack(&c, w);
}

void eye_view_settings_defaults(void)
{
  eye_cfg c;

  eye_cfg_defaults(&c, EYE_PROBE_DIFF);
  ev_boot     = c;
  ev_boot_set = 1;

  if(evs.ready)
  {
    eye_set_cfg(&ev, &c);
    eye_clear_map(&ev);
    eye_clear_counts(&ev);
  }
}

int eye_view_active(void)
{
  return evs.ready && (ev.state != EYE_ST_OFF);
}

void eye_view_new_data(void)
{
  evs.fresh = 1;
}

void eye_view_exit(void)
{
  if(evs.ready)
    ev.state = EYE_ST_OFF;
}

//----------------------------------------------------------------------------------------------------------------------------------

//The record's sample period: N x 5 ns with the decimation filter, else (divider + 1) x 5 ns (GET_TIMEBASE's rule)
static uint32_t ev_sample_ps(void)
{
  pc_decim_cfg dc;
  int          written;
  uint64       ps;

  pc_hal_decim_current(&dc, &written);
  ps = 5000ull * (dc.k ? (uint64)dc.n : ((uint64)pc_hal_divider_now() + 1));
  return (ps > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)ps;
}

static void ev_fold(void)
{
  uint32_t n = scopesettings.samplecount;
  int      need1 = ev.cfg.probe != EYE_PROBE_CH2, need2 = ev.cfg.probe != EYE_PROBE_CH1;

  if((uint32_t)fpgasettings.totalsamples < n)
    n = fpgasettings.totalsamples;
  if(n > EYE_MAX_SAMPLES)
    n = EYE_MAX_SAMPLES;

  if((need1 && !scopesettings.channel1.enable) || (need2 && !scopesettings.channel2.enable))
  {
    ev.warn = EYE_W_CH_OFF;
    return;
  }

  if(n < 16)
    return;

  pc_channel_eye_lut(0, ev_lut[0]);
  pc_channel_eye_lut(1, ev_lut[1]);
  ev.now_ms = timer0ticks;                         //fw 0.4.19: the event log's clock (1 ms tick)
  eye_add_capture(&ev, scopesettings.channel1.tracebuffer, scopesettings.channel2.tracebuffer, n, ev_sample_ps(),
                  ev_lut[0], ev_lut[1]);

  //canfd-render auto setup: the trigger level between the trigger channel's two levels (eye_core.c auto_measure)
  if(ev.auto_trig_new)
  {
    pc_hw_trigger t;

    ev.auto_trig_new = 0;
    pc_hal_trigger_read(&t);
    t.level = ev.auto_trig_code;
    pc_hal_trigger_write(&t, PC_TRG_LEVEL);
  }
}

//Persistence 1 / 5 / 20 s: k = tau / (tau + dt) per pass (first order), dithered
static void ev_decay(void)
{
  static const uint32 tau_ms[4] = { 0, 1000, 5000, 20000 };
  uint32 now = timer0ticks, dt = now - evs.last_ms, tau = tau_ms[ev.cfg.persist & 3];

  evs.last_ms = now;

  if(!tau || !dt || (ev.state != EYE_ST_RUNNING))
    return;

  evs.seed = evs.seed * 1664525u + 1013904223u;
  eye_decay(&ev, (uint32_t)(((uint64)tau << 16) / (tau + dt)), evs.seed >> 8);
}

//----------------------------------------------------------------------------------------------------------------------------------
// Drawing (into displaybuffertmp, then the trace area is copied to the screen as the spectrum view does)

static int32 ev_clip(int32 v, int32 lo, int32 hi)
{
  return (v < lo) ? lo : (v > hi) ? hi : v;
}

//Screen y of a voltage (clipped into the trace area)
static uint32 ev_y(int32 mv)
{
  return (uint32)ev_clip(EV_Y0 + ((eye_row_q4(&ev, mv) * 2) >> 4), EV_Y0, EV_Y0 + EV_PH - 1);
}

//Screen x of a phase in the shown UI copy, per mille (-500 .. 1500)
static uint32 ev_x_pm(int32 pm)
{
  return (uint32)ev_clip(EV_X0 + ((pm + 500) * EV_PW) / 2000, EV_X0, EV_X0 + EV_PW - 1);
}

static void ev_text(uint32 x, uint32 y, uint32 color, const char *s)
{
  display_set_fg_color(color);
  display_set_font(&font_2);
  display_text(x, y, (int8 *)s);
}

//v / 10^d with d decimals ("2.000")
static char *ev_fixed(char *p, uint32 v, uint32 d)
{
  uint32 div = 1, i;

  for(i = 0; i < d; i++)
    div *= 10;

  p = fmt_uint(p, v / div);

  if(d)
  {
    uint32 f = v % div;

    *p++ = '.';
    for(i = d; i > 0; i--)
    {
      uint32 dd = 1, j;

      for(j = 1; j < i; j++)
        dd *= 10;
      *p++ = (char)('0' + (f / dd) % 10);
    }
  }

  *p = 0;
  return p;
}

//Per mille as a percentage with one decimal ("75.0 %")
static char *ev_pct(char *p, uint32 pm)
{
  p = ev_fixed(p, pm, 1);
  return fmt_str(p, " %");
}

//canfd-render: dim colours, drawn before the map so the traffic stays on top
#define EV_GRID_DIM     0x00282828
#define EV_GRID_BIT     0x00484848
#define EV_GUIDE        0x00285A5A      //the decision-criteria guides (dotted, teal)
#define EV_GUIDE_TEXT   0x00609C9C
#define EV_SCALE_BAR    0x00407878      //the 0 .. 1 UI scale under the plot (the usable window sits on it in EV_GUIDE_TEXT)
#define EV_THRESHOLD    0x00505050      //grey, dotted
#define EV_REF          0x0080B0FF      //fw 0.4.16: the Auto-Track reference mask and its badge: a neutral blue, no grade colour

static void ev_draw_grid(void)
{
  int32 q;

  //Every 0.25 UI from -0.25 to 1.25; the bit boundaries 0 and 1 brighter
  for(q = -1; q <= 5; q++)
  {
    uint32 x = ev_x_pm(q * 250);

    if((q == 0) || (q == 4))
    {
      display_set_fg_color(EV_GRID_BIT);
      display_draw_vert_line(x, EV_Y0, EV_Y0 + EV_PH - 1);
    }
    else
    {
      display_set_fg_color(EV_GRID_DIM);
      display_draw_vert_dots(x, EV_Y0, EV_Y0 + EV_PH - 1, 4);
    }
  }
}

//fw 0.4.16: the vertical voltage scale (ui_eye_vticks): a dim dotted line and a short stub at the left edge at every tick, its label above
//the stub in small text, and the spacing as "diff 0.5 V/div" under the plot's bottom left corner (the CH1 1V/div of the screen's top
//bar is the channel's scale, not the eye's). A label is left out where it would meet a text line (the three counters / note lines at
//the top, the eye's numbers line at the bottom); the lines stay. Drawn under the map, before the guides, whatever Guides says.
#define EV_SCALE_TEXT    0x00808080
#define EV_SCALE_LINE    0x00303030
#define EV_SCALE_Y       (EV_Y0 + EV_PH + 8)
#define EV_SCALE_TOP_END (EV_Y0 + 68)           //the text lines of the top left end here (4 lines of 16 px from y 53)

static void ev_draw_vscale(void)
{
  int32 first, step, i, n = ui_eye_vticks(&ev.cfg, &first, &step);
  char  t[24];

  for(i = 0; i < n; i++)
  {
    int32  v = first + i * step;
    uint32 y = ev_y(v);
    int32  y0 = (int32)y - 14;

    display_set_fg_color(EV_SCALE_LINE);
    display_draw_horz_dots(y, EV_X0, EV_X0 + EV_PW - 1, 8);
    display_set_fg_color(EV_GRID_BIT);
    display_draw_horz_line(y, EV_X0, EV_X0 + 5);

    if(y0 < (int32)EV_Y0)
      y0 = (int32)y + 2;

    if((y0 < (int32)EV_SCALE_TOP_END) || ((y0 + 14 > (int32)UI_EYE_NUMBERS_Y) && (y0 < (int32)UI_EYE_NUMBERS_Y + 14)))
      continue;

    ui_eye_vtick_label(t, v);
    ev_text(EV_X0 + 8, (uint32)y0, EV_SCALE_TEXT, t);
  }

  ui_eye_scale_text(&ev.cfg, t);
  ev_text(EV_X0 + 6, EV_SCALE_Y, EV_SCALE_TEXT, t);
}

//Classic: the grid, threshold and band over the map, as before canfd-render
static void ev_draw_grid_classic(void)
{
  int32 q;

  for(q = -1; q <= 5; q++)
  {
    uint32 x = ev_x_pm(q * 250);

    display_set_fg_color(((q == 0) || (q == 4)) ? 0x00707070 : 0x00383838);
    if((q == 0) || (q == 4))
      display_draw_vert_line(x, EV_Y0, EV_Y0 + EV_PH - 1);
    else
      display_draw_vert_dots(x, EV_Y0, EV_Y0 + EV_PH - 1, 4);
  }

  display_set_fg_color(0x00508CC8);
  display_draw_horz_line(ev_y(ev.cfg.threshold_mv), EV_X0, EV_X0 + EV_PW - 1);
  display_draw_horz_dots(ev_y(ev.cfg.band_lo_mv), EV_X0, EV_X0 + EV_PW - 1, 3);
  display_draw_horz_dots(ev_y(ev.cfg.band_hi_mv), EV_X0, EV_X0 + EV_PW - 1, 3);
}

//The guides (ui_eye_guide): the band's dominant and recessive sides and the threshold as lines across the plot with
//their labels at the right edge (between the rails at 1.25 .. 1.5 UI, where the eye is empty), the configured sample
//point as a dotted vertical line labelled above the numbers line, the usable sample-point window as a bracket there
static void ev_draw_guides(const eye_result *r)
{
  char  t[32];
  int32 v, v2;
  int   g;

  uint32 ly[3], lab[4];

  for(g = UI_EYE_G_DOM; g <= UI_EYE_G_REC; g++)
  {
    ui_eye_guide(g, &ev.cfg, &v, &v2, t);
    ly[g] = ev_y(v);
    //all dotted and dim; the threshold a little denser
    display_set_fg_color((g == UI_EYE_G_TH) ? EV_THRESHOLD : EV_GUIDE);
    display_draw_horz_dots(ly[g], EV_X0, EV_X0 + EV_PW - 1, (g == UI_EYE_G_TH) ? 2 : 4);
  }

  //Right margin, right-aligned: the levels, then the mask's extent (it sat right of the outline and met the next
  //bit's crossing there); the margin is the middle of the following bit, clear of the traces
  ui_eye_label_ys(ly, ui_eye_guide(UI_EYE_G_MASK, &ev.cfg, &v, &v2, t), EV_Y0, UI_EYE_NUMBERS_Y - 22, lab);
  for(g = UI_EYE_G_DOM; g <= UI_EYE_G_MASK; g++)
    if((g < UI_EYE_G_MASK) || lab[3])
    {
      ui_eye_guide(g, &ev.cfg, &v, &v2, t);
      ev_text(EV_X0 + EV_PW - 4 - ui_text_width(&font_2, t), lab[g], EV_GUIDE_TEXT, t);
    }

  {
    uint32 mt = 0, mb = 0, x, yb = UI_EYE_NUMBERS_Y - 6;

    //The SP line stops at the mask (its hits stay readable): mask extent first, the guide's v / v2 low / high
    if(ui_eye_guide(UI_EYE_G_MASK, &ev.cfg, &v, &v2, t))
    {
      mt = ev_y(v2);
      mb = ev_y(v);
    }
    ui_eye_guide(UI_EYE_G_SP, &ev.cfg, &v, &v2, t);
    x = ev_x_pm(v);
    display_set_fg_color(EV_GUIDE);
    if(mb > mt + 4)
    {
      if(mt > EV_Y0 + 2)
        display_draw_vert_dots(x, EV_Y0, mt - 2, 2);
      if(mb + 2 < EV_Y0 + EV_PH - 1)
        display_draw_vert_dots(x, mb + 2, EV_Y0 + EV_PH - 1, 2);
    }
    else
      display_draw_vert_dots(x, EV_Y0, EV_Y0 + EV_PH - 1, 2);
    ev_text(x + 4, UI_EYE_NUMBERS_Y - 22, EV_GUIDE_TEXT, t);

    //canfd-render: a scale that runs exactly from the 0 UI line to the 1 UI line (end ticks on the lines, a tick at the configured sample
    //point); the measured usable sample-point window sits on it as a thicker, brighter bar with its own end ticks
    //the thin scale line sits one row BELOW the thick usable bar, so the stretch between a bar end and the 0 / 1 UI line stays visible
    display_set_fg_color(EV_GUIDE_TEXT);
    display_draw_horz_line(yb + 2, ev_x_pm(0), ev_x_pm(1000));
    display_draw_vert_line(ev_x_pm(0), yb - 5, yb + 5);
    display_draw_vert_line(ev_x_pm(1000), yb - 5, yb + 5);
    display_draw_vert_line(ev_x_pm((int32)eye_cfg_sp_pm(&ev.cfg)), yb - 5, yb + 2);

    if(r->sp_lo_pm != EYE_PM_NONE)
    {
      uint32 x0 = ev_x_pm(r->sp_lo_pm), x1 = ev_x_pm(r->sp_hi_pm);

      display_draw_horz_line(yb - 2, x0, x1);
      display_draw_horz_line(yb - 1, x0, x1);
      display_draw_horz_line(yb, x0, x1);
      display_draw_vert_line(x0, yb - 4, yb);
      display_draw_vert_line(x1, yb - 4, yb);
    }
  }

  //Time ticks at the bit boundaries, on the SP label's line
  ev_text(ev_x_pm(0) + 2, UI_EYE_NUMBERS_Y - 22, EV_GUIDE_TEXT, "0 UI");   //right at the line (it was 4 px off)
  ev_text(ev_x_pm(1000) + 2, UI_EYE_NUMBERS_Y - 22, EV_GUIDE_TEXT, "1 UI");
}

//The density legend: the palette's steps as a bar under the warning line (top right, above the eye's top rail at the
//default range), "1" and the scale's top in hits at its ends. Drawn over the map (it sits where the eye is empty).
#define EV_LEG_X   (EV_X0 + EV_PW / 2 + 60)
#define EV_LEG_Y   (EV_Y0 + 24)
#define EV_LEG_W   128

static void ev_draw_legend(const uint16_t *pal)
{
  char     t[16];
  uint32   i, top = eye_norm(&ev, ev.cfg.display), hits;

  for(i = 0; i < EV_LEG_W; i++)
  {
    uint16_t c = pal[1 + (i * EYE_LEVELS) / EV_LEG_W];
    uint32   y;

    for(y = 0; y < 6; y++)
      displaybuffertmp[(EV_LEG_Y + y) * 800 + EV_LEG_X + i] = c;
  }

  //The top in hits: linear map_max, log 2^(top / 256 + 1) - 1
  if(ev.cfg.display & EYE_DISP_LINEAR)
    hits = top + 1;
  else
  {
    uint32 e = (top + 256) >> 8, f = (top + 256) & 255;

    hits = (e < 17) ? (uint32)((((1u << e) * (256u + (f * 177u) / 256u)) >> 8) - 1) : 65535;   //2^f ~ 1 + 0.69 f
  }

  ev_text(EV_LEG_X - 10, EV_LEG_Y - 4, EV_GUIDE_TEXT, "1");
  fmt_str(fmt_uint(t, top ? hits : 1), " hits");
  ev_text(EV_LEG_X + EV_LEG_W + 4, EV_LEG_Y - 4, EV_GUIDE_TEXT, t);
}

static void ev_draw_mask(const eye_result *r)
{
  int32_t  xq[6], yq[6];
  uint32_t n = eye_mask_outline(&ev, xq, yq), i;

  if(!n)
    return;

  //Graded: amber (red only for hits); Classic: yellow, as before; fw 0.4.16: the Auto-Track reference mask in the reference blue
  //(EV_REF), red for hits all the same
  display_set_fg_color(r->mask_hits ? RED_COLOR : (ev.cfg.flags & EYE_FLAG_MASK_REL) ? EV_REF :
                       (ev.cfg.display & EYE_DISP_CLASSIC) ? YELLOW_COLOR : 0x00FFB000);

  for(i = 0; i < n; i++)
  {
    uint32_t j = (i + 1) % n;
    int32    x0 = ev_clip(EV_X0 + ((xq[i] * 2) >> 4), EV_X0, EV_X0 + EV_PW - 1);
    int32    y0 = ev_clip(EV_Y0 + ((yq[i] * 2) >> 4), EV_Y0, EV_Y0 + EV_PH - 1);
    int32    x1 = ev_clip(EV_X0 + ((xq[j] * 2) >> 4), EV_X0, EV_X0 + EV_PW - 1);
    int32    y1 = ev_clip(EV_Y0 + ((yq[j] * 2) >> 4), EV_Y0, EV_Y0 + EV_PH - 1);

    display_draw_line((uint32)x0, (uint32)y0, (uint32)x1, (uint32)y1);
  }
}

//canfd-render: a mask hit is one 2 x 2 pixel cell and hard to spot inside the amber fill. Like the highlight warning of a camera, the
//hits blink, at their own size: for half a second every EYE_HIT_565 cell (magenta) inside the mask's box turns white, for the next half
//second it is magenta again. ev_find_hits runs before the mask's outline is drawn (the outline would cover a cell on it, and the palette
//never holds EYE_HIT_565), ev_paint_hits after it, so a hit on the outline blinks over it.
#define EV_HIT_MAX 96

static int32 evh_x[EV_HIT_MAX], evh_y[EV_HIT_MAX], evh_n;

static void ev_find_hits(const eye_result *r)
{
  int32_t  xq[6], yq[6];
  uint32_t n = eye_mask_outline(&ev, xq, yq), i;
  int32    x0 = EV_X0 + EV_PW, x1 = EV_X0, y0 = EV_Y0 + EV_PH, y1 = EV_Y0, x, y;

  evh_n = 0;
  if(!n || !r->mask_hits)
    return;

  //The mask's box on the screen
  for(i = 0; i < n; i++)
  {
    x = EV_X0 + ((xq[i] * 2) >> 4);
    y = EV_Y0 + ((yq[i] * 2) >> 4);
    x0 = (x < x0) ? x : x0;
    x1 = (x > x1) ? x : x1;
    y0 = (y < y0) ? y : y0;
    y1 = (y > y1) ? y : y1;
  }
  x0 = ev_clip(x0, EV_X0, EV_X0 + EV_PW - 1);
  x1 = ev_clip(x1, EV_X0, EV_X0 + EV_PW - 1);
  y0 = ev_clip(y0, EV_Y0, EV_Y0 + EV_PH - 2);
  y1 = ev_clip(y1, EV_Y0, EV_Y0 + EV_PH - 2);

  //The hit cells, found at their top left pixel
  for(y = y0; (y <= y1) && (evh_n < EV_HIT_MAX); y += 2)
    for(x = x0; (x <= x1) && (evh_n < EV_HIT_MAX); x += 2)
      if(displaybuffertmp[y * 800 + x] == EYE_HIT_565)
        evh_x[evh_n] = x, evh_y[evh_n++] = y;
}

static void ev_paint_hits(void)
{
  int32 i, lit = (int32)((timer0ticks / EV_BLINK_MS) & 1);

  display_set_fg_color(lit ? WHITE_COLOR : 0x00FF00FF);          //white / the cell's own magenta
  for(i = 0; i < evh_n; i++)
    display_fill_rect((uint32)evh_x[i], (uint32)evh_y[i], 2, 2);
}

//canfd-render: why the mask sits where it does, drawn with the guides (Setup > Guides). Nothing here touches a grade.
//  white ring + "Th 1.29 V"  the reference point: the edge crosses the threshold (0 UI), where the eye's X is
//  blue ruler "+375 ns"      from there to the sample point (SP % of the bit time)
//  amber bracket "+-75 ns"   the mask's half width around the sample point (a choice of this firmware, not of ISO 11898-2)
//  amber leaders 0.9 V / 0.5 V the mask's top and bottom (the receive limits, ISO 11898-2:2016 Table 8 in ISO Fixed mode)
#define EV_DER_RULER  0x006CCCFF
#define EV_DER_MASK   0x00FFBB44

//Text on a black label so it stays readable over the traffic
static void ev_label(int32 x, int32 y, uint32 color, const char *t)
{
  uint32 w = ui_text_width(&font_2, t);

  display_set_fg_color(0x00000000);
  display_fill_rect((uint32)(x - 2), (uint32)(y - 1), w + 4, 15);
  ev_text((uint32)x, (uint32)y, color, t);
}

static char *ev_volts_short(char *p, int32 mv)
{
  uint32 a = (uint32)((mv < 0) ? -mv : mv);

  if(mv < 0)
    *p++ = '-';
  return ((a % 100) == 0) ? ev_fixed(p, a / 100, 1) : ev_fixed(p, (a + 5) / 10, 2);
}

static void ev_draw_derive(void)
{
  char   t[40], *p;
  int32  v, v2, bps = (int32)((ev.cfg.phase == EYE_PHASE_DATA) ? ev.cfg.data_bps : ev.cfg.nominal_bps);
  int32  sp = (int32)eye_cfg_sp_pm(&ev.cfg), hw = (ev.cfg.mask_hw_pm * (100 + ev.cfg.mask_margin_pct) + 50) / 100;
  int32  x0, xs, xl, xr, yth, yt, yb, ui_ns;

  if(!bps || !ui_eye_guide(UI_EYE_G_MASK, &ev.cfg, &v, &v2, t))
    return;

  ui_ns = (int32)(1000000000u / (uint32)bps);
  x0  = (int32)ev_x_pm(0);
  xs  = (int32)ev_x_pm(sp);
  xl  = (int32)ev_x_pm(sp - hw);
  xr  = (int32)ev_x_pm(sp + hw);
  yth = (int32)ev_y(ev.cfg.threshold_mv);
  yt  = (int32)ev_y(v2);                                 //the mask's top (the higher voltage)
  yb  = (int32)ev_y(v);

  //The reference point: a ring where the edge crosses the threshold, with its label
  display_set_fg_color(WHITE_COLOR);
  display_draw_rect((uint32)(x0 - 4), (uint32)(yth - 4), 9, 9);
  p = fmt_str(t, "Th ");
  p = ev_volts_short(p, ev.cfg.threshold_mv);
  fmt_str(p, " V = 0 ns");
  ev_label(x0 + 8, yth - 20, WHITE_COLOR, t);

  //The ruler from the reference point to the sample point, on the threshold line
  display_set_fg_color(EV_DER_RULER);
  display_draw_horz_line((uint32)yth, (uint32)x0, (uint32)xs);
  display_draw_vert_line((uint32)xs, (uint32)(yth - 5), (uint32)(yth + 5));
  p = fmt_str(t, "+");
  p = fmt_uint(p, (uint32)((ui_ns * sp + 500) / 1000));
  p = fmt_str(p, " ns (");
  p = ev_fixed(p, (uint32)sp, 1);
  fmt_str(p, " %)");
  ev_label(xs - 5 - (int32)ui_text_width(&font_2, t), yth - 20, EV_DER_RULER, t);       //right-aligned at the sample point, clear of the Th label

  //The mask's half width under it
  display_set_fg_color(EV_DER_MASK);
  display_draw_horz_line((uint32)(yb + 5), (uint32)xl, (uint32)xr);
  display_draw_vert_line((uint32)xl, (uint32)(yb + 2), (uint32)(yb + 8));
  display_draw_vert_line((uint32)xr, (uint32)(yb + 2), (uint32)(yb + 8));
  p = fmt_str(t, "+-");
  p = fmt_uint(p, (uint32)((ui_ns * hw + 500) / 1000));
  fmt_str(p, " ns");
  ev_label((xl + xr) / 2 - (int32)ui_text_width(&font_2, t) / 2, yb + 10, EV_DER_MASK, t);

  //The mask's top and bottom: a short leader to the left of the box, the voltage at its end
  display_set_fg_color(EV_DER_MASK);
  display_draw_horz_dots((uint32)yt, (uint32)(xl - 36), (uint32)(xl + 6), 3);
  display_draw_horz_dots((uint32)yb, (uint32)(xl - 36), (uint32)(xl + 6), 3);
  p = ev_volts_short(t, v2);
  fmt_str(p, " V");
  ev_label(xl - 38 - (int32)ui_text_width(&font_2, t), yt - 7, EV_DER_MASK, t);
  p = ev_volts_short(t, v);
  fmt_str(p, " V");
  ev_label(xl - 38 - (int32)ui_text_width(&font_2, t), yb - 7, EV_DER_MASK, t);
}

static const char *ev_warning(uint8 w)
{
  if(w & EYE_W_CH_OFF)    return "Channel off: differential needs CH1 and CH2";
  if(w & EYE_W_CLIPPED)   return "Signal clipped: increase V/div";
  if(w & EYE_W_FEW_SPU)   return "Few samples per bit: raise the sample rate";
  if(w & EYE_W_NO_EDGES)  return "No edges: check threshold and probe mode";
  if(w & EYE_W_RATE)      return "Bit rate off: fixed clock used; check the data rate";   //fw 0.4.9: Auto setup re-reads it unless set by hand
  if(w & EYE_W_OVERFLOW)  return "Too many edges: part of the record skipped";
  return 0;
}

static void ev_draw_text(const eye_result *r)
{
  char        t[96], *p;
  const char *w;
  uint32      bps = (ev.cfg.phase == EYE_PHASE_DATA) ? ev.cfg.data_bps : ev.cfg.nominal_bps, color;

  //Top line 1: what is folded
  p = fmt_str(t, (ev.cfg.data_bps > ev.cfg.nominal_bps) ? "CAN FD " : "CAN ");
  p = fmt_str(p, (ev.cfg.phase == EYE_PHASE_DATA) ? "data " : "nominal ");
  p = ev_fixed(p, bps / 1000, 3);
  p = fmt_str(p, " Mb/s  SP ");
  p = ev_pct(p, r->sp_cfg_pm);
  fmt_str(p, (ev.cfg.mask_shape == EYE_MASK_OFF) ? "  no mask" :
             (ev.cfg.flags & EYE_FLAG_MASK_REL) ? "  REL mask (ref)" : (ev.cfg.flags & EYE_FLAG_MASK_HAND) ? "  0.5-0.9V mask (hand)" : "  0.5-0.9V mask");
  ev_text(EV_X0 + 6, EV_Y0 + 4, WHITE_COLOR, t);

  //Top line 2: the live counters and the verdict
  p = fmt_str(t, "Wfm ");
  p = fmt_uint(p, r->wfm_tested);
  p = fmt_str(p, "/");
  p = fmt_uint(p, r->wfm_failed);
  p = fmt_str(p, " fail  Bits ");
  p = fmt_uint(p, r->uis_tested);
  p = fmt_str(p, "/");
  p = fmt_uint(p, r->uis_failed);
  p = fmt_str(p, "  Hits ");
  p = fmt_uint(p, r->mask_hits + r->limit_hits);
  p = fmt_str(p, "  ");
  //fw 0.4.16: with the Auto-Track mask the verdict is a reference ("REF PASS"), in the neutral blue, never the green of a PASS
  if(ev.cfg.flags & EYE_FLAG_MASK_REL)
    p = fmt_str(p, ((r->verdict == EYE_V_PASS) || (r->verdict == EYE_V_FAIL)) ? "REF " : "");
  fmt_str(p, (r->verdict == EYE_V_PASS) ? "PASS" : (r->verdict == EYE_V_FAIL) ? "FAIL" : "no data");
  color = (ev.cfg.flags & EYE_FLAG_MASK_REL) && ((r->verdict == EYE_V_PASS) || (r->verdict == EYE_V_FAIL)) ? EV_REF :
          (r->verdict == EYE_V_PASS) ? GREEN_COLOR : (r->verdict == EYE_V_FAIL) ? RED_COLOR : 0x00909090;
  ev_text(EV_X0 + 6, EV_Y0 + 20, color, t);

  if(ev.state == EYE_ST_PAUSED)
    ev_text(EV_X0 + 6, EV_Y0 + 36, YELLOW_COLOR, "Paused");
  else if(ev.state == EYE_ST_DONE)
    ev_text(EV_X0 + 6, EV_Y0 + 36, YELLOW_COLOR, "Test done: reset to run again");

  //canfd-render auto setup: what it set, or why it could not (under the state line when there is one)
  {
    int at = ui_eye_auto_text(&ev.cfg, ev.rate_why, t);

    if(at != UI_EYE_AT_NONE)
      ev_text(EV_X0 + 6, EV_Y0 + (((ev.state == EYE_ST_PAUSED) || (ev.state == EYE_ST_DONE)) ? 52 : 36),
              (at == UI_EYE_AT_WARN) ? YELLOW_COLOR : 0x00909090, t);
  }

  //Bottom line: the eye's numbers
  p = fmt_str(t, "Eye H ");
  if(r->eye_height_mv != EYE_HEIGHT_NONE)
  {
    p = ev_fixed(p, (uint32)((r->eye_height_mv > 0) ? r->eye_height_mv : 0) / 10, 2);
    p = fmt_str(p, " V  W ");
    p = ev_fixed(p, r->eye_width_pm, 3);
    p = fmt_str(p, " UI");
  }
  else
    p = fmt_str(p, "--");

  if(r->sp_lo_pm != EYE_PM_NONE)
  {
    p = fmt_str(p, "  SP usable ");
    p = ev_fixed(p, r->sp_lo_pm, 1);
    p = fmt_str(p, "-");
    p = ev_pct(p, r->sp_hi_pm);
    p = fmt_str(p, "  rec. ");
    p = ev_pct(p, r->sp_rec_pm);
  }

  p = fmt_str(p, "  TIE ");
  p = ev_fixed(p, r->tie_rms_ps / 100, 1);
  fmt_str(p, " ns rms");
  ev_text(EV_X0 + 6, UI_EYE_NUMBERS_Y, WHITE_COLOR, t);     //canfd-ui: above the button row

  //Warning, top middle; canfd-render (Graded): a last capture without a usable bit run while the eye has tested waveforms
  //is the normal case of a busy bus (records between frames), said in grey
  w = ev_warning(r->warn);
  if(w)
    ev_text(EV_X0 + EV_PW / 2 + 60, EV_Y0 + 4, YELLOW_COLOR, w);
  else if(!(ev.cfg.display & EYE_DISP_CLASSIC) && (ev.state == EYE_ST_RUNNING) && r->wfm_tested && !ev.cap_uis)
    ev_text(EV_X0 + EV_PW / 2 + 60, EV_Y0 + 4, 0x00909090, "Accumulating...");
}

//----------------------------------------------------------------------------------------------------------------------------------
// fw 0.4.13: signal quality. The badge (top right, always shown) and the detail overlay (the Quality button), both text and bars
// from ui_eye.c's pure functions (host_tests/test_ui.c); display only

#define EV_Q_GOOD       0x0040D060
#define EV_Q_WARN       0x00FFB000
#define EV_Q_BAD        0x00FF4040
#define EV_Q_NONE       0x00909090
#define EV_Q_REFL       0x0070B8FF
#define EV_Q_PANEL_EDGE 0x00606060

static uint32_t ev_q_color(uint8_t tone)
{
  return (tone == EYE_Q_GOOD) ? EV_Q_GOOD : (tone == EYE_Q_WARN) ? EV_Q_WARN : (tone == EYE_Q_BAD) ? EV_Q_BAD :
         (tone == EYE_Q_REF) ? EV_REF : EV_Q_NONE;
}

static void ev_draw_q_badge(const eye_quality *q)
{
  char     t[96];
  int      tone = ui_eye_q_badge(q, t);
  uint32_t w = ui_text_width(&font_2, t) + 14, x = UI_EYE_Q_BADGE_RIGHT - w, y = UI_EYE_Q_BADGE_Y;

  if(ui_skin_on)
  {
    //A glowing pill: the grade's colour as a thin lit rim (a quarter of it for the outer glow), a dark glossy face; two fills
    uint32_t c = ev_q_color((uint8_t)tone);

    ui_skin_rrect(x - 1, y - 1, w + 2, UI_EYE_Q_BADGE_H + 2, 9, ui_skin_mix(0x00101214, c, 70), ui_skin_mix(0x00101214, c, 40));
    ui_skin_rrect(x, y, w, UI_EYE_Q_BADGE_H, 9, c, ui_skin_mix(c, 0x00101214, 150));
    ui_skin_rrect(x + 1, y + 1, w - 2, UI_EYE_Q_BADGE_H - 2, 8, 0x00252C35, 0x0013171C);
    ev_text(x + 7, y + 2, c, t);
    return;
  }

  display_set_fg_color(0x00101010);
  display_fill_rounded_rect(x, y, w, UI_EYE_Q_BADGE_H, 4);
  display_set_fg_color(ev_q_color((uint8_t)tone));
  display_draw_rounded_rect(x, y, w, UI_EYE_Q_BADGE_H, 4);
  ev_text(x + 7, y + 2, ev_q_color((uint8_t)tone), t);
}

//The overlay's bar: a dark track, the value's fill in the metric's colour, a tick at each limit
static void ev_q_bar(uint32_t x, uint32_t y, const ui_eye_qrow *r)
{
  #define EV_QB_W UI_EYE_Q_BAR_W
  #define EV_QB_H 8

  if(ui_skin_on)
  {
    //A recessed track and a glossy fill, rounded ends
    ui_skin_rrect(x, y, EV_QB_W, EV_QB_H + 1, 4, 0x0004060A, 0x00343E4A);
    ui_skin_rrect(x + 1, y + 1, EV_QB_W - 2, EV_QB_H - 1, 3, 0x000A0D11, 0x00161B21);
  }
  else
  {
  display_set_fg_color(0x00303030);
  display_fill_rect(x, y, EV_QB_W, EV_QB_H);
  }

  if(r->fill_pm >= 0)
  {
    uint32_t f = ((uint32_t)r->fill_pm * EV_QB_W) / 1000;

    if(f && ui_skin_on)
      ui_skin_rrect(x + 1, y + 1, (f > 4) ? f - 2 : 3, EV_QB_H - 1, 3, ui_skin_gloss_top(ev_q_color(r->tone)), ui_skin_gloss_bot(ev_q_color(r->tone)));
    else if(f)
    {
      display_set_fg_color(ev_q_color(r->tone));
      display_fill_rect(x, y, f, EV_QB_H);
    }

    display_set_fg_color(WHITE_COLOR);
    display_draw_vert_line(x + ((uint32_t)r->warn_pm * (EV_QB_W - 1)) / 1000, y - 2, y + EV_QB_H + 1);
    display_draw_vert_line(x + ((uint32_t)r->good_pm * (EV_QB_W - 1)) / 1000, y - 2, y + EV_QB_H + 1);
  }
}

//fw 0.4.19: the page number "1/2" / "2/2" at the right end of the panel's title line (UI_EYE_Q_TAG_W is kept free there)
static void ev_draw_q_tag(int page)
{
  char t[8];

  ui_eye_q_page_tag(page, t);
  ev_text(UI_EYE_Q_X + UI_EYE_Q_W - 8 - ui_text_width(&font_2, t), UI_EYE_Q_Y + 6, 0x00909090, t);
}

#define EV_Q_DIM_MASK   0x0861                  //fw 0.4.15: the channel bits a shift right by 4 leaves in RGB565 (R 0x0800, G 0x0060, B 0x0001)

//The dimmed panel and its frame (the page's background)
static void ev_draw_q_panel(void)
{
  uint32_t x = UI_EYE_Q_X, y = UI_EYE_Q_Y, px, py;

  //Dim what is behind (fw 0.4.15: every colour channel to a sixteenth, so the map, mask and guide text behind it no longer show
  //through the panel's text; 0.4.13 / 0.4.14: a quarter, 0x39E7), then the panel's frame. RGB565: R bit 15 -> 11, G bits 10..9 -> 6..5,
  //B bit 4 -> 0 (EV_Q_DIM_MASK; canfd_eye.q_overlay_dim565 is the same rule)
  if(ui_skin_on)
  {
    //The same dim, with the corners left out (radius 8: a row's first pixel inside the circle), then a bezel: a drop shadow
    //on the plot below and right of the panel (3 px strips, the margin the copy rectangle leaves), a lit outline top-left, a
    //dark one bottom-right, and a second, softer outline one pixel in. Perimeter work only
    static const uint8 ins8[8] = { 5, 3, 2, 1, 1, 0, 0, 0 };

    if(ui_skin_on != 2)
    {
      display_set_fg_color(0x00020304);                                       //the drop shadow: a strip right of and one below the panel
      display_fill_rect(x + UI_EYE_Q_W, y + 6, 3, UI_EYE_Q_H - 4);
      display_fill_rect(x + 6, y + UI_EYE_Q_H, UI_EYE_Q_W - 4, 3);
    }
    for(py = y; py < y + UI_EYE_Q_H; py++)
    {
      uint32 i = (py - y < 8) ? ins8[py - y] : (py - y >= UI_EYE_Q_H - 8) ? ins8[UI_EYE_Q_H - 1 - (py - y)] : 0;
      uint32 tc = ui_skin_mix(0x001E242B, 0x0014181D, ((py - y) * 256) / UI_EYE_Q_H);       //the face: a slate that darkens downwards, one lerp per row
      uint16 tint = (uint16)(((tc >> 19) << 11) | (((tc >> 10) & 63) << 5) | ((tc >> 3) & 31));
#ifdef SK_OVERLAY_NOLIFT                                                                      //iteration 2 of the panel (docs/plans/ui-restyle-prototype.md section 9)
      tint = 0;
#endif

      for(px = x + i; px < x + UI_EYE_Q_W - i; px++)
      {
        uint16 *c = &displaybuffertmp[py * 800 + px];

        *c = (uint16)(((*c >> 4) & EV_Q_DIM_MASK) + tint);                                //dimmed to a sixteenth, then lifted onto the face (no overflow: the dimmed channels are at most 1 / 3 / 1)
      }
    }
    if(ui_skin_on == 2)
    {
      //ui-restyle v6: a complete frame. The v5 bevel (lit top-left, near-black bottom-right, a near-black drop shadow) lost its dark
      //sides against the dimmed plot, so only the top and left read as a line. Now the outer ring is a light slate on all four
      //sides, brighter on the lit top-left, the inner ring a softer slate on all four (no drop shadow: it was black on black)
      ui_skin_outline(x, y, UI_EYE_Q_W, UI_EYE_Q_H, 8, 0x0098A8BC, 0x00667789);
      ui_skin_outline(x + 1, y + 1, UI_EYE_Q_W - 2, UI_EYE_Q_H - 2, 7, 0x00465263, 0x0038424F);
    }
    else
    {
      ui_skin_outline(x, y, UI_EYE_Q_W, UI_EYE_Q_H, 8, 0x007F8DA0, 0x00060809);
      ui_skin_outline(x + 1, y + 1, UI_EYE_Q_W - 2, UI_EYE_Q_H - 2, 7, 0x00323C48, 0x001B222A);
    }
  }
  else
  {
  for(py = y; py < y + UI_EYE_Q_H; py++)
    for(px = x; px < x + UI_EYE_Q_W; px++)
    {
      uint16 *c = &displaybuffertmp[py * 800 + px];

      *c = (uint16)((*c >> 4) & EV_Q_DIM_MASK);
    }

  display_set_fg_color(EV_Q_PANEL_EDGE);
  display_draw_rect(x, y, UI_EYE_Q_W, UI_EYE_Q_H);
  }
}

//fw 0.4.19: page 2, "Install check": the line levels, the common mode, the recessive bit width's detail, the event log's summary and the hints
//with their source tags; information only, grey text, amber for what is outside a range or logged
static void ev_draw_q_overlay2(const eye_quality *q, const eye_refl *rf)
{
  char     t[96], mk[16], hl[EYE_HINT_MAX][96];
  uint32_t x = UI_EYE_Q_X, y = UI_EYE_Q_Y, tx = x + 10, ly;
  int      k, n;

  ev_draw_q_panel();
  ly = y + 6;
  ui_eye_q2_title(q, t);
  ev_text(tx, ly, WHITE_COLOR, t);
  ev_draw_q_tag(2);
  ly += UI_EYE_Q_TITLE_H;

  for(k = 1; k >= 0; k--)
  {
    int tone = ui_eye_q2_line(q, k, t, mk);

    ev_text(tx, ly, 0x00C0C0C0, t);

    if(mk[0])
      ev_text(tx + ui_text_width(&font_2, t), ly, ev_q_color((uint8_t)((tone == EYE_Q_WARN) ? EYE_Q_WARN : EYE_Q_GOOD)), mk);

    ly += UI_EYE_Q_LINE;
  }

  ui_eye_q2_cm(q, t);
  ev_text(tx, ly, 0x00C0C0C0, t);
  ly += UI_EYE_Q_LINE;

  ui_eye_q2_iso(t);
  ev_text(tx, ly, EV_Q_NONE, t);
  ly += UI_EYE_Q_LINE;

  ui_eye_q2_accuracy(t);
  ev_text(tx, ly, EV_Q_NONE, t);
  ly += UI_EYE_Q_LINE + 2;

  k = ui_eye_q2_recw(q, t);
  ev_text(tx, ly, (k == EYE_Q_WARN) ? EV_Q_WARN : 0x00C0C0C0, t);
  ly += UI_EYE_Q_LINE;

  k = ui_eye_q2_events(q, 0, t);
  ev_text(tx, ly, (k == EYE_Q_WARN) ? EV_Q_WARN : 0x00C0C0C0, t);
  ly += UI_EYE_Q_LINE;

  ui_eye_q2_events(q, 1, t);
  if(t[0])
    ev_text(tx, ly, EV_Q_NONE, t);
  ly += UI_EYE_Q_LINE + 2;

  ui_eye_q2_hint_head(q, t);
  ev_text(tx, ly, WHITE_COLOR, t);
  ly += UI_EYE_Q_LINE;

  n = ui_eye_q2_hints(q, rf, hl);
  for(k = 0; k < n; k++)
  {
    ev_text(tx + 6, ly, EV_Q_WARN, hl[k]);
    ly += UI_EYE_Q_LINE;
  }
}

static void ev_draw_q_overlay(const eye_quality *q, const eye_refl *rf)
{
  static const char *const gw[4] = { "", "GOOD", "WARN", "BAD" };
  char     t[96];
  uint32_t x = UI_EYE_Q_X, y = UI_EYE_Q_Y, tx = x + 10, ly;
  int      m, k;

  ev_draw_q_panel();

  ly = y + 6;
  ev_text(tx, ly, ev_q_color((uint8_t)ui_eye_q_title(q, t)), t);
  ev_draw_q_tag(1);                                //fw 0.4.19: the page number in the header
  ly += UI_EYE_Q_TITLE_H;

  for(m = 0; m < EYE_QM_N; m++)
  {
    ui_eye_qrow r;

    ui_eye_q_row(m, q, &r);

    if(r.deciding)
      ev_text(x + 4, ly, ev_q_color(r.tone), ">");

    ev_text(tx + 6, ly, WHITE_COLOR, r.name);
    ev_text(x + UI_EYE_Q_VAL_X, ly, ev_q_color(r.tone), r.value);
    ev_q_bar(x + UI_EYE_Q_BAR_X, ly + 3, &r);

    if(r.tone != EYE_Q_NONE)
      ev_text(x + UI_EYE_Q_WORD_X, ly, ev_q_color(r.tone), gw[r.tone & 3]);

    ev_text(tx + 6, ly + UI_EYE_Q_LINE - 2, ui_skin_on ? SK_LABEL : 0x00909090, r.crit);
    ly += UI_EYE_Q_ROW_H;                         //fw 0.4.17: 30 px a metric (was 32) so the recessive bit width line fits the panel
  }

  ev_text(tx, ly, ev_q_color((uint8_t)ui_eye_q_levels(q, t)), t);
  ly += UI_EYE_Q_LINE;

  k = ui_eye_q_range(q, t);
  if(t[0])
  {
    ev_text(tx, ly, ev_q_color((uint8_t)k), t);
    ly += UI_EYE_Q_LINE;
  }

  ev_text(tx, ly, WHITE_COLOR, (ui_eye_q_count(q, t), t));
  ly += UI_EYE_Q_LINE;

  k = ui_eye_q_excluded(q, t);                    //fw 0.4.14
  ev_text(tx, ly, (k == EYE_Q_WARN) ? EV_Q_WARN : 0x00C0C0C0, t);
  ly += UI_EYE_Q_LINE;

  //fw 0.4.17: the ISO 11898-2 recessive bit width, information only: grey text, only the small OK / OUT marker has a colour
  {
    char mk[16];

    k = ui_eye_q_recw(q, t, mk);
    ev_text(tx, ly, 0x00C0C0C0, t);

    if(mk[0])
      ev_text(tx + ui_text_width(&font_2, t), ly, ev_q_color((uint8_t)k), mk);

    ly += UI_EYE_Q_LINE + 2;
  }

  for(k = 0; k < 2; k++)
  {
    int tone = ui_eye_q_refl(rf, k, t);

    //Reference only, not a grade: a step in light blue, a clean edge and no data in grey (never the grade colours)
    ev_text(tx, ly, (tone == EYE_Q_WARN) ? EV_Q_REFL : (tone == EYE_Q_GOOD) ? 0x00C0C0C0 : EV_Q_NONE, t);
    ly += UI_EYE_Q_LINE;
  }

  ui_eye_q_refl_note(rf, t);
  if(t[0])
    ev_text(tx, ly, EV_Q_NONE, t);
}

//----------------------------------------------------------------------------------------------------------------------------------
// canfd-ui: the button row (ui_eye.h), in the full-screen pages' blue (ui_settings_ui.c); a button with no action now (Done)
// is drawn with grey text

#define EV_BTN_FILL     0x000F2447
#define EV_BTN_EDGE     0x001F3A66
#define EV_BTN_PRESSED  0x00CCCCCC
#define EV_BTN_ON       0x00205A3A      //fw 0.4.13: the Quality button while the overlay shows

#define EV_TRAY_FACE 0x00262D36      //the button tray's face, under the buttons' shadow

static void ev_button(int b, int pressed)
{
  //The cached frames (raised, on, pressed) of the skin levels 1 and 2: one set of 3 x 7.4 KB, rebuilt when the level changes (ui_skin_epoch)
  static uint16        st[3][UI_EYE_BTN_W * UI_EYE_BTN_H];
  static ui_skin_cache ca[3];
  const char *label = ui_eye_btn_label(b, ev.state);
  uint32      x = UI_EYE_BTN_X(b), y = UI_EYE_BTN_Y;
  int         inert = (b != UI_EYE_B_SETUP) && (b != UI_EYE_B_QUALITY) && (ui_eye_btn_action(b, ev.state) == EYE_A_STATUS);
  int         on = (b == UI_EYE_B_QUALITY) && ev.q_overlay;

  if(ui_skin_on == 2)
  {
    //Neumorphic (v5): slate raised keys like the top and right bars: a 16 x 12 icon over the label, the Quality key latched in (inset, green
    //LED lit) while the overlay shows, a pressed key inset with the orange label. Redrawn every pass inside the copy rectangle: three
    //cached frames (raised, on, pressed), copied, then icon, LED and label (about 200 icon pixels as line runs, the label)
    static const uint16  ic_pause[12]   = { 0x0000, 0x0E70, 0x0E70, 0x0E70, 0x0E70, 0x0E70, 0x0E70, 0x0E70, 0x0E70, 0x0E70, 0x0E70, 0x0000 };
    static const uint16  ic_play[12]    = { 0x0000, 0x0800, 0x0E00, 0x0F80, 0x0FE0, 0x0FF8, 0x0FF8, 0x0FE0, 0x0F80, 0x0E00, 0x0800, 0x0000 };
    static const uint16  ic_reset[12]   = { 0x0000, 0x03E4, 0x0C1C, 0x101E, 0x203E, 0x2000, 0x2000, 0x2020, 0x1040, 0x0DC0, 0x0380, 0x0000 };
    static const uint16  ic_quality[12] = { 0x0000, 0x0006, 0x0006, 0x0006, 0x0066, 0x0066, 0x0666, 0x0666, 0x6666, 0x6666, 0xFFFF, 0x0000 };
    static const uint16  ic_setup[12]   = { 0x0000, 0x1C00, 0x1C00, 0xFFFF, 0x1C00, 0x1C0E, 0x000E, 0xFFFF, 0x000E, 0x000E, 0x0000, 0x0000 };
    static const uint16  ic_exit[12]    = { 0x0000, 0x381C, 0x1C38, 0x0E70, 0x07E0, 0x03C0, 0x07E0, 0x0E70, 0x1C38, 0x381C, 0x0000, 0x0000 };
    int                  k = pressed ? 2 : on ? 1 : 0;
    const uint16        *ic;
    uint32               tone, tc;

    ui_skin_cache_raised(&ca[0], st[0], UI_EYE_BTN_W, UI_EYE_BTN_H, 9, 3, SK2_FACE_T, SK2_FACE_B, EV_TRAY_FACE, 0, 2);
    ui_skin_cache_raised(&ca[1], st[1], UI_EYE_BTN_W, UI_EYE_BTN_H, 9, 3, 0x0017291F, 0x001E3A2B, EV_TRAY_FACE, 1, 2);
    ui_skin_cache_raised(&ca[2], st[2], UI_EYE_BTN_W, UI_EYE_BTN_H, 9, 3, 0x0014181E, 0x00232A33, EV_TRAY_FACE, 1, 2);
    ui_skin_blit(&ca[k], x, y);

    switch(b)
    {
      case UI_EYE_B_RUN:     ic = (ev.state == EYE_ST_PAUSED) ? ic_play : ic_pause; tone = (ev.state == EYE_ST_PAUSED) ? SK2_RUN_TXT : 0x00FFB35A; break;
      case UI_EYE_B_RESET:   ic = ic_reset;   tone = 0x008FB8F0; break;
      case UI_EYE_B_QUALITY: ic = ic_quality; tone = SK_GREEN;   break;
      case UI_EYE_B_SETUP:   ic = ic_setup;   tone = 0x00C9A8FF; break;
      default:               ic = ic_exit;    tone = 0x00FF8F7A; break;
    }

    if(inert)
      tone = SK_DIM;

    tc = pressed ? ITEM_ACTIVE_COLOR : inert ? SK_DIM : on ? SK_GREEN : SK_TXT;
    ui_skin_icon(x + (UI_EYE_BTN_W - 16) / 2, y + 6, ic, pressed ? ITEM_ACTIVE_COLOR : tone);

    if(b == UI_EYE_B_QUALITY)
      ui_skin_dot(x + 14, y + 13, on ? SK_GREEN : 0x00454D59);

    display_set_fg_color(tc);
  }
  else if(ui_skin_on)
  {
    //Redrawn every pass inside the copy rectangle: three cached frames (raised, on, pressed = inset), copied, then the label
    int                  k1 = pressed ? 2 : on ? 1 : 0;

    ui_skin_cache_raised(&ca[0], st[0], UI_EYE_BTN_W, UI_EYE_BTN_H, 9, 3, SK_NAVY_T, SK_NAVY_B, EV_TRAY_FACE, 0, 1);
    ui_skin_cache_raised(&ca[1], st[1], UI_EYE_BTN_W, UI_EYE_BTN_H, 9, 3, 0x00349C62, 0x00175A38, EV_TRAY_FACE, 0, 1);
    ui_skin_cache_raised(&ca[2], st[2], UI_EYE_BTN_W, UI_EYE_BTN_H, 9, 3, 0x0014181E, 0x00232A33, EV_TRAY_FACE, 1, 1);
    ui_skin_blit(&ca[k1], x, y);
    display_set_fg_color(pressed ? ITEM_ACTIVE_COLOR : inert ? 0x00909090 : WHITE_COLOR);
  }
  else
  {
  display_set_fg_color(pressed ? EV_BTN_PRESSED : on ? EV_BTN_ON : EV_BTN_FILL);
  display_fill_rounded_rect(x, y, UI_EYE_BTN_W, UI_EYE_BTN_H, 4);
  display_set_fg_color(pressed ? EV_BTN_PRESSED : on ? EV_Q_GOOD : EV_BTN_EDGE);
  display_draw_rounded_rect(x, y, UI_EYE_BTN_W, UI_EYE_BTN_H, 4);
  display_set_fg_color(pressed ? BLACK_COLOR : inert ? 0x00909090 : WHITE_COLOR);
  }
  display_set_font(&font_3);
  display_text(x + (UI_EYE_BTN_W - ui_text_width(&font_3, label)) / 2, y + ((ui_skin_on == 2) ? 21 : (UI_EYE_BTN_H - 16) / 2), (int8 *)label);
}

static void ev_draw_buttons(void)
{
  int b;

  //Skin: the tray the five buttons stand on (two fills, 458 x 52: about 24k pixels twice; the shadow strip falls off the screen)
  if(ui_skin_on)
  {
    ui_skin_rrect(UI_EYE_BTN_X(0) - 8, UI_EYE_BTN_Y - 5, 8 + UI_EYE_BUTTONS * UI_EYE_BTN_W + (UI_EYE_BUTTONS - 1) * UI_EYE_BTN_GAP + 6, 60, 10, (ui_skin_on == 2) ? 0x00454E5B : SK_HI, (ui_skin_on == 2) ? 0x00454E5B : SK_HI);
    ui_skin_rrect(UI_EYE_BTN_X(0) - 7, UI_EYE_BTN_Y - 4, 6 + UI_EYE_BUTTONS * UI_EYE_BTN_W + (UI_EYE_BUTTONS - 1) * UI_EYE_BTN_GAP + 6, 60, 10, (ui_skin_on == 2) ? 0x002F3640 : 0x00313A45, EV_TRAY_FACE);
  }

  for(b = 0; b < UI_EYE_BUTTONS; b++)
    ev_button(b, 0);
}

int eye_view_display(void)
{
  eye_result r;
  uint32     y;

  if(!eye_view_active())
    return 0;

  //Roll mode ends the view (the data stays readable)
  if(scopesettings.long_mode)
  {
    eye_view_exit();
    return 0;
  }

  if(evs.fresh)
  {
    evs.fresh = 0;
    if(ev.state == EYE_ST_RUNNING)
      ev_fold();
  }

  ev_decay();
  eye_result_get(&ev, &r);

  display_set_screen_buffer(displaybuffertmp);

  for(y = 48; y < 480; y++)
    memset(&displaybuffertmp[y * 800 + 2], 0, 728 * 2);

  //canfd-render: Graded draws the grid and the guides first (the map leaves empty cells alone, so they stay under the
  //traffic); Classic paints every cell and draws the grid over it, as before
  if(ev.cfg.display & EYE_DISP_CLASSIC)
  {
    eye_render_classic(&ev, &displaybuffertmp[EV_Y0 * 800 + EV_X0], 800, ev_pal_classic);
    ev_draw_grid_classic();
  }
  else
  {
    ev_draw_grid();
    ev_draw_vscale();
    if(!(ev.cfg.display & EYE_DISP_NOGUIDES))
      ev_draw_guides(&r);
    eye_render(&ev, &displaybuffertmp[EV_Y0 * 800 + EV_X0], 800, ev_pal[ev.cfg.display & EYE_DISP_PAL]);
    ev_draw_legend(ev_pal[ev.cfg.display & EYE_DISP_PAL]);
  }
  ev_find_hits(&r);
  ev_draw_mask(&r);
  ev_paint_hits();
  if(!(ev.cfg.display & (EYE_DISP_NOGUIDES | EYE_DISP_CLASSIC)))
    ev_draw_derive();

  //The recommended sample point: a white tick across the threshold
  if(r.sp_lo_pm != EYE_PM_NONE)
  {
    uint32 x = ev_x_pm(r.sp_rec_pm), yt = ev_y(ev.cfg.threshold_mv);

    display_set_fg_color(WHITE_COLOR);
    display_draw_vert_line(x, (yt > EV_Y0 + 8) ? yt - 8 : EV_Y0, (yt + 8 < EV_Y0 + EV_PH) ? yt + 8 : EV_Y0 + EV_PH - 1);
  }

  ev_draw_text(&r);

  //fw 0.4.13: the quality badge, and the overlay when the button is on
  {
    eye_quality q;
    eye_refl    rf;

    eye_quality_get(&ev, &q, &rf);
    ev_draw_q_badge(&q);
    if(ev.q_overlay == 2)
      ev_draw_q_overlay2(&q, &rf);               //fw 0.4.19: page 2
    else if(ev.q_overlay)
      ev_draw_q_overlay(&q, &rf);
  }

  ev_draw_buttons();

  display_set_source_buffer(displaybuffertmp);
  display_set_screen_buffer((uint16 *)maindisplaybuffer);
  display_copy_rect_to_screen(2, 48, 728, 432);
  return 1;
}

//----------------------------------------------------------------------------------------------------------------------------------
// canfd-ui: a touch in the trace area while the eye shows. The buttons act on release with the finger still on them (as
// the fold-out rows); every other touch in the plot does nothing (the Scope's tap zoom and drags have nothing to act on
// here: time base and levels come from the ACQ and channel menus, the eye's own values from Setup)

int eye_view_touch(void)
{
  int    b;
  uint8  a;
  uint32 lx, ly;

  if(!eye_view_active())
    return 0;

  b = ui_eye_btn_at(xtouch, ytouch);
  a = (b >= 0) ? ui_eye_btn_action(b, ev.state) : EYE_A_STATUS;

  //fw 0.4.13: a tap on the open overlay closes it
  if((b < 0) && ev.q_overlay && ui_eye_q_inside(xtouch, ytouch))
  {
    tp_i2c_wait_for_touch_release();
    ev.q_overlay = 0;
    eye_view_display();
    return 1;
  }

  if((b < 0) || ((b != UI_EYE_B_SETUP) && (b != UI_EYE_B_QUALITY) && (a == EYE_A_STATUS)))
  {
    tp_i2c_wait_for_touch_release();
    return 1;
  }

  display_set_screen_buffer((uint16 *)maindisplaybuffer);
  ev_button(b, 1);

  lx = xtouch;
  ly = ytouch;
  while(havetouch)
  {
    lx = xtouch;
    ly = ytouch;
    tp_i2c_read_status();
  }

  ev_button(b, 0);

  if(ui_eye_btn_at(lx, ly) != b)
    return 1;

  if(b == UI_EYE_B_SETUP)
    eye_setup_run();
  else if(b == UI_EYE_B_QUALITY)
    ev.q_overlay = (uint8_t)((ev.q_overlay + 1) % 3);   //fw 0.4.13: the view's own state, not saved; fw 0.4.19: off -> page 1 -> page 2 -> off
  else
    pc_eye_ctrl(pc_glue_session(), a);     //canfd-render: a start goes through the auto setup

  //The new state at once (the label of the first button, the counters after Reset); the right bar follows the mode in
  //pc_glue_ui_service (pc_right_bar_follow) after Exit
  eye_view_display();
  return 1;
}
