//----------------------------------------------------------------------------------------------------------------------------------
// eye_core.c - CAN / CAN FD eye diagram and mask test engine (see eye_core.h, docs/plans/canfd-eye-design.md section 4).
// Pure C, host-tested (host_tests/test_eye.c); mcp/src/fnirsi1013d/canfd_eye.py mirrors every integer step.
//----------------------------------------------------------------------------------------------------------------------------------

#include "eye_core.h"

#include <stdlib.h>
#include <string.h>

//----------------------------------------------------------------------------------------------------------------------------------
// Integer helpers (b > 0)

int64_t eye_div_round(int64_t a, int64_t b)
{
  return (a >= 0) ? (a + b / 2) / b : -((-a + b / 2) / b);
}

int64_t eye_floor_div(int64_t a, int64_t b)
{
  return (a >= 0) ? a / b : -((-a + b - 1) / b);
}

uint64_t eye_isqrt64(uint64_t v)
{
  uint64_t r = 0, bit = 1ull << 62;

  while(bit > v)
    bit >>= 2;

  while(bit)
  {
    if(v >= r + bit)
    {
      v -= r + bit;
      r  = (r >> 1) + bit;
    }
    else
      r >>= 1;

    bit >>= 2;
  }

  return r;
}

uint32_t eye_bit_q16(uint32_t bps, uint32_t sample_ps)
{
  uint64_t den = (uint64_t)bps * sample_ps, q;

  if(!den)
    return 0;

  q = (1000000000000ull << 16) / den;

  return (q > 0x7FFFFFFFull) ? 0x7FFFFFFFu : (uint32_t)q;
}

//----------------------------------------------------------------------------------------------------------------------------------
// Configuration

void eye_cfg_defaults(eye_cfg *c, uint8_t probe)
{
  memset(c, 0, sizeof(*c));

  //[U] user-configurable defaults, source unverified (docs/plans/canfd-eye-design.md section 3)
  c->nominal_bps    = 500000;
  c->data_bps       = 2000000;
  c->phase          = EYE_PHASE_NOMINAL;
  c->probe          = (probe <= EYE_PROBE_CH2) ? probe : EYE_PROBE_DIFF;
  c->clock          = EYE_CLOCK_RECOVERED;
  c->sync_edge      = EYE_SYNC_BOTH;
  c->sp_nominal_pm  = 800;
  c->sp_data_pm     = 750;
  c->mask_shape     = EYE_MASK_HEX;
  c->persist        = EYE_PERSIST_INF;
  c->mask_hw_pm     = 150;
  c->mask_corner_pm = 50;
  c->mask_margin_pct = 0;
  c->limit_hi_mv    = EYE_LIMIT_HI_OFF;
  c->limit_lo_mv    = EYE_LIMIT_LO_OFF;
  c->criterion      = EYE_CRIT_HITS;
  c->sp_tol_ppm     = 1000;
  c->display        = EYE_DISP_NOGUIDES;      //ui-restyle v6 (owner): the decision guides (Dom / Th / Rec, mask label) are off by default; Setup > Guides turns them on

  if(c->probe == EYE_PROBE_DIFF)
  {
    c->threshold_mv  = 700;
    c->hysteresis_mv = 100;
    c->band_lo_mv    = 500;
    c->band_hi_mv    = 900;
    c->v_min_mv      = -1000;
    c->v_max_mv      = 3000;
  }
  else
  {
    //Single-ended from the differential values with a 2.5 V common mode: CANH = 2.5 V + Vdiff / 2, CANL = 2.5 V - Vdiff / 2
    int32_t sgn = (c->probe == EYE_PROBE_CH1) ? 1 : -1;

    c->threshold_mv  = (int16_t)(2500 + sgn * 350);
    c->hysteresis_mv = 50;
    c->band_lo_mv    = (int16_t)(2500 + ((sgn > 0) ? 250 : -450));
    c->band_hi_mv    = (int16_t)(2500 + ((sgn > 0) ? 450 : -250));
    c->v_min_mv      = (int16_t)((sgn > 0) ? 1500 : 500);
    c->v_max_mv      = (int16_t)((sgn > 0) ? 4500 : 3500);
  }

  eye_cfg_mask_defaults(c, 0);                    //fw 0.4.16: ISO Fixed
}

void eye_cfg_mask_defaults(eye_cfg *c, uint8_t rel)
{
  if(c->probe == EYE_PROBE_DIFF)
  {
    c->mask_vc_mv = rel ? 700 : EYE_ISO_VC_MV;
    c->mask_hh_mv = rel ? 300 : EYE_ISO_HH_MV;
  }
  else
  {
    //Single-ended from the differential values with a 2.5 V common mode: CANH = 2.5 V + Vdiff / 2, CANL = 2.5 V - Vdiff / 2
    int32_t sgn = (c->probe == EYE_PROBE_CH1) ? 1 : -1;

    c->mask_vc_mv = rel ? c->threshold_mv : (int16_t)(2500 + sgn * EYE_ISO_VC_MV / 2);
    c->mask_hh_mv = rel ? 150 : EYE_ISO_HH_MV / 2;
  }
}

uint16_t eye_cfg_sp_pm(const eye_cfg *c)
{
  return (c->phase == EYE_PHASE_DATA) ? c->sp_data_pm : c->sp_nominal_pm;
}

//canfd-render rate presets (eye_core.h). One row per data-rate class (the nominal rate when there is no data phase); the
//class of a rate: up to 1.5 Mb/s, 3, 4.5, 6.5, above. All values are engineering starting points [U], not from ISO 11898 /
//CiA 601: the measured window and recommended sample point (RESULT sp_lo / sp_hi / sp_rec) are the reference once there is
//a signal. At 200 MS/s one UI is 200 / 100 / 50 / 40 / 25 samples (1 / 2 / 4 / 5 / 8 Mb/s).
//  sp_data   the data-phase sample point, earlier as the UI shortens: the transceiver and bus delay is a fixed time, so it is
//            a larger part of a short UI
//  tol       the band share (ppm of a column's samples) a sample-point column may hold: the 30 MHz front end's rise time
//            (about 12 ns [U]) is 1 % of a 1 Mb/s UI but 10 % of an 8 Mb/s one, so more samples sit on the edges
//  hw, corner  the mask's half width and corner cut in per mille of the UI, narrower as the edge takes a larger part of it
//The nominal sample point is 80 % for every nominal rate (125 kb/s .. 1 Mb/s: the UI is long next to the delay).
typedef struct { uint16_t sp_data, tol, hw, corner; } preset_row;

static const preset_row preset_rows[5] =
{
  //  sp_data  tol   hw  corner
  {  800, 1000, 150, 50 },     //<= 1.5 Mb/s
  {  750, 1000, 150, 50 },     //2 Mb/s (the former fixed defaults)
  {  700, 1500, 130, 45 },     //4 Mb/s
  {  700, 2000, 120, 40 },     //5 Mb/s
  {  650, 3000, 100, 30 }      //8 Mb/s and above
};

void eye_preset_for(uint32_t nominal_bps, uint32_t data_bps, eye_preset *p)
{
  uint32_t r = data_bps ? data_bps : nominal_bps;
  const preset_row *w = &preset_rows[(r <= 1500000u) ? 0 : (r <= 3000000u) ? 1 : (r <= 4500000u) ? 2 : (r <= 6500000u) ? 3 : 4];

  p->sp_nominal_pm = 800;
  p->sp_data_pm    = data_bps ? w->sp_data : preset_rows[1].sp_data;   //no data phase: the value is not used, keep the default
  p->sp_tol_ppm    = w->tol;
  p->mask_hw_pm    = w->hw;
  p->mask_corner_pm = w->corner;
}

void eye_preset_apply(eye_cfg *c)
{
  eye_preset p;

  eye_preset_for(c->nominal_bps, c->data_bps, &p);
  c->sp_nominal_pm  = p.sp_nominal_pm;
  c->sp_data_pm     = p.sp_data_pm;
  c->sp_tol_ppm     = p.sp_tol_ppm;
  c->mask_hw_pm     = p.mask_hw_pm;
  c->mask_corner_pm = p.mask_corner_pm;
}

void eye_preset_follow(eye_cfg *c, uint32_t old_nominal, uint32_t old_data)
{
  eye_preset o, n;

  eye_preset_for(old_nominal, old_data, &o);
  eye_preset_for(c->nominal_bps, c->data_bps, &n);

  if(c->sp_nominal_pm  == o.sp_nominal_pm)  c->sp_nominal_pm  = n.sp_nominal_pm;
  if(c->sp_data_pm     == o.sp_data_pm)     c->sp_data_pm     = n.sp_data_pm;
  if(c->sp_tol_ppm     == o.sp_tol_ppm)     c->sp_tol_ppm     = n.sp_tol_ppm;
  if(c->mask_hw_pm     == o.mask_hw_pm)     c->mask_hw_pm     = n.mask_hw_pm;
  if(c->mask_corner_pm == o.mask_corner_pm) c->mask_corner_pm = n.mask_corner_pm;
}

uint8_t eye_preset_hand(const eye_cfg *c)
{
  eye_preset p;
  uint8_t    m = 0;

  eye_preset_for(c->nominal_bps, c->data_bps, &p);
  if(c->sp_nominal_pm  != p.sp_nominal_pm)  m |= EYE_PRE_SP_NOMINAL;
  if(c->sp_data_pm     != p.sp_data_pm)     m |= EYE_PRE_SP_DATA;
  if(c->sp_tol_ppm     != p.sp_tol_ppm)     m |= EYE_PRE_SP_TOL;
  if(c->mask_hw_pm     != p.mask_hw_pm)     m |= EYE_PRE_MASK_HW;
  if(c->mask_corner_pm != p.mask_corner_pm) m |= EYE_PRE_MASK_CORNER;
  return m;
}

//----------------------------------------------------------------------------------------------------------------------------------
// Settings persistence (eye_core.h, fw 0.4.8)

static const uint32_t persist_nom[EYE_PERSIST_NOM_N] = { 125000, 250000, 500000, 1000000, 2000000 };
static const uint32_t persist_dat[EYE_PERSIST_DAT_N] = { 0, 1000000, 2000000, 3000000, 4000000, 5000000, 6000000, 8000000, 10000000 };

static uint32_t persist_find(const uint32_t *t, uint32_t n, uint32_t v)
{
  uint32_t i;

  for(i = 0; i < n; i++)
    if(t[i] == v)
      return i;

  return n;
}

//The sample point as the word holds it: 63 for the preset's value, else 100 + 25 n pm (rounded, inside 0..34)
static uint32_t persist_sp_code(uint16_t sp, uint16_t preset)
{
  int32_t n;

  if(sp == preset)
    return EYE_PERSIST_SP_PRESET;

  n = ((int32_t)sp - 100 + 12) / 25;
  return (uint32_t)((n < 0) ? 0 : (n > 34) ? 34 : n);
}

void eye_persist_pack(const eye_cfg *c, uint16_t *w)
{
  uint32_t ni = persist_find(persist_nom, EYE_PERSIST_NOM_N, c->nominal_bps);
  uint32_t di = persist_find(persist_dat, EYE_PERSIST_DAT_N, c->data_bps);
  int      ok = (ni < EYE_PERSIST_NOM_N) && (di < EYE_PERSIST_DAT_N);
  uint32_t spn = EYE_PERSIST_SP_PRESET, spd = EYE_PERSIST_SP_PRESET;
  eye_preset p;

  if(ok)
  {
    eye_preset_for(c->nominal_bps, c->data_bps, &p);
    spn = persist_sp_code(c->sp_nominal_pm, p.sp_nominal_pm);
    spd = persist_sp_code(c->sp_data_pm, p.sp_data_pm);
  }
  else
  {
    ni = 7;                         //both rates come back as the defaults, with the phase
    di = 15;
  }

  w[0] = (uint16_t)(EYE_PERSIST_M0 | (ni << 9) | (di << 5) | ((ok && (c->phase == EYE_PHASE_DATA)) ? 0x10u : 0u) |
                    ((uint32_t)(c->probe & 3) << 2) | ((uint32_t)(c->clock & 1) << 1) | ((ok && c->rate_hand) ? 1u : 0u));
  w[1] = (uint16_t)(EYE_PERSIST_M1 | ((uint32_t)(c->display & EYE_DISP_ALL) << 5) |
                    ((c->flags & EYE_FLAG_PHASE_HAND) ? 0x10u : 0u) | ((c->flags & EYE_FLAG_STOP_ON_FAIL) ? 0x08u : 0u) |
                    ((c->flags & EYE_FLAG_AUTO_OFF) ? 0x04u : 0u) | (uint32_t)(c->persist & 3));
  w[2] = (uint16_t)(EYE_PERSIST_M2 | (spn << 6) | spd);
}

void eye_persist_restore(const uint16_t *w, eye_cfg *out)
{
  eye_cfg  t;
  uint32_t w0 = w[0], w1 = w[1], w2 = w[2];
  uint32_t probe = EYE_PROBE_DIFF;
  int      m0 = ((w0 & 0xF000) == EYE_PERSIST_M0), m1 = ((w1 & 0xF000) == EYE_PERSIST_M1), m2 = ((w2 & 0xF000) == EYE_PERSIST_M2);
  uint32_t spn = EYE_PERSIST_SP_PRESET, spd = EYE_PERSIST_SP_PRESET;
  eye_preset p;

  if(m0 && (((w0 >> 2) & 3) <= EYE_PROBE_CH2))
    probe = (w0 >> 2) & 3;

  eye_cfg_defaults(&t, (uint8_t)probe);

  if(m0)
  {
    uint32_t ni = (w0 >> 9) & 7, di = (w0 >> 5) & 15;

    if(((w0 >> 1) & 1) <= EYE_CLOCK_FIXED)
      t.clock = (uint8_t)((w0 >> 1) & 1);

    //Both rates or neither; the data rate at least the nominal one, the data phase only with a data phase
    if((ni < EYE_PERSIST_NOM_N) && (di < EYE_PERSIST_DAT_N) && ((persist_dat[di] == 0) || (persist_dat[di] >= persist_nom[ni])))
    {
      t.nominal_bps = persist_nom[ni];
      t.data_bps    = persist_dat[di];
      t.rate_hand   = (uint8_t)(w0 & 1);

      if((w0 & 0x10) && (t.data_bps > t.nominal_bps))
        t.phase = EYE_PHASE_DATA;
    }
  }

  //What follows the rates: the preset of those (the defaults above are the 500 kb/s / 2 Mb/s ones)
  eye_preset_apply(&t);

  if(m1)
  {
    uint8_t d = (uint8_t)((w1 >> 5) & EYE_DISP_ALL);

    if((d & EYE_DISP_PAL) < EYE_PAL_COUNT)
      t.display = d;

    t.persist = (uint8_t)(w1 & 3);
    t.flags   = (uint8_t)(((w1 & 0x10) ? EYE_FLAG_PHASE_HAND : 0) | ((w1 & 0x08) ? EYE_FLAG_STOP_ON_FAIL : 0) |
                          ((w1 & 0x04) ? EYE_FLAG_AUTO_OFF : 0));
  }

  if(m2)
  {
    spn = (w2 >> 6) & 63;
    spd = w2 & 63;
  }

  //The sample points: a code 0..34 is a value set by hand, 63 follows the preset, anything else is not ours
  eye_preset_for(t.nominal_bps, t.data_bps, &p);
  if(spn <= 34)
    t.sp_nominal_pm = (uint16_t)(100 + 25 * spn);
  if(spd <= 34)
    t.sp_data_pm = (uint16_t)(100 + 25 * spd);

  //A set that does not hold together (a hand sample point the mask no longer fits around): the preset's points; still no: defaults
  if(eye_cfg_check(&t) >= 0)
  {
    t.sp_nominal_pm = p.sp_nominal_pm;
    t.sp_data_pm    = p.sp_data_pm;
  }

  if(eye_cfg_check(&t) >= 0)
    eye_cfg_defaults(&t, EYE_PROBE_DIFF);

  *out = t;
}

uint32_t eye_preset_pretrigger(uint32_t nominal_bps)
{
  uint32_t ui, pre;

  if(nominal_bps < 10000)
    nominal_bps = 500000;

  ui  = (EYE_PRESET_SAMPLE_HZ + nominal_bps / 2) / nominal_bps;
  pre = (EYE_IDLE_BITS * ui + EYE_PRESET_PRE_MARGIN + 1) & ~1u;
  return (pre > EYE_PRESET_PRE_MAX) ? EYE_PRESET_PRE_MAX : pre;
}

void eye_code_lut(int16_t *lut, uint32_t uv_q8, int32_t zero_q8, uint8_t probe)
{
  static const uint16_t px2[7] = { 1, 2, 20, 40, 100, 200, 2000 };
  int64_t  m = (int64_t)uv_q8 * ((probe < 7) ? px2[probe] : 2);
  uint32_t c;

  for(c = 0; c < 256; c++)
  {
    int64_t v = eye_div_round(((int64_t)c * 256 - zero_q8) * m, 65536LL * 1000 * 2);

    lut[c] = (int16_t)((v > 32767) ? 32767 : (v < -32768) ? -32768 : v);
  }
}

int eye_cfg_merge(const eye_cfg *cur, uint32_t mask, uint32_t req_effects, const eye_cfg *req, eye_cfg *out,
                  uint32_t *effects)
{
  eye_cfg n = *cur;
  int     bad, rate_hand = 0, mode_sw = 0;

  if(mask & ~(uint32_t)EYE_M_ALL)
    return 0;
  if(req_effects)
    return 4;

  //canfd-render: flags bits outside the known ones stay an error (CRITERION carries bit 0, PERSIST bit 1)
  if((mask & (EYE_M_CRITERION | EYE_M_PERSIST)) && (req->flags & ~EYE_FLAGS_ALL))
    return 53;

  if(mask & EYE_M_DEFAULTS)
  {
    eye_cfg_defaults(&n, (mask & EYE_M_PROBE) ? req->probe : cur->probe);
    n.nominal_bps = cur->nominal_bps;                        //canfd-render: the rates in force stay, everything that depends
    n.data_bps    = cur->data_bps;                           //on them goes to their preset (a RATES in this request follows)
    eye_preset_apply(&n);
    n.auto_status = cur->auto_status;                        //the status is the engine's, not a setting
  }
  if(mask & EYE_M_RATES)
  {
    //canfd-render P3: a data rate that differs from the one in force is set by hand: Auto setup only checks it from now on
    //(until the defaults); the same value sent again (a nominal-rate change carries both) is not
    uint32_t old_nom = n.nominal_bps, old_data = n.data_bps;

    rate_hand     = req->data_bps != n.data_bps;
    n.nominal_bps = req->nominal_bps;
    n.data_bps    = req->data_bps;
    eye_preset_follow(&n, old_nom, old_data);               //the settings still at the old rates' preset move to the new one

    if(rate_hand)
      n.rate_hand = 1;
  }
  if(mask & EYE_M_PHASE)
  {
    //fw 0.4.7: a phase chosen on its own is by hand (Auto setup keeps it); one that comes with a rate change (the setup
    //page's rate row leaves no data phase) is a consequence, not a choice
    if((req->phase != n.phase) && !(mask & EYE_M_RATES))
      n.flags |= EYE_FLAG_PHASE_HAND;

    n.phase = req->phase;
  }
  if(mask & EYE_M_PROBE)
    n.probe = req->probe;
  if(mask & EYE_M_CLOCK)
  {
    n.clock     = req->clock;
    n.sync_edge = req->sync_edge;
  }
  if(mask & EYE_M_LEVELS)
  {
    n.threshold_mv  = req->threshold_mv;
    n.hysteresis_mv = req->hysteresis_mv;
    n.band_lo_mv    = req->band_lo_mv;
    n.band_hi_mv    = req->band_hi_mv;
  }
  if(mask & EYE_M_RANGE)
  {
    //fw 0.4.11: a range moved away from the probe's defaults is set by hand (Auto setup keeps it); back at the defaults hands
    //it to Auto setup again; an unchanged value leaves the mark as it is
    if((req->v_min_mv != n.v_min_mv) || (req->v_max_mv != n.v_max_mv))
    {
      eye_cfg d;

      eye_cfg_defaults(&d, n.probe);
      n.flags = (uint8_t)((req->v_min_mv == d.v_min_mv) && (req->v_max_mv == d.v_max_mv) ?
                          (n.flags & ~EYE_FLAG_RANGE_HAND) : (n.flags | EYE_FLAG_RANGE_HAND));
    }

    n.v_min_mv = req->v_min_mv;
    n.v_max_mv = req->v_max_mv;
  }
  if(mask & EYE_M_SAMPLE_POINT)
  {
    n.sp_nominal_pm = req->sp_nominal_pm;
    n.sp_data_pm    = req->sp_data_pm;
  }
  //fw 0.4.16: the mask mode (flags bit 5 under PERSIST). A change puts the mask centre / half height at the new mode's values and
  //ends "by hand"; a MASK in the same request that still carries the old values (a client that sends the mask it read) is ignored
  //for them, one that carries other values wins
  if((mask & EYE_M_PERSIST) && ((req->flags ^ n.flags) & EYE_FLAG_MASK_REL))
  {
    mode_sw = 1;
    n.flags = (uint8_t)((n.flags & ~EYE_FLAG_MASK_REL) | (req->flags & EYE_FLAG_MASK_REL));
    n.flags &= (uint8_t)~EYE_FLAG_MASK_HAND;
    eye_cfg_mask_defaults(&n, (n.flags & EYE_FLAG_MASK_REL) ? 1 : 0);
  }
  if(mask & EYE_M_MASK)
  {
    int keep = mode_sw && (req->mask_vc_mv == cur->mask_vc_mv) && (req->mask_hh_mv == cur->mask_hh_mv);

    //fw 0.4.7: a centre or half height moved away from the mode's defaults is set by hand (Auto-Track: Auto setup keeps the mask; ISO
    //Fixed: shown "(hand)"); back at the defaults ends it. Unchanged values leave the mark as it is
    if(!keep && ((req->mask_vc_mv != n.mask_vc_mv) || (req->mask_hh_mv != n.mask_hh_mv)))
    {
      eye_cfg d;

      eye_cfg_defaults(&d, n.probe);
      eye_cfg_mask_defaults(&d, (n.flags & EYE_FLAG_MASK_REL) ? 1 : 0);
      n.flags = (uint8_t)((req->mask_vc_mv == d.mask_vc_mv) && (req->mask_hh_mv == d.mask_hh_mv) ?
                          (n.flags & ~EYE_FLAG_MASK_HAND) : (n.flags | EYE_FLAG_MASK_HAND));
    }

    n.mask_shape      = req->mask_shape;
    n.mask_hw_pm      = req->mask_hw_pm;
    n.mask_corner_pm  = req->mask_corner_pm;
    if(!keep)
    {
      n.mask_vc_mv    = req->mask_vc_mv;
      n.mask_hh_mv    = req->mask_hh_mv;
    }
    n.mask_margin_pct = req->mask_margin_pct;
  }
  if(mask & EYE_M_LIMITS)
  {
    n.limit_hi_mv = req->limit_hi_mv;
    n.limit_lo_mv = req->limit_lo_mv;
  }
  if(mask & EYE_M_PERSIST)
  {
    n.persist = req->persist;
    n.display = req->display;                                //canfd-render: the display style goes with it
    n.flags   = (uint8_t)((n.flags & ~EYE_FLAG_AUTO_OFF) | (req->flags & EYE_FLAG_AUTO_OFF));   //and Auto setup (the mask mode: above)
  }
  if(mask & EYE_M_CRITERION)
  {
    n.criterion      = req->criterion;
    n.flags          = (uint8_t)((n.flags & ~EYE_FLAG_STOP_ON_FAIL) | (req->flags & EYE_FLAG_STOP_ON_FAIL));
    n.fail_limit     = req->fail_limit;
    n.test_waveforms = req->test_waveforms;
  }
  if(mask & EYE_M_SP_TOL)
    n.sp_tol_ppm = req->sp_tol_ppm;

  //canfd-render P3: a data rate set by hand while the rate is measured (MEASURING with LEVELS) ends that, and a failure to
  //read it is moot. The defaults (below) end everything
  if(rate_hand)
  {
    if((n.auto_status & (EYE_AUTO_MEASURING | EYE_AUTO_LEVELS)) == (EYE_AUTO_MEASURING | EYE_AUTO_LEVELS))
      n.auto_status = (uint8_t)((n.auto_status | EYE_AUTO_CANCELLED) & ~EYE_AUTO_MEASURING);

    n.auto_status &= (uint8_t)~EYE_AUTO_RATE_FAIL;
  }

  //canfd-render auto setup: levels, range, probe or defaults set by hand win: measuring ends, and measured levels are
  //no longer what the configuration shows
  if(mask & EYE_M_DEFAULTS)
    n.auto_status &= (uint8_t)~EYE_AUTO_RATE_FAIL;

  if(mask & (EYE_M_LEVELS | EYE_M_RANGE | EYE_M_PROBE | EYE_M_DEFAULTS))
  {
    if(n.auto_status & EYE_AUTO_MEASURING)
      n.auto_status |= EYE_AUTO_CANCELLED;

    n.auto_status &= (uint8_t)~(EYE_AUTO_MEASURING | EYE_AUTO_NO_SIGNAL | EYE_AUTO_LEVELS | EYE_AUTO_MASK_WARN);
  }

  bad = eye_cfg_check(&n);
  if(bad >= 0)
    return bad;

  *out     = n;
  *effects = 0;
  if(mask & EYE_M_CLEARS_MAP)
    *effects |= EYE_E_MAP_CLEARED;
  if(EYE_FOLD_LINES(n.display) != EYE_FOLD_LINES(cur->display))
    *effects |= EYE_E_MAP_CLEARED;                           //canfd-render: dots and lines do not mix in one map
  if(mode_sw)
    *effects |= EYE_E_MAP_CLEARED | EYE_E_COUNTS_CLEARED;    //fw 0.4.16: another mask: the old verdict and margin are not its
  if(mask & EYE_M_CLEARS_COUNTS)
    *effects |= EYE_E_COUNTS_CLEARED;
  return -1;
}

int eye_cfg_check(const eye_cfg *c)
{
  int32_t w;

  if((c->nominal_bps < 10000) || (c->nominal_bps > 2000000))
    return 8;

  if(c->data_bps && ((c->data_bps < c->nominal_bps) || (c->data_bps > 10000000)))
    return 12;

  if((c->phase > EYE_PHASE_DATA) || ((c->phase == EYE_PHASE_DATA) && (c->data_bps <= c->nominal_bps)))
    return 16;

  if(c->probe > EYE_PROBE_CH2)
    return 17;

  if(c->clock > EYE_CLOCK_FIXED)
    return 18;

  if(c->sync_edge > EYE_SYNC_FALLING)
    return 19;

  if(c->hysteresis_mv > 2000)
    return 22;

  if(c->band_hi_mv <= c->band_lo_mv)
    return 26;

  if((int32_t)c->v_max_mv - (int32_t)c->v_min_mv < 200)
    return 30;

  if((c->sp_nominal_pm < 100) || (c->sp_nominal_pm > 950))
    return 32;

  if((c->sp_data_pm < 100) || (c->sp_data_pm > 950))
    return 34;

  if(c->mask_shape > EYE_MASK_HEX)
    return 36;

  if(c->persist > 3)
    return 37;

  if((c->mask_hw_pm < 10) || (c->mask_hw_pm > 450))
    return 38;

  if(c->mask_corner_pm > c->mask_hw_pm)
    return 40;

  if((c->mask_hh_mv < 10) || (c->mask_hh_mv > 5000))
    return 44;

  if((c->mask_margin_pct < -50) || (c->mask_margin_pct > 100))
    return 46;

  //The mask (with its margin) must stay inside the UI at the sample point of the phase shown
  w = (int32_t)c->mask_hw_pm * (100 + c->mask_margin_pct) / 100;
  if((c->mask_shape != EYE_MASK_OFF) && (((int32_t)eye_cfg_sp_pm(c) - w < 0) || ((int32_t)eye_cfg_sp_pm(c) + w > 1000)))
    return 38;

  if(c->limit_hi_mv <= c->limit_lo_mv)
    return 48;

  if(c->criterion > EYE_CRIT_WAVEFORMS)
    return 52;

  if(c->flags & ~EYE_FLAGS_ALL)
    return 53;

  if(c->sp_tol_ppm > 50000u)
    return 60;

  if((c->display & ~EYE_DISP_ALL) || ((c->display & EYE_DISP_PAL) >= EYE_PAL_COUNT))
    return 62;

  return -1;
}

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }
static uint32_t get16(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8); }
static uint32_t get32(const uint8_t *p) { return get16(p) | (get16(p + 2) << 16); }

void eye_cfg_pack(const eye_cfg *c, uint8_t *p)
{
  memset(p + 8, 0, EYE_CFG_LEN - 8);
  put32(p + 8, c->nominal_bps);
  put32(p + 12, c->data_bps);
  p[16] = c->phase;
  p[17] = c->probe;
  p[18] = c->clock;
  p[19] = c->sync_edge;
  put16(p + 20, (uint16_t)c->threshold_mv);
  put16(p + 22, c->hysteresis_mv);
  put16(p + 24, (uint16_t)c->band_lo_mv);
  put16(p + 26, (uint16_t)c->band_hi_mv);
  put16(p + 28, (uint16_t)c->v_min_mv);
  put16(p + 30, (uint16_t)c->v_max_mv);
  put16(p + 32, c->sp_nominal_pm);
  put16(p + 34, c->sp_data_pm);
  p[36] = c->mask_shape;
  p[37] = c->persist;
  put16(p + 38, c->mask_hw_pm);
  put16(p + 40, c->mask_corner_pm);
  put16(p + 42, (uint16_t)c->mask_vc_mv);
  put16(p + 44, c->mask_hh_mv);
  put16(p + 46, (uint16_t)c->mask_margin_pct);
  put16(p + 48, (uint16_t)c->limit_hi_mv);
  put16(p + 50, (uint16_t)c->limit_lo_mv);
  p[52] = c->criterion;
  p[53] = c->flags;
  put16(p + 54, c->fail_limit);
  put32(p + 56, c->test_waveforms);
  put16(p + 60, c->sp_tol_ppm);
  p[62] = c->display;
  p[63] = c->auto_status;
}

void eye_cfg_unpack(eye_cfg *c, const uint8_t *p)
{
  c->nominal_bps     = get32(p + 8);
  c->data_bps        = get32(p + 12);
  c->phase           = p[16];
  c->probe           = p[17];
  c->clock           = p[18];
  c->sync_edge       = p[19];
  c->threshold_mv    = (int16_t)get16(p + 20);
  c->hysteresis_mv   = (uint16_t)get16(p + 22);
  c->band_lo_mv      = (int16_t)get16(p + 24);
  c->band_hi_mv      = (int16_t)get16(p + 26);
  c->v_min_mv        = (int16_t)get16(p + 28);
  c->v_max_mv        = (int16_t)get16(p + 30);
  c->sp_nominal_pm   = (uint16_t)get16(p + 32);
  c->sp_data_pm      = (uint16_t)get16(p + 34);
  c->mask_shape      = p[36];
  c->persist         = p[37];
  c->mask_hw_pm      = (uint16_t)get16(p + 38);
  c->mask_corner_pm  = (uint16_t)get16(p + 40);
  c->mask_vc_mv      = (int16_t)get16(p + 42);
  c->mask_hh_mv      = (uint16_t)get16(p + 44);
  c->mask_margin_pct = (int16_t)get16(p + 46);
  c->limit_hi_mv     = (int16_t)get16(p + 48);
  c->limit_lo_mv     = (int16_t)get16(p + 50);
  c->criterion       = p[52];
  c->flags           = p[53];
  c->fail_limit      = (uint16_t)get16(p + 54);
  c->test_waveforms  = get32(p + 56);
  c->sp_tol_ppm      = (uint16_t)get16(p + 60);
  c->display         = p[62];
  c->auto_status     = 0;                                    //byte 63 is read only
  c->rate_hand       = 0;                                    //not on the wire
}

//----------------------------------------------------------------------------------------------------------------------------------
// State

void eye_init(eye_state *s, uint16_t *map, int16_t *work, eye_edge *edges, eye_col *cols)
{
  memset(s, 0, sizeof(*s));
  s->map   = map;
  s->work  = work;
  s->edges = edges;
  s->cols  = cols;
  eye_cfg_defaults(&s->cfg, EYE_PROBE_DIFF);
  s->ack_filter = 1;                              //fw 0.4.14: on by default, not saved
  s->rec_guard  = EYE_REC_GUARD;                  //fw 0.4.15: always on (a host test sets it to 0 to see what it takes out)
  eye_clear_map(s);
  eye_clear_counts(s);
}

static void auto_mask(eye_cfg *n, int32_t lo_mv, int32_t hi_mv);
static int  mask_misfit(const eye_cfg *n, int32_t lo_mv, int32_t hi_mv);

void eye_set_cfg(eye_state *s, const eye_cfg *c)
{
  uint8_t mode_changed = (uint8_t)((s->cfg.flags ^ c->flags) & EYE_FLAG_MASK_REL);

  s->cfg = *c;

  //fw 0.4.13: the bus levels Auto setup measured stay valid for their probe, until Auto setup measures again (a start with it
  //on: MEASURING without LEVELS) or is off
  if((c->probe != s->lvl_probe) || (c->flags & EYE_FLAG_AUTO_OFF) ||
     ((c->auto_status & (EYE_AUTO_MEASURING | EYE_AUTO_LEVELS)) == EYE_AUTO_MEASURING))
    s->lvl_ok = 0;

  if(!(c->auto_status & EYE_AUTO_RATE_FAIL))
    s->rate_why = EYE_RATE_WHY_NONE;

  //fw 0.4.16: another mask mode with the bus levels known: Auto-Track puts the mask on them at once (as a start would), and the
  //"mask does not fit" warning is judged again for the mask in force
  if(mode_changed && s->lvl_ok && (s->lvl_probe == c->probe) && (c->auto_status & EYE_AUTO_LEVELS))
  {
    if((c->flags & EYE_FLAG_MASK_REL) && !(c->flags & EYE_FLAG_MASK_HAND))
      auto_mask(&s->cfg, s->lvl_lo, s->lvl_hi);

    if(mask_misfit(&s->cfg, s->lvl_lo, s->lvl_hi))
      s->cfg.auto_status |= EYE_AUTO_MASK_WARN;
    else
      s->cfg.auto_status &= (uint8_t)~EYE_AUTO_MASK_WARN;
  }
}

void eye_clear_map(eye_state *s)
{
  memset(s->map, 0, EYE_MEM_MAP);
  s->map_max = 0;
}

static void ln_init(eye_ln *a)
{
  memset(a, 0, sizeof(*a));
  a->hmin = a->lmin = a->smin = 0x7FFFFFFF;
  a->hmax = a->lmax = a->smax = -0x7FFFFFFF - 1;
}

void eye_clear_counts(eye_state *s)
{
  uint32_t i;

  for(i = 0; i < EYE_UI_COLS; i++)
  {
    s->cols[i].min_hi = 32767;
    s->cols[i].max_lo = -32768;
    s->cols[i].band   = 0;
    s->cols[i].total  = 0;
  }

  s->verdict    = EYE_V_NONE;
  s->warn       = 0;
  s->captures   = s->wfm_tested = s->wfm_failed = s->uis_tested = s->uis_failed = 0;
  s->mask_hits  = s->limit_hits = 0;
  s->samples    = 0;
  s->noedge_run = 0;
  s->edges_used = s->runs = 0;
  s->tie_sum    = 0;
  s->tie_sq     = 0;
  s->tie_min    = 0x7FFFFFFF;
  s->tie_max    = -0x7FFFFFFF - 1;
  s->tie_n      = 0;
  s->ppm_sum    = 0;
  s->ppm_n      = 0;
  s->auto_caps  = 0;
  s->rate_caps  = 0;
  memset(&s->rate, 0, sizeof(s->rate));
  memset(&s->watch, 0, sizeof(s->watch));
  s->watch_caps = 0;
  s->watch_miss = 0;
  s->watch_cool = 0;
  s->lvw_n      = 0;
  s->lvw_cool   = 0;
  s->lvw_lo     = s->lvw_hi = 0;
  s->ack_edges  = s->ack_hits = 0;                //fw 0.4.14 (the filter's on / off stays)
  s->q_hold[0]  = s->q_hold[1] = 0;
  s->q_scale_pm = EYE_Q_SCALE_MAX;                //fw 0.4.13: signal quality starts again (criteria, overlay and levels stay)
  s->q_hw_q16   = 0x7FFFFFFF;                     //fw 0.4.16: the reference margins too
  s->q_hh_mv    = 0x7FFFFFFF;
  memset(s->q_hist, 0, sizeof(s->q_hist));
  s->q_hist_n   = 0;
  s->rw_n       = 0;                              //fw 0.4.17: the recessive bit width starts again
  s->rw_min     = 0xFFFFFFFFu;
  s->rw_max     = 0;
  s->rw_sum     = 0;
  s->rw_nr      = 0;                              //fw 0.4.19: single recessive bits that did not reach recessive
  //fw 0.4.19: the no-signal gate, the line statistics and the event log start again (the worst record stays in its buffer, wr_valid = 0)
  s->ns_run = s->ns_closed = s->ns_seen = s->ns_edge = 0;
  ln_init(&s->ln[0]);
  ln_init(&s->ln[1]);
  s->ln_swap    = 0;
  memset(s->ln_cap_n, 0, sizeof(s->ln_cap_n));
  memset(s->ln_cap_sh, 0, sizeof(s->ln_cap_sh));
  memset(s->ln_cap_sl, 0, sizeof(s->ln_cap_sl));
  memset(s->ln_cap_ss, 0, sizeof(s->ln_cap_ss));
  s->ev_t0_set  = 0;
  s->ev_t0      = 0;
  s->ev_total = s->ev_first_ms = s->ev_last_ms = s->ev_now_ms = 0;
  s->ev_count   = 0;
  memset(s->ev_ring, 0, sizeof(s->ev_ring));
  s->wr_valid   = 0;
  s->wr_n       = 0;
  s->wr_hits = s->wr_capture = s->wr_ps = s->wr_t_ms = 0;
  memset(s->q_prev, 0, sizeof(s->q_prev));
  memset(&s->q, 0, sizeof(s->q));
  s->q.decider  = 0xFF;
  s->refl_sw    = 0;
  s->refl_n[0]  = s->refl_n[1] = 0;
  memset(s->refl_h, 0, sizeof(s->refl_h));
  s->seq++;

  if(s->state == EYE_ST_DONE)
    s->state = EYE_ST_RUNNING;
}

//----------------------------------------------------------------------------------------------------------------------------------
// Edges: hysteresis comparator; the edge time is the last threshold crossing before the comparator flips

uint32_t eye_edges(const int16_t *v, uint32_t n, int16_t thr, uint16_t hyst, eye_edge *e, uint32_t max, int *overflow)
{
  int32_t  hi = thr + hyst / 2, lo = thr - hyst / 2, cand = -1, st;
  uint32_t i, m = 0;

  *overflow = 0;

  if(!n)
    return 0;

  st = (v[0] > hi) ? 1 : (v[0] < lo) ? 0 : -1;

  for(i = 1; i < n; i++)
  {
    int32_t a = v[i - 1], b = v[i], ns;

    if((a >= thr) != (b >= thr))
    {
      int32_t num = thr - a, den = b - a;

      if(den < 0)
      {
        num = -num;
        den = -den;
      }

      cand = (int32_t)((i - 1) << 16) + (int32_t)(((uint32_t)num << 16) / (uint32_t)den);
    }

    if((st != 1) && (b > hi))
      ns = 1;
    else if((st != 0) && (b < lo))
      ns = 0;
    else
      continue;

    if((st >= 0) && (cand >= 0))
    {
      if(m == max)
      {
        *overflow = 1;
        break;
      }

      e[m].t   = cand;
      e[m].pol = (uint8_t)ns;
      e[m].cls = EYE_C_NEITHER;
      e[m].use = 0;
      e[m].k1  = 0;
      m++;
    }

    st = ns;
  }

  return m;
}

int eye_compatible(int32_t d, int32_t t, int32_t kmax)
{
  int64_t k, r;

  if((t <= 0) || (d <= 0))
    return 0;

  k = ((int64_t)d + t / 2) / t;

  if((k < 1) || (k > kmax))
    return 0;

  r = (int64_t)d - k * t;
  if(r < 0)
    r = -r;

  return r * EYE_TOL_DIV <= t;
}

uint8_t eye_classify(int32_t d, uint32_t tn, uint32_t td)
{
  int cn = eye_compatible(d, (int32_t)tn, EYE_KMAX_N), cd = td ? eye_compatible(d, (int32_t)td, EYE_KMAX_D) : 0;

  return (uint8_t)((cn ? EYE_C_N_ONLY : 0) | (cd ? EYE_C_D_ONLY : 0));
}

int eye_mask_inside(int32_t dx_q16, int32_t dy_mv, int32_t w_q16, int32_t c_q16, int32_t h_mv)
{
  int64_t ax = (dx_q16 < 0) ? -(int64_t)dx_q16 : dx_q16, ay = (dy_mv < 0) ? -(int64_t)dy_mv : dy_mv;

  if(ay > h_mv)
    return 0;

  return ax * h_mv <= (int64_t)(w_q16 - c_q16) * h_mv + (int64_t)c_q16 * (h_mv - ay);
}

//----------------------------------------------------------------------------------------------------------------------------------
// One capture

typedef struct
{
  int     on;
  int32_t sp, w, c, h, vc;
  int64_t rh, rw, cw;               //fw 0.4.16: 1000 x 2^24 / h, / w, and c / w in permille (the scale histogram's reciprocals)
} mask_geo;

static void mask_geo_get(const eye_cfg *c, mask_geo *g)
{
  int64_t m = 100 + c->mask_margin_pct;

  g->on = c->mask_shape != EYE_MASK_OFF;
  g->sp = (int32_t)eye_div_round((int64_t)eye_cfg_sp_pm(c) * 65536, 1000);
  g->w  = (int32_t)eye_div_round((int64_t)c->mask_hw_pm * m * 65536, 100000);
  g->c  = (c->mask_shape == EYE_MASK_HEX) ? (int32_t)eye_div_round((int64_t)c->mask_corner_pm * m * 65536, 100000) : 0;
  g->h  = (int32_t)eye_div_round((int64_t)c->mask_hh_mv * m, 100);
  g->vc = c->mask_vc_mv;

  if(g->h < 1)
    g->h = 1;

  if(g->c > g->w)
    g->c = g->w;

  g->rh = (1000ll << 24) / g->h;
  g->rw = (1000ll << 24) / ((g->w < 1) ? 1 : g->w);
  g->cw = ((int64_t)g->c * g->rw) >> 24;
}

typedef struct
{
  eye_state     *s;
  const eye_cfg *c;
  uint32_t       n, tn, td, tshow;
  uint8_t        shown;
  mask_geo       g;
  uint8_t        warn;
  uint32_t       folded;
  uint32_t       rw_ack_n;                  //fw 0.4.17: the edges the ACK filter dropped in this capture (record axis, Q16 samples)
  int32_t        rw_ack_t[EYE_RW_ACK_MAX];
  uint8_t        rw_ack_over;
} cap_ctx;

static void cell_add(eye_state *s, uint32_t row, uint32_t x)
{
  uint16_t *p = &s->map[row * EYE_W + x];

  if(*p != 0xFFFF)
  {
    (*p)++;

    if(*p > s->map_max)
      s->map_max = *p;
  }
}

//canfd-render: a line of cells from (x0, y0) to (x0 + dx, y0 + dy) without its first cell, each cell +1 (a sample's
//trace crosses it once: the digital phosphor's "vectors"). The major axis steps by one; the minor one is
//round_half_up(k |d_minor| / n) with the sign applied, by an exact Bresenham-type error term (no division). Cells
//outside the map are skipped.
static void seg_add(eye_state *s, int32_t x0, int32_t y0, int32_t dx, int32_t dy)
{
  int32_t ax = (dx < 0) ? -dx : dx, ay = (dy < 0) ? -dy : dy, sx = (dx < 0) ? -1 : 1, sy = (dy < 0) ? -1 : 1;
  int32_t n = (ax >= ay) ? ax : ay, a = (ax >= ay) ? ay : ax, e = n, q = 0, k;

  for(k = 1; k <= n; k++)
  {
    int32_t x, y;

    e += 2 * a;
    if(e >= 2 * n)
    {
      q++;
      e -= 2 * n;
    }

    if(ax >= ay)
    {
      x = x0 + sx * k;
      y = y0 + sy * q;
    }
    else
    {
      x = x0 + sx * q;
      y = y0 + sy * k;
    }

    if(((uint32_t)x < EYE_W) && ((uint32_t)y < EYE_H))
      cell_add(s, (uint32_t)y, (uint32_t)x);
  }
}

//The segment from the previous sample (column pc of the UI, row pr) to the next, dc columns later (dc >= 0, past the UI
//end when the UI wrapped), in each of the map's three placements of a phase (-1, 0, +1 UI around the shown bit)
static void trace_add(eye_state *s, int32_t pc, int32_t pr, int32_t dc, int32_t dr)
{
  int32_t m;

  for(m = -1; m <= 1; m++)
  {
    int32_t x0 = pc + EYE_HALF_COLS + m * EYE_UI_COLS;

    if((x0 + dc >= 0) && (x0 < EYE_W))
      seg_add(s, x0, pr, dc, dr);
  }
}

static int sync_ok(uint8_t sync, uint8_t pol)
{
  return (sync == EYE_SYNC_BOTH) || ((sync == EYE_SYNC_RISING) && pol) || ((sync == EYE_SYNC_FALLING) && !pol);
}

//fw 0.4.13: the smallest scale k (permille, ceiling) of the mask about its centre at which a sample is inside it:
//k = max(|dy| / h, (|dx| h + c |dy|) / (w h)) for the hexagon (c = 0: the rectangle), the shape being convex and eye_mask_inside
//the test at k = 1. The tracked minimum is the mask margin: only a sample that can lower it pays for the two divisions.
static void mask_scale_add(eye_state *s, const mask_geo *g, int32_t dx_q16, int32_t dy_mv)
{
  int64_t ax = (dx_q16 < 0) ? -(int64_t)dx_q16 : dx_q16, ay = (dy_mv < 0) ? -(int64_t)dy_mv : dy_mv;
  int64_t h = g->h, w = (g->w < 1) ? 1 : g->w, c = g->c, lim = (int64_t)((s->q_scale_pm > s->cap_scale_pm) ? s->q_scale_pm : s->cap_scale_pm) - 1;
  int64_t num;

  //fw 0.4.16, reference values (never graded). Horizontal: the half width at which this sample is inside the mask at its own height,
  //ax + ceil(c ay / h) (only a sample within the mask's height counts); vertical: the half height at which it is inside at the mask's
  //own width, max(ay, ceil(c ay / (w - ax))) (only a sample within its width). Their smallest over the samples, less the mask's, are
  //the margins. The histogram counts every folded sample at its scale, 10 permille per bin up to twice the mask (multiplications only)
  s->q_hist_n++;

  if(ay <= h)
  {
    int64_t wq = ax;

    if(c && (ax < s->q_hw_q16))
      wq += (c * ay + h - 1) / h;

    if(wq < s->q_hw_q16)
      s->q_hw_q16 = (int32_t)wq;
  }

  if((ax < w) && (ay < s->q_hh_mv))
  {
    int64_t kv = ay;

    if(c)
    {
      int64_t t = (c * ay + (w - ax) - 1) / (w - ax);

      if(t > kv)
        kv = t;
    }

    if(kv < s->q_hh_mv)
      s->q_hh_mv = (int32_t)kv;
  }

  if(1000 * ay < (int64_t)EYE_Q_HIST_BINS * EYE_Q_HIST_BIN_PM * h)
  {
    int64_t u = (ay * g->rh) >> 24, xk = (ax * g->rw) >> 24, k;

    xk += (g->cw * u) / 1000;
    k = (xk > u) ? xk : u;

    if(k < (int64_t)EYE_Q_HIST_BINS * EYE_Q_HIST_BIN_PM)
      s->q_hist[k / EYE_Q_HIST_BIN_PM]++;
  }

  if((1000 * ay > lim * h) || (1000 * (ax * h + c * ay) > lim * w * h))
    return;

  num = ax * h + c * ay;
  lim = (1000 * ay + h - 1) / h;
  ax  = (1000 * num + w * h - 1) / (w * h);
  ax  = (ax > lim) ? ax : lim;

  if(ax < s->q_scale_pm)                          //fw 0.4.19: the capture's own minimum alongside the run's (the event log)
    s->q_scale_pm = (uint16_t)ax;

  if(ax < s->cap_scale_pm)
    s->cap_scale_pm = (uint16_t)ax;
}

//The constant-frequency clock of the grid edges (use = 1) of i0..i1: how many of them the sync setting counts (n, >= 2 or no fit),
//the fitted bit tf (Q16 samples; t itself with a fixed clock or when the fit is off by more than 1 / EYE_FIT_LIM_DIV), the offset phi
//of the grid from the run's first edge t0, the index of the last used edge and its bit count k from the first. No side effect.
typedef struct
{
  int64_t  t0, tf, phi, n, k_last;
  uint32_t last;
  int      rate_bad;
} run_fit_t;

static int run_fit(const cap_ctx *x, uint32_t i0, uint32_t i1, uint32_t t, run_fit_t *f)
{
  const eye_cfg  *c = x->c;
  const eye_edge *e = x->s->edges;
  int64_t  t0 = e[i0].t, k = 0, n = 0, sk = 0, skk = 0, st = 0, st12 = 0, skt12 = 0, tf = t;
  uint32_t i, prev = i0;
  int      rate_bad = 0;

  for(i = i0; i <= i1; i++)
  {
    if(!e[i].use)
      continue;

    if(i > i0)
      k += ((int64_t)(e[i].t - e[prev].t) + t / 2) / t;
    prev = i;

    if(sync_ok(c->sync_edge, e[i].pol))
    {
      int64_t tq = e[i].t - t0, t12 = tq >> 4;

      n++;
      sk    += k;
      skk   += k * k;
      st    += tq;
      st12  += t12;
      skt12 += k * t12;
    }
  }

  if(n < 2)
    return 0;

  if(c->clock == EYE_CLOCK_RECOVERED)
  {
    int64_t den = n * skk - sk * sk;

    if(den > 0)
    {
      int64_t num = n * skt12 - sk * st12, rem, q;

      q   = eye_floor_div(num, den);
      rem = num - q * den;
      tf  = q * 16 + eye_div_round(rem * 16, den);

      if(((tf > (int64_t)t) ? tf - t : (int64_t)t - tf) * EYE_FIT_LIM_DIV > (int64_t)t)
      {
        tf       = t;
        rate_bad = 1;
      }
    }
    else
      rate_bad = 1;
  }

  f->t0       = t0;
  f->tf       = tf;
  f->phi      = eye_div_round(st - tf * sk, n);
  f->n        = n;
  f->k_last   = k;
  f->last     = prev;
  f->rate_bad = rate_bad;
  return 1;
}

//fw 0.4.14, the ACK edge filter: is the last edge i1 of a data region's last run to stay out? ack 2: the region is followed by something
//else in the record (always out); ack 1: only when its residual from the grid of the other edges is over a bit / EYE_ACK_RES_DIV.
//ip is the used edge before it. The run must have been long enough with it (the caller checked).
static int ack_drop(const cap_ctx *x, uint32_t i0, uint32_t i1, uint32_t ip, uint32_t t, int ack)
{
  const eye_edge *e = x->s->edges;
  run_fit_t f;
  int64_t   res, kl;

  if(ack >= 2)
    return 1;

  if(!run_fit(x, i0, ip, t, &f))
    return 0;

  kl  = f.k_last + ((int64_t)(e[i1].t - e[f.last].t) + t / 2) / t;
  res = (e[i1].t - f.t0) - f.phi - kl * f.tf;

  if(res < 0)
    res = -res;

  return res * EYE_ACK_RES_DIV > (int64_t)t;
}

//Fit a constant-frequency clock to the grid edges (use = 1) of i0..i1 and fold every sample between the first and the
//last edge (also those of skipped glitch edges: the mask test sees them). ack (0: not a data region's last run) 1 / 2: the last edge
//may be left out by the ACK edge filter (ack_drop); it is then dropped from the run (use = 0, the fit, the TIE, the edge counts and
//the fold stop at the edge before it) and ack_edges counts it; the samples it would have folded are only tested for ack_hits.
static void run_fold(cap_ctx *x, uint32_t i0, uint32_t i1, uint32_t t, int ack)
{
  eye_state      *s = x->s;
  const eye_cfg  *c = x->c;
  eye_edge       *e = s->edges;
  run_fit_t f;
  int64_t  t0, k = 0, tf, phi, xs, q, r, n, xl = 0;
  uint32_t i, s0, s1, p, step, uis, hit_ui, prev, cnt = 0, wrap, excl = 0;
  int32_t  pcol = 0, prow = 0;

  if(i1 < i0)
    return;

  for(i = i0; i <= i1; i++)
    cnt += e[i].use;

  if((cnt < EYE_MIN_RUN_EDGES) || (t < ((uint32_t)EYE_MIN_T_SAMPLES << 16)))
    return;

  if(ack && s->ack_filter && e[i1].use)
  {
    uint32_t ip = i1 - 1;

    while(!e[ip].use)
      ip--;

    if(ack_drop(x, i0, i1, ip, t, ack))
    {
      xl = e[i1].t;

      if(x->rw_ack_n < EYE_RW_ACK_MAX)           //fw 0.4.17: the recessive bit width leaves out a pulse this edge touches
        x->rw_ack_t[x->rw_ack_n++] = e[i1].t;
      else
        x->rw_ack_over = 1;

      e[i1].use = 0;
      i1 = ip;
      cnt--;
      excl = 1;
      s->ack_edges++;

      if(cnt < EYE_MIN_RUN_EDGES)
        return;
    }
  }

  if(!run_fit(x, i0, i1, t, &f))
    return;

  t0 = f.t0;
  tf = f.tf;
  n  = f.n;

  if(c->clock == EYE_CLOCK_RECOVERED)
  {
    if(f.rate_bad)
      x->warn |= EYE_W_RATE;
    else
    {
      //Bit-rate deviation of the run: rate_fit / rate - 1 = T / T_fit - 1
      s->ppm_sum += eye_div_round(((int64_t)t - tf) * 1000000, tf);
      s->ppm_n++;
    }
  }

  phi = f.phi;

  //TIE of the fitted edges, in ps
  k    = 0;
  prev = i0;
  for(i = i0; i <= i1; i++)
  {
    if(!e[i].use)
      continue;

    if(i > i0)
    {
      int64_t kk = ((int64_t)(e[i].t - e[prev].t) + t / 2) / t;

      k += kk;

      //fw 0.4.19: the bit recovery of a recessive run: the falling edge and the rising edge next to it, both on the grid, one bit apart
      //(the recessive bit width counts only these, whatever width they measure)
      if((kk == 1) && (prev == i - 1) && (e[prev].pol == 0) && (e[i].pol == 1))
        e[i].k1 = 1;
    }
    prev = i;

    if(sync_ok(c->sync_edge, e[i].pol))
    {
      int64_t res = (e[i].t - t0) - phi - k * tf, ps = eye_div_round(res * s->sample_ps, 65536);

      if(ps > 0x7FFFFFFF)
        ps = 0x7FFFFFFF;
      else if(ps < -0x7FFFFFFF)
        ps = -0x7FFFFFFF;

      s->tie_sum += ps;
      s->tie_sq  += (uint64_t)(ps * ps);
      if(ps < s->tie_min)
        s->tie_min = (int32_t)ps;
      if(ps > s->tie_max)
        s->tie_max = (int32_t)ps;
      s->tie_n++;
    }
  }

  s->edges_used += (uint32_t)n;
  s->runs++;

  //Fold samples s0 .. s1 (between the first and the last edge)
  s0 = (uint32_t)((e[i0].t + 65535) >> 16);
  s1 = (uint32_t)(e[i1].t >> 16);
  if(s1 >= x->n)
    s1 = x->n - 1;

  if(s0 > s1)
    return;

  xs   = ((int64_t)s0 << 16) - (t0 + phi);
  q    = eye_floor_div(xs, tf);
  r    = xs - q * tf;
  p    = (uint32_t)(((uint64_t)r << 32) / (uint64_t)tf);
  step = (uint32_t)((1ull << 48) / (uint64_t)tf);

  uis    = 1;
  hit_ui = 0;
  wrap   = 0;

  {
    const int32_t thr = c->threshold_mv, blo = c->band_lo_mv, bhi = c->band_hi_mv;
    const int32_t vmin = c->v_min_mv, vmax = c->v_max_mv, span = vmax - vmin;
    const int32_t lhi = c->limit_hi_mv, llo = c->limit_lo_mv;

    for(i = s0; i <= s1; i++)
    {
      int32_t  v = s->work[i];
      uint32_t col = ((p >> 16) * EYE_UI_COLS) >> 16, np;
      eye_col *cs = &s->cols[col];
      int      hit = 0;

      cs->total++;
      if(v >= thr)
      {
        if(v < cs->min_hi)
          cs->min_hi = (int16_t)v;
      }
      else if(v > cs->max_lo)
        cs->max_lo = (int16_t)v;

      if((v >= blo) && (v <= bhi))
        cs->band++;

      {
        //The row; outside the range one row past the edge (-1 or EYE_H: a line towards it leaves the map there)
        int32_t row = (v > vmax) ? -1 : (v < vmin) ? EYE_H : (int32_t)((uint32_t)((vmax - v) * EYE_H) / (uint32_t)span);

        if(row == EYE_H && v >= vmin)
          row = EYE_H - 1;

        if((row < 0) || (row >= EYE_H))
          x->warn |= EYE_W_CLIPPED;

        if(!EYE_FOLD_LINES(c->display) || (i == s0))
        {
          //One cell per sample (Classic, Graded dots), and the first sample of a run
          if((row >= 0) && (row < EYE_H))
          {
            cell_add(s, (uint32_t)row, col + EYE_HALF_COLS);
            cell_add(s, (uint32_t)row, (col >= EYE_HALF_COLS) ? col - EYE_HALF_COLS : col + EYE_UI_COLS + EYE_HALF_COLS);
          }
        }
        else
          trace_add(s, pcol, prow, (int32_t)col - pcol + (wrap ? EYE_UI_COLS : 0), row - prow);

        pcol = (int32_t)col;
        prow = row;
      }

      if(x->g.on)
      {
        int32_t dx = ((((int32_t)(p >> 16) - x->g.sp) + 32768) & 0xFFFF) - 32768;

        if(eye_mask_inside(dx, v - x->g.vc, x->g.w, x->g.c, x->g.h))
        {
          s->mask_hits++;
          hit = 1;
        }

        mask_scale_add(s, &x->g, dx, v - x->g.vc);
      }

      if(((lhi != EYE_LIMIT_HI_OFF) && (v > lhi)) || ((llo != EYE_LIMIT_LO_OFF) && (v < llo)))
      {
        s->limit_hits++;
        hit = 1;
      }

      if(hit)
      {
        hit_ui = 1;
        s->cap_hits++;
      }

      s->samples++;
      x->folded++;

      np = p + step;
      wrap = np < p;
      if(np < p)
      {
        uis++;
        if(hit_ui)
          s->uis_failed++;
        hit_ui = 0;
      }
      p = np;
    }
  }

  if(hit_ui)
    s->uis_failed++;

  s->uis_tested += uis;
  s->cap_uis    += uis;

  //fw 0.4.14: the samples of the edge the filter left out (from the one after the last folded to its crossing) only count what
  //they would have hit, on the grid of the edges kept
  if(excl)
  {
    uint32_t sx = (uint32_t)(xl >> 16);

    if(sx >= x->n)
      sx = x->n - 1;

    for(i = s1 + 1; i <= sx; i++)
    {
      int32_t v = s->work[i], dx = ((((int32_t)(p >> 16) - x->g.sp) + 32768) & 0xFFFF) - 32768;
      int     hit = 0;

      if(x->g.on && eye_mask_inside(dx, v - x->g.vc, x->g.w, x->g.c, x->g.h))
        hit = 1;

      if(((c->limit_hi_mv != EYE_LIMIT_HI_OFF) && (v > c->limit_hi_mv)) || ((c->limit_lo_mv != EYE_LIMIT_LO_OFF) && (v < c->limit_lo_mv)))
        hit = 1;

      s->ack_hits += (uint32_t)hit;
      p += step;
    }
  }
}

//Edges r0 .. r1 of one bit-rate region: runs of edges on a grid of t. An edge off the grid is skipped when one of the
//next EYE_LOOKAHEAD edges is on it (a glitch crossing the threshold adds two such edges); else the run ends there.
//tail (fw 0.4.14, data regions only: 0 for the others): 1 the data region is the last thing the record shows, 2 something follows it
//(its last edge is then a candidate for the ACK edge filter, see run_fold).
static void region(cap_ctx *x, int32_t r0, int32_t r1, uint32_t t, int32_t kmax, uint8_t phase, int tail)
{
  eye_edge *e = x->s->edges;
  int32_t   j, start = r0, last = r0;

  if((phase != x->shown) || (r1 - r0 + 1 < EYE_MIN_RUN_EDGES))
    return;

  for(j = r0; j <= r1; j++)
    e[j].use = 0;

  e[r0].use = 1;
  j = r0 + 1;

  while(j <= r1)
  {
    int32_t look, found = -1;

    for(look = 0; (look < EYE_LOOKAHEAD) && (j + look <= r1); look++)
      if(eye_compatible(e[j + look].t - e[last].t, (int32_t)t, kmax))
      {
        found = j + look;
        break;
      }

    if(found < 0)
    {
      run_fold(x, (uint32_t)start, (uint32_t)last, t, 0);
      start = last = j;
      e[j].use = 1;
      j++;
    }
    else
    {
      e[found].use = 1;
      last = found;
      j = found + 1;
    }
  }

  run_fold(x, (uint32_t)start, (uint32_t)last, t, (last == r1) ? tail : 0);
}

static void segment(cap_ctx *x, int32_t j0, int32_t j1, int started, int ended)
{
  const eye_edge *e = x->s->edges;
  int32_t j, a = -1, b = -1, any_n = 0;

  //The data region: from the first data-only interval followed by a data-compatible one to the last data-only
  //interval preceded by one (a lone data-only interval is a glitch's in the nominal phase)
  for(j = j0; j < j1; j++)
  {
    if((e[j].cls == EYE_C_D_ONLY) && (j + 1 < j1) && (e[j + 1].cls & EYE_C_D_ONLY) && (a < 0))
      a = j;

    if((e[j].cls == EYE_C_D_ONLY) && (j > j0) && (e[j - 1].cls & EYE_C_D_ONLY))
      b = j;

    if(e[j].cls == EYE_C_N_ONLY)
      any_n = 1;
  }

  if(b < a)
    a = -1;

  if(a >= 0)
  {
    region(x, a, b + 1, x->td, EYE_KMAX_D, EYE_PHASE_DATA, ((b + 1 < j1) || ended) ? 2 : 1);   //fw 0.4.14: tail

    if(started)
      region(x, j0, a - 1, x->tn, EYE_KMAX_N, EYE_PHASE_NOMINAL, 0);

    if(ended)
      region(x, b + 2, j1, x->tn, EYE_KMAX_N, EYE_PHASE_NOMINAL, 0);
  }
  else if(any_n || started || ended)
    region(x, j0, j1, x->tn, EYE_KMAX_N, EYE_PHASE_NOMINAL, 0);
}

//----------------------------------------------------------------------------------------------------------------------------------
// canfd-render auto setup: the bus levels from a capture (eye_core.h)

int eye_two_levels(const uint16_t *h, uint32_t nb, uint32_t min_sep, int32_t *lo_q4, int32_t *hi_q4)
{
  uint32_t sm[EYE_AUTO_BINS], total = 0, i, p1 = 0, vmin;
  int32_t  p2 = -1, c[2], k;
  uint64_t best = 0;

  if(nb > EYE_AUTO_BINS)
    nb = EYE_AUTO_BINS;

  for(i = 0; i < nb; i++)
    total += h[i];

  if(total < EYE_AUTO_MIN_SAMPLES)
    return 0;

  for(i = 0; i < nb; i++)
  {
    int32_t j;

    sm[i] = 0;

    for(j = (int32_t)i - 2; j <= (int32_t)i + 2; j++)
      if((j >= 0) && (j < (int32_t)nb))
        sm[i] += h[j];

    if(sm[i] > sm[p1])
      p1 = i;
  }

  for(i = 0; i < nb; i++)
  {
    uint32_t d = (i > p1) ? i - p1 : p1 - i;
    uint64_t score = (uint64_t)sm[i] * d * d;

    if((d >= min_sep) && (score > best))
    {
      best = score;
      p2   = (int32_t)i;
    }
  }

  if((p2 < 0) || ((uint64_t)sm[p2] * 32 < total))
    return 0;

  //A valley between them: not one broad level
  vmin = 0xFFFFFFFFu;

  for(k = (((int32_t)p1 < p2) ? (int32_t)p1 : p2) + 1; k < (((int32_t)p1 < p2) ? p2 : (int32_t)p1); k++)
    if(sm[k] < vmin)
      vmin = sm[k];

  if((uint64_t)vmin * 2 > sm[p2])
    return 0;

  for(i = 0; i < 2; i++)
  {
    int32_t  p = i ? p2 : (int32_t)p1, j;
    int64_t  sx = 0;
    uint32_t sw = 0;

    for(j = p - 4; j <= p + 4; j++)
      if((j >= 0) && (j < (int32_t)nb))
      {
        sw += h[j];
        sx += (int64_t)h[j] * (16 * j + 8);
      }

    c[i] = (int32_t)eye_div_round(sx, sw);
  }

  *lo_q4 = (c[0] < c[1]) ? c[0] : c[1];
  *hi_q4 = (c[0] < c[1]) ? c[1] : c[0];
  return 1;
}

//fw 0.4.7 / 0.4.16: the Auto-Track mask for levels lo .. hi (mV): centre on the threshold, half height EYE_AUTO_MASK_HH_PCT of the swing
static void auto_mask(eye_cfg *n, int32_t lo_mv, int32_t hi_mv)
{
  int32_t a = hi_mv - lo_mv, thr = (int32_t)eye_div_round(lo_mv + hi_mv, 2);
  int32_t hh = (int32_t)eye_div_round((int64_t)a * EYE_AUTO_MASK_HH_PCT, 100);

  n->mask_vc_mv = (int16_t)thr;
  n->mask_hh_mv = (uint16_t)((hh < 10) ? 10 : (hh > 5000) ? 5000 : hh);
}

//The mask (with its margin, as mask_geo_get) must stay a tenth of the swing clear of both levels, else every bit would hit it
static int mask_misfit(const eye_cfg *n, int32_t lo_mv, int32_t hi_mv)
{
  int32_t d = (int32_t)eye_div_round(hi_mv - lo_mv, 10);

  if(n->mask_shape != EYE_MASK_OFF)
  {
    int32_t h = (int32_t)eye_div_round((int64_t)n->mask_hh_mv * (100 + n->mask_margin_pct), 100);

    if((n->mask_vc_mv - h < lo_mv + d) || (n->mask_vc_mv + h > hi_mv - d))
      return 1;
  }

  return 0;
}

uint8_t eye_auto_levels(const eye_cfg *cur, int32_t lo_mv, int32_t hi_mv, eye_cfg *out)
{
  eye_cfg n = *cur;
  int32_t a = hi_mv - lo_mv, d = (int32_t)eye_div_round(a, 10), thr = (int32_t)eye_div_round(lo_mv + hi_mv, 2);
  //fw 0.4.11: half a swing beyond each level, at least EYE_AUTO_RANGE_MIN_MARGIN_MV (the dominant rail never sits at the
  //top edge under the note and the statistics; room for overshoot and ringing)
  int32_t mlo  = (int32_t)eye_floor_div(a, 2), mhi = (int32_t)eye_floor_div(a + 1, 2);
  int32_t vmin, vmax;
  uint8_t st = EYE_AUTO_LEVELS;

  if((a <= 0) || (thr < -32768) || (thr > 32767))
    return 0;

  if(mlo < EYE_AUTO_RANGE_MIN_MARGIN_MV)
    mlo = EYE_AUTO_RANGE_MIN_MARGIN_MV;
  if(mhi < EYE_AUTO_RANGE_MIN_MARGIN_MV)
    mhi = EYE_AUTO_RANGE_MIN_MARGIN_MV;

  vmin = (int32_t)eye_floor_div(lo_mv - mlo, 100) * 100;
  vmax = -(int32_t)eye_floor_div(-(hi_mv + mhi), 100) * 100;

  n.threshold_mv  = (int16_t)thr;
  n.hysteresis_mv = (uint16_t)((d < 20) ? 20 : (d > 2000) ? 2000 : d);
  n.band_lo_mv    = (int16_t)((thr - d < -32768) ? -32768 : thr - d);
  n.band_hi_mv    = (int16_t)((thr + d > 32767) ? 32767 : thr + d);

  //The display range follows the levels unless it was set by hand (fw 0.4.11); it has no part in the threshold, the band or
  //the mask above, which come from the levels alone
  if(!(cur->flags & EYE_FLAG_RANGE_HAND))
  {
    n.v_min_mv = (int16_t)((vmin < -32700) ? -32700 : vmin);
    n.v_max_mv = (int16_t)((vmax > 32700) ? 32700 : vmax);
  }

  //fw 0.4.7: in Auto-Track (fw 0.4.16: EYE_FLAG_MASK_REL) a mask nobody set by hand follows the levels: centred on the threshold,
  //half height 15 % of the swing (the default 700 mV / 300 mV sat on a bus whose middle rail was near 0.8 V and every bit hit it).
  //ISO Fixed (the default) never moves it
  if((cur->flags & EYE_FLAG_MASK_REL) && !(cur->flags & EYE_FLAG_MASK_HAND))
    auto_mask(&n, lo_mv, hi_mv);

  if(eye_cfg_check(&n) >= 0)
    return 0;

  if(mask_misfit(&n, lo_mv, hi_mv))
    st |= EYE_AUTO_MASK_WARN;

  *out = n;
  return st;
}

//One capture's measurement (the mV of the probe in s->work, the trigger channel's codes tc): on two levels the
//configuration takes them and the map and counters start again (the capture is then folded with the new levels)
static void level_hist(const eye_state *s, const uint8_t *tc, uint32_t g, uint32_t n, uint16_t *hv, uint16_t *hc)
{
  uint32_t i;

  memset(hv, 0, EYE_AUTO_BINS * sizeof(uint16_t));
  memset(hc, 0, 256 * sizeof(uint16_t));

  for(i = g; i < n; i++)                          //fw 0.4.15: from the first sample of the record that is kept (g, EYE_REC_GUARD)
  {
    int32_t b = s->work[i] - EYE_AUTO_LO_MV;

    if((b >= 0) && (b < EYE_AUTO_BINS * 16))
      hv[b >> 4]++;

    hc[tc[i]]++;
  }
}

static void auto_measure(eye_state *s, const uint8_t *tc, uint32_t g, uint32_t n)
{
  uint16_t hv[EYE_AUTO_BINS], hc[256];
  int32_t  lo = 0, hi = 0, lvl_lo, lvl_hi;
  eye_cfg  nc;
  uint8_t  st;

  level_hist(s, tc, g, n, hv, hc);

  s->auto_caps++;
  st = 0;

  if(eye_two_levels(hv, EYE_AUTO_BINS, (EYE_AUTO_MIN_SEP_MV + 15) / 16, &lo, &hi))
    st = eye_auto_levels(&s->cfg, lo + EYE_AUTO_LO_MV, hi + EYE_AUTO_LO_MV, &nc);

  lvl_lo = lo;                                    //(the trigger code histogram below reuses lo / hi)
  lvl_hi = hi;

  if(st)
  {
    //P3: MEASURING stays (with LEVELS) while the data rate is read from the edges that follow (auto_rate_step)
    nc.auto_status = (uint8_t)((s->cfg.auto_status & ~EYE_AUTO_NO_SIGNAL) | EYE_AUTO_MEASURING | st);

    if(eye_two_levels(hc, 256, EYE_AUTO_MIN_SEP_CODES, &lo, &hi))
    {
      s->auto_trig_code = (uint8_t)eye_div_round(lo + hi - 16, 32);
      s->auto_trig_new  = 1;
      nc.auto_status   |= EYE_AUTO_TRIGGER;
    }

    s->cfg = nc;
    eye_clear_map(s);
    eye_clear_counts(s);
    s->lvl_lo    = (int16_t)(lvl_lo + EYE_AUTO_LO_MV);        //fw 0.4.13: what the signal quality calls Dom / Rec
    s->lvl_hi    = (int16_t)(lvl_hi + EYE_AUTO_LO_MV);
    s->lvl_ok    = 1;
    s->lvl_probe = nc.probe;
    return;
  }

  if(s->auto_caps >= EYE_AUTO_NOSIG_CAPS)
    s->cfg.auto_status |= EYE_AUTO_NO_SIGNAL;

  if(s->auto_caps >= EYE_AUTO_GIVEUP)
    s->cfg.auto_status &= (uint8_t)~EYE_AUTO_MEASURING;
}

//----------------------------------------------------------------------------------------------------------------------------------
// canfd-render auto setup P3: the data rate from the data phase's edge intervals (eye_core.h)

const uint32_t eye_rate_std[EYE_RATE_N] = { 1000000, 2000000, 4000000, 5000000, 8000000 };

void eye_rate_add(eye_rate_acc *a, const eye_edge *e, uint32_t m, uint32_t sample_ps, uint32_t nominal_bps)
{
  int32_t  tn, idle, ui[EYE_RATE_N];
  uint32_t i, c;

  if(!nominal_bps || (m < 2))
    return;

  tn   = (int32_t)(1000000000000ULL / nominal_bps);
  idle = EYE_IDLE_BITS * tn;

  for(c = 0; c < EYE_RATE_N; c++)
    ui[c] = (eye_rate_std[c] > nominal_bps) ? (int32_t)(1000000000000ULL / eye_rate_std[c]) : 0;

  for(i = 0; i + 1 < m; i++)
  {
    int64_t ps = eye_div_round(((int64_t)e[i + 1].t - e[i].t) * sample_ps, 65536);
    int32_t d;

    //Between segments (bus idle), glitches, and the nominal phase's own grid are not the data phase's
    if((ps > idle) || (ps < EYE_RATE_MIN_PS))
      continue;

    d = (int32_t)ps;

    if(eye_compatible(d, tn, EYE_KMAX_N))
      continue;

    a->total++;

    for(c = 0; c < EYE_RATE_N; c++)
      if(ui[c] && eye_compatible(d, ui[c], EYE_KMAX_D))
      {
        uint32_t k = ((uint32_t)d + (uint32_t)ui[c] / 2) / (uint32_t)ui[c];

        a->nfit[c]++;
        a->sk[c] += k;
        a->sd[c] += d;

        if(k == 1)
          a->n1[c]++;
      }
  }
}

int eye_rate_pick(const eye_rate_acc *a, uint32_t nominal_bps, uint32_t *bps, int32_t *err_ppm)
{
  uint32_t need;
  int32_t  c;

  if(a->total < EYE_RATE_MIN_N)
    return 0;

  need = a->total / 8;
  if(need < 8)
    need = 8;

  for(c = EYE_RATE_N - 1; c >= 0; c--)
  {
    int64_t ui, est, err;

    if((eye_rate_std[c] <= nominal_bps) || (a->n1[c] < need) || ((uint64_t)a->nfit[c] * 4 < (uint64_t)a->total * 3) ||
       !a->sk[c])
      continue;

    ui   = (int64_t)(1000000000000ULL / eye_rate_std[c]);
    est  = eye_div_round(a->sd[c], a->sk[c]);
    err  = eye_div_round((est - ui) * 1000000, ui);
    *bps = eye_rate_std[c];
    *err_ppm = (int32_t)err;
    return ((err > EYE_RATE_SNAP_PPM) || (err < -EYE_RATE_SNAP_PPM)) ? -1 : 1;
  }

  return 0;
}

//After a capture while the rate is measured (MEASURING with LEVELS): its edge intervals into the estimate and the decision.
//A rate that differs from the configured one replaces it and the map and counters start again (nothing folded on the
//wrong grid stays); one set by hand is kept and the difference is the failure. Few edges for EYE_RATE_GIVEUP captures,
//no standard rate within 5 % and a disagreement with a hand-set rate set EYE_AUTO_RATE_FAIL; either way measuring ends.
//fw 0.4.7: the data rate is confirmed on the bus, so the data phase has traffic: show it unless the phase was chosen by hand.
//Returns 1 when the phase changed (the map and counters start again)
static int auto_phase(eye_cfg *c)
{
  if((c->phase == EYE_PHASE_NOMINAL) && !(c->flags & EYE_FLAG_PHASE_HAND) && c->data_bps && (c->data_bps > c->nominal_bps))
  {
    c->phase = EYE_PHASE_DATA;
    return 1;
  }

  return 0;
}

static void auto_rate_step(eye_state *s, uint32_t m, uint32_t sample_ps)
{
  eye_cfg *c = &s->cfg;
  uint8_t  st = c->auto_status, why = EYE_RATE_WHY_NONE;
  uint32_t bps = 0;
  int32_t  err = 0;
  int      r;

  if((st & (EYE_AUTO_MEASURING | EYE_AUTO_LEVELS)) != (EYE_AUTO_MEASURING | EYE_AUTO_LEVELS))
    return;

  eye_rate_add(&s->rate, s->edges, m, sample_ps, c->nominal_bps);
  s->rate_caps++;
  r = eye_rate_pick(&s->rate, c->nominal_bps, &bps, &err);

  if(r < 0)
    why = EYE_RATE_WHY_SNAP;
  else if(r > 0)
  {
    eye_cfg nc = *c;

    if(bps == c->data_bps)
    {
      c->auto_status = (uint8_t)(st & ~EYE_AUTO_MEASURING);       //the configured rate is the bus's

      if(auto_phase(c))
      {
        eye_clear_map(s);
        eye_clear_counts(s);
      }

      return;
    }

    nc.data_bps    = bps;
    eye_preset_follow(&nc, c->nominal_bps, c->data_bps);          //the rate's preset, the same path as a rate change
    nc.auto_status = (uint8_t)(st & ~EYE_AUTO_MEASURING);

    if(!c->rate_hand)
      (void)auto_phase(&nc);                                       //only a rate Auto setup wrote is confirmed by the bus

    if(c->rate_hand)
      why = EYE_RATE_WHY_HAND;
    else if(eye_cfg_check(&nc) >= 0)
      why = EYE_RATE_WHY_SNAP;
    else
    {
      s->cfg = nc;
      eye_clear_map(s);
      eye_clear_counts(s);
      return;
    }
  }
  else if(s->rate.total >= EYE_RATE_MAX_N)
    why = EYE_RATE_WHY_SNAP;
  else if(s->rate_caps >= EYE_RATE_GIVEUP)
    why = (s->rate.total >= EYE_RATE_MIN_N) ? EYE_RATE_WHY_SNAP : EYE_RATE_WHY_FEW;
  else
    return;

  c->auto_status = (uint8_t)((st & ~EYE_AUTO_MEASURING) | EYE_AUTO_RATE_FAIL);
  s->rate_why    = why;
}

//fw 0.4.12: the level watch (eye_core.h EYE_LVWATCH_*): the bus levels again, from a capture's histogram as at the start
static void level_watch(eye_state *s, const uint8_t *tc, uint32_t g, uint32_t n)
{
  const eye_cfg *c = &s->cfg;
  uint8_t  st = c->auto_status;
  uint16_t hv[EYE_AUTO_BINS], hc[256];
  int32_t  lo, hi, rlo, rhi, a, tol, d, lvl_lo = 0, lvl_hi = 0;
  eye_cfg  nc;
  uint8_t  ns;

  if(((st & (EYE_AUTO_MEASURING | EYE_AUTO_LEVELS)) != EYE_AUTO_LEVELS) || (c->flags & EYE_FLAG_AUTO_OFF))
    return;

  if(s->lvw_cool)
  {
    s->lvw_cool--;
    return;
  }

  if(s->captures % EYE_LVWATCH_EVERY)
    return;

  level_hist(s, tc, g, n, hv, hc);

  if(!eye_two_levels(hv, EYE_AUTO_BINS, (EYE_AUTO_MIN_SEP_MV + 15) / 16, &lo, &hi))
  {
    s->lvw_n = 0;                                 //no two levels in this capture (an idle gap): nothing to compare
    return;
  }

  lo += EYE_AUTO_LO_MV;
  hi += EYE_AUTO_LO_MV;

  //The levels the configuration holds: threshold midway, hysteresis a tenth of the swing (Auto setup's own relation)
  rlo = c->threshold_mv - 5 * (int32_t)c->hysteresis_mv;
  rhi = c->threshold_mv + 5 * (int32_t)c->hysteresis_mv;
  a   = rhi - rlo;
  tol = (int32_t)eye_div_round((int64_t)a * EYE_LVWATCH_PCT, 100);

  if(tol < EYE_LVWATCH_MIN_MV)
    tol = EYE_LVWATCH_MIN_MV;

  d = (lo > rlo) ? lo - rlo : rlo - lo;
  if(((hi > rhi) ? hi - rhi : rhi - hi) > d)
    d = (hi > rhi) ? hi - rhi : rhi - hi;

  if(d <= tol)
  {
    s->lvw_n  = 0;                                //the bus is where the configuration says
    s->lvl_lo = (int16_t)lo;                      //fw 0.4.13: the levels shown follow the latest window that agrees
    s->lvl_hi = (int16_t)hi;
    s->lvl_ok = 1;
    s->lvl_probe = c->probe;
    return;
  }

  //A different bus: it has to stay the same different bus for EYE_LVWATCH_CONFIRM windows in a row
  if(s->lvw_n)
  {
    int32_t mlo = s->lvw_lo / s->lvw_n, mhi = s->lvw_hi / s->lvw_n;
    int32_t dl = (lo > mlo) ? lo - mlo : mlo - lo, dh = (hi > mhi) ? hi - mhi : mhi - hi;

    if((dl > tol) || (dh > tol))
      s->lvw_n = 0;
  }

  if(!s->lvw_n)
    s->lvw_lo = s->lvw_hi = 0;

  s->lvw_n++;
  s->lvw_lo += lo;
  s->lvw_hi += hi;

  if(s->lvw_n < EYE_LVWATCH_CONFIRM)
    return;

  lo = s->lvw_lo / s->lvw_n;
  hi = s->lvw_hi / s->lvw_n;
  s->lvw_n = 0;
  lvl_lo = lo;
  lvl_hi = hi;

  ns = eye_auto_levels(c, lo, hi, &nc);

  if(!ns)
    return;

  //As the start: the status keeps what the rate decided (and any trigger found), the mask / range follow unless by hand
  nc.auto_status = (uint8_t)((st & ~(EYE_AUTO_MASK_WARN | EYE_AUTO_NO_SIGNAL)) | ns);

  if(eye_two_levels(hc, 256, EYE_AUTO_MIN_SEP_CODES, &lo, &hi))
  {
    s->auto_trig_code = (uint8_t)eye_div_round(lo + hi - 16, 32);
    s->auto_trig_new  = 1;
    nc.auto_status   |= EYE_AUTO_TRIGGER;
  }

  s->cfg = nc;
  eye_clear_map(s);
  eye_clear_counts(s);
  s->lvl_lo    = (int16_t)lvl_lo;
  s->lvl_hi    = (int16_t)lvl_hi;
  s->lvl_ok    = 1;
  s->lvl_probe = s->cfg.probe;
  if(!(st & EYE_AUTO_RATE_FAIL))                  //(a failed rate keeps its own words)
    s->rate_why = EYE_RATE_WHY_RELV;

  s->lvw_cool = EYE_LVWATCH_COOL;
}

//fw 0.4.9: after the first decision the bus is watched (eye_core.h EYE_WATCH_*): Auto setup read the data rate once, at the start;
//a bus that changes its rate afterwards (5 Mb/s to 8 Mb/s on the bench) folded to a grid it no longer has until the eye was
//left and started again
static void rate_watch(eye_state *s, uint32_t m, uint32_t sample_ps)
{
  eye_cfg *c = &s->cfg;
  uint8_t  st = c->auto_status;
  uint32_t bps = 0;
  int32_t  err = 0;
  int      r;
  eye_cfg  nc;

  if(((st & (EYE_AUTO_MEASURING | EYE_AUTO_LEVELS)) != EYE_AUTO_LEVELS) || (c->flags & EYE_FLAG_AUTO_OFF) ||
     (c->data_bps <= c->nominal_bps))
    return;

  if(s->watch_cool)
  {
    s->watch_cool--;
    return;
  }

  if(s->captures % EYE_WATCH_EVERY)
    return;

  eye_rate_add(&s->watch, s->edges, m, sample_ps, c->nominal_bps);
  s->watch_caps++;
  r = eye_rate_pick(&s->watch, c->nominal_bps, &bps, &err);

  if(r == 0)
  {
    if((s->watch.total >= EYE_RATE_MAX_N) || (s->watch_caps >= EYE_RATE_GIVEUP))
    {
      memset(&s->watch, 0, sizeof(s->watch));      //nothing to say about this window: the count of disagreeing ones ends
      s->watch_caps = 0;
      s->watch_miss = 0;
    }

    return;
  }

  memset(&s->watch, 0, sizeof(s->watch));
  s->watch_caps = 0;

  if((r < 0) || (bps == c->data_bps))
  {
    s->watch_miss = 0;

    //the bus agrees with the configured rate: an earlier "bus rate differs" or "not read" no longer holds
    if((r > 0) && (st & EYE_AUTO_RATE_FAIL))
    {
      c->auto_status = (uint8_t)(st & ~EYE_AUTO_RATE_FAIL);
      s->rate_why    = EYE_RATE_WHY_NONE;
    }

    return;
  }

  if(++s->watch_miss < EYE_WATCH_CONFIRM)
    return;

  s->watch_miss = 0;

  if(c->rate_hand)
  {
    c->auto_status = (uint8_t)(st | EYE_AUTO_RATE_FAIL);     //a rate chosen by hand is kept: only said
    s->rate_why    = EYE_RATE_WHY_HAND;
    return;
  }

  nc = *c;
  nc.data_bps    = bps;
  eye_preset_follow(&nc, c->nominal_bps, c->data_bps);
  nc.auto_status = (uint8_t)(st & ~(EYE_AUTO_MEASURING | EYE_AUTO_RATE_FAIL));
  (void)auto_phase(&nc);

  if(eye_cfg_check(&nc) >= 0)
    return;

  s->cfg = nc;
  eye_clear_map(s);
  eye_clear_counts(s);
  s->rate_why   = EYE_RATE_WHY_REEST;
  s->watch_cool = EYE_WATCH_COOL;
}

static void refl_add(eye_state *s, uint32_t m, uint32_t g, uint32_t n, uint32_t sample_ps);   //fw 0.4.13 (below, with the quality)
static void quality_hold(eye_state *s);                                              //fw 0.4.14 (below)

static uint32_t shown_bps(const eye_cfg *c);
static void     recw_add(eye_state *s, const cap_ctx *x, uint32_t g, uint32_t n);
static void     ns_step(eye_state *s, uint32_t m, uint32_t g, uint32_t n);                          //fw 0.4.19 (below, with the quality)
static void     lines_add(eye_state *s, const uint8_t *ch1, const uint8_t *ch2, const int16_t *lut1, const int16_t *lut2, uint32_t g, uint32_t n);
static void     events_step(eye_state *s, const uint8_t *ch1, const uint8_t *ch2, uint32_t g, uint32_t n);

uint32_t eye_add_capture(eye_state *s, const uint8_t *ch1, const uint8_t *ch2, uint32_t n, uint32_t sample_ps,
                         const int16_t *lut1, const int16_t *lut2)
{
  const eye_cfg *c = &s->cfg;
  const uint8_t *a = (c->probe == EYE_PROBE_CH2) ? ch2 : ch1;
  const int16_t *la = (c->probe == EYE_PROBE_CH2) ? lut2 : lut1;
  eye_edge      *e = s->edges;
  cap_ctx        x;
  uint32_t       i, m;
  int32_t        j0;
  uint32_t       g;
  int            overflow, clip = 0;
  int64_t        idle;

  if(s->state != EYE_ST_RUNNING)
    return 0;

  if(!s->ev_t0_set)                               //fw 0.4.19: the event log's zero: the first capture after the counters were cleared
  {
    s->ev_t0     = s->now_ms;
    s->ev_t0_set = 1;
  }

  if(n > EYE_MAX_SAMPLES)
    n = EYE_MAX_SAMPLES;

  //fw 0.4.15, the record-start guard: the first g samples of the record are not the signal's (eye_core.h EYE_REC_GUARD); everything
  //below starts at sample g and keeps the record's own time axis (an edge time is still counted from sample 0 of the record)
  g = s->rec_guard;
  if(n < g + 2)
    g = 0;

  memset(&x, 0, sizeof(x));
  x.s  = s;
  x.c  = c;
  x.n  = n;
  x.tn = eye_bit_q16(c->nominal_bps, sample_ps);
  x.td = (c->data_bps > c->nominal_bps) ? eye_bit_q16(c->data_bps, sample_ps) : 0;
  x.shown = c->phase;
  x.tshow = ((c->phase == EYE_PHASE_DATA) && x.td) ? x.td : x.tn;
  mask_geo_get(c, &x.g);

  if(x.tshow < ((uint32_t)EYE_FEW_SPU << 16))
    x.warn |= EYE_W_FEW_SPU;

  //Codes -> mV at the probe tip
  for(i = 0; i < n; i++)
  {
    int32_t v;
    uint8_t ca = a[i];

    if(((ca == 0) || (ca == 255)) && (i >= g))
      clip = 1;

    v = la[ca];

    if(c->probe == EYE_PROBE_DIFF)
    {
      uint8_t cb = ch2[i];

      if(((cb == 0) || (cb == 255)) && (i >= g))
        clip = 1;

      v -= lut2[cb];
    }

    s->work[i] = (int16_t)((v > 32767) ? 32767 : (v < -32768) ? -32768 : v);
  }

  if(clip)
    x.warn |= EYE_W_CLIPPED;

  //canfd-render auto setup: measure first, so a capture that finds the levels is folded with them (P3: MEASURING with LEVELS
  //is the data rate's turn, after the edges)
  if((c->auto_status & (EYE_AUTO_MEASURING | EYE_AUTO_LEVELS)) == EYE_AUTO_MEASURING)
    auto_measure(s, (c->probe == EYE_PROBE_CH2) ? ch2 : ch1, g, n);

  s->captures++;
  s->seq++;
  s->sample_ps   = sample_ps;
  s->t_shown_q16 = x.tshow;
  s->cap_uis     = 0;
  s->cap_hits    = 0;
  s->cap_scale_pm = EYE_EV_SCALE_START;           //fw 0.4.19: this capture's smallest mask scale

  m = eye_edges(s->work + g, n - g, c->threshold_mv, c->hysteresis_mv, e, EYE_MAX_EDGES, &overflow);
  s->nedges = m;

  for(i = 0; i < m; i++)                          //fw 0.4.15: back onto the record's axis
    e[i].t += (int32_t)(g << 16);

  if(overflow)
    x.warn |= EYE_W_OVERFLOW;

  //canfd-render: no edges is a setup problem only while nothing was folded yet, or when it lasts: at 5 Mb/s most
  //records of a busy bus fall between frames, which said "No edges" next to a PASS before
  if(m < 2)
  {
    s->noedge_run++;

    if(!s->wfm_tested || (s->noedge_run >= EYE_NOEDGE_CAPS))
      x.warn |= EYE_W_NO_EDGES;
  }
  else
    s->noedge_run = 0;

  if(m && x.tn)
  {
    idle = (int64_t)EYE_IDLE_BITS * x.tn;

    for(i = 0; i + 1 < m; i++)
      e[i].cls = eye_classify(e[i + 1].t - e[i].t, x.tn, x.td);

    //Segments between bus-idle gaps
    j0 = 0;
    while(j0 < (int32_t)m)
    {
      int32_t j1 = j0;
      int     started, ended;

      while((j1 + 1 < (int32_t)m) && ((int64_t)(e[j1 + 1].t - e[j1].t) <= idle))
        j1++;

      started = (j0 > 0) || (((int64_t)e[j0].t - ((int64_t)g << 16)) > idle);
      ended   = (j1 < (int32_t)m - 1) || ((((int64_t)n) << 16) - e[j1].t > idle);

      segment(&x, j0, j1, started, ended);
      j0 = j1 + 1;
    }
  }

  //The waveform's verdict, then the run's
  if(s->cap_uis)
  {
    s->wfm_tested++;

    if(s->cap_hits)
      s->wfm_failed++;
  }

  if(s->wfm_tested)
  {
    int fail = (c->criterion == EYE_CRIT_WAVEFORMS) ? (s->wfm_failed > c->fail_limit) :
                                                      ((uint64_t)s->mask_hits + s->limit_hits > c->fail_limit);

    s->verdict = fail ? EYE_V_FAIL : EYE_V_PASS;

    if((fail && (c->flags & EYE_FLAG_STOP_ON_FAIL)) || (c->test_waveforms && (s->wfm_tested >= c->test_waveforms)))
      s->state = EYE_ST_DONE;
  }

  s->warn = x.warn;
  refl_add(s, m, g, n, sample_ps);
  auto_rate_step(s, m, sample_ps);
  level_watch(s, (c->probe == EYE_PROBE_CH2) ? ch2 : ch1, g, n);
  rate_watch(s, m, sample_ps);
  quality_hold(s);
  recw_add(s, &x, g, n);
  ns_step(s, m, g, n);
  lines_add(s, ch1, ch2, lut1, lut2, g, n);
  events_step(s, ch1, ch2, g, n);
  eye_quality_update(s);
  return x.folded;
}

//----------------------------------------------------------------------------------------------------------------------------------
// Results

void eye_result_get(const eye_state *s, eye_result *r)
{
  const eye_cfg *c = &s->cfg;
  uint32_t i, best_len = 0, best_start = 0, run = 0, run_start = 0, bps;
  int32_t  best_open = EYE_HEIGHT_NONE, best_col = -1;

  memset(r, 0, sizeof(*r));
  r->state      = s->state;
  r->verdict    = s->verdict;
  r->phase      = c->phase;
  r->warn       = s->warn;
  r->captures   = s->captures;
  r->wfm_tested = s->wfm_tested;
  r->wfm_failed = s->wfm_failed;
  r->uis_tested = s->uis_tested;
  r->uis_failed = s->uis_failed;
  r->mask_hits  = s->mask_hits;
  r->limit_hits = s->limit_hits;
  r->samples    = s->samples;
  r->edges_used = s->edges_used;
  r->runs       = s->runs;
  r->sample_ps  = s->sample_ps;

  bps = ((c->phase == EYE_PHASE_DATA) && (c->data_bps > c->nominal_bps)) ? c->data_bps : c->nominal_bps;
  r->ui_ps = bps ? (uint32_t)eye_div_round(1000000000000ll, bps) : 0;

  r->rate_ppm = s->ppm_n ? (int32_t)eye_div_round(s->ppm_sum, s->ppm_n) : 0;

  if(s->tie_n)
  {
    r->tie_rms_ps = (uint32_t)eye_isqrt64(s->tie_sq / s->tie_n);
    r->tie_pp_ps  = (uint32_t)((int64_t)s->tie_max - s->tie_min);
  }

  //Eye height: the best vertical opening over the phase columns
  for(i = 0; i < EYE_UI_COLS; i++)
  {
    const eye_col *cs = &s->cols[i];

    if((cs->min_hi != 32767) && (cs->max_lo != -32768) && ((int32_t)cs->min_hi - cs->max_lo > best_open))
    {
      best_open = (int32_t)cs->min_hi - cs->max_lo;
      best_col  = (int32_t)i;
    }
  }

  r->eye_height_mv = (int16_t)((best_open > 32767) ? 32767 : best_open);
  r->centre_pm     = (best_col >= 0) ? (uint16_t)(((2 * (uint32_t)best_col + 1) * 1000) / (2 * EYE_UI_COLS)) : EYE_PM_NONE;

  //Sample-point window: the longest run of columns with at most sp_tol_ppm of their samples in the band. A column
  //without samples (a capture's samples sit at T fixed phases when the bit is near a multiple of the sample period)
  //does not break a run but a run starts and ends at columns with samples.
  for(i = 0; i < EYE_UI_COLS; i++)
  {
    const eye_col *cs = &s->cols[i];

    if(cs->total && ((uint64_t)cs->band * 1000000u > (uint64_t)cs->total * c->sp_tol_ppm))
      run = 0;
    else if(cs->total)
    {
      if(!run)
        run_start = i;
      run = i - run_start + 1;

      if(run > best_len)
      {
        best_len   = run;
        best_start = run_start;
      }
    }
  }

  r->sp_cfg_pm = eye_cfg_sp_pm(c);

  if(best_len)
  {
    int32_t lo, hi, rec;

    r->sp_lo_pm     = (uint16_t)((best_start * 1000) / EYE_UI_COLS);
    r->sp_hi_pm     = (uint16_t)(((best_start + best_len) * 1000) / EYE_UI_COLS);
    r->eye_width_pm = (uint16_t)(r->sp_hi_pm - r->sp_lo_pm);

    lo  = r->sp_lo_pm + 50;
    hi  = r->sp_hi_pm - 50;
    rec = r->sp_cfg_pm;

    if(lo > hi)
      rec = (r->sp_lo_pm + r->sp_hi_pm) / 2;
    else if(rec < lo)
      rec = lo;
    else if(rec > hi)
      rec = hi;

    r->sp_rec_pm = (uint16_t)rec;
  }
  else
  {
    r->sp_lo_pm  = EYE_PM_NONE;
    r->sp_hi_pm  = EYE_PM_NONE;
    r->sp_rec_pm = EYE_PM_NONE;
  }

  {
    uint64_t spu = ((uint64_t)s->t_shown_q16 * 10) >> 16;

    r->spu_x10 = (uint16_t)((spu > 65535) ? 65535 : spu);
  }

  r->map_w   = EYE_W;
  r->map_h   = EYE_H;
  r->map_max = s->map_max;
  r->seq     = s->seq;
}

void eye_result_pack(const eye_result *r, uint8_t *p)
{
  memset(p, 0, EYE_RESULT_LEN);
  p[0] = r->state;
  p[1] = r->verdict;
  p[2] = r->phase;
  p[3] = r->warn;
  put32(p + 4, r->captures);
  put32(p + 8, r->wfm_tested);
  put32(p + 12, r->wfm_failed);
  put32(p + 16, r->uis_tested);
  put32(p + 20, r->uis_failed);
  put32(p + 24, r->mask_hits);
  put32(p + 28, r->limit_hits);
  put32(p + 32, (uint32_t)r->samples);
  put32(p + 36, (uint32_t)(r->samples >> 32));
  put32(p + 40, r->edges_used);
  put32(p + 44, r->runs);
  put32(p + 48, r->sample_ps);
  put32(p + 52, r->ui_ps);
  put32(p + 56, (uint32_t)r->rate_ppm);
  put32(p + 60, r->tie_rms_ps);
  put32(p + 64, r->tie_pp_ps);
  put16(p + 68, (uint16_t)r->eye_height_mv);
  put16(p + 70, r->eye_width_pm);
  put16(p + 72, r->sp_lo_pm);
  put16(p + 74, r->sp_hi_pm);
  put16(p + 76, r->sp_rec_pm);
  put16(p + 78, r->sp_cfg_pm);
  put16(p + 80, r->centre_pm);
  put16(p + 82, r->spu_x10);
  put16(p + 84, r->map_w);
  put16(p + 86, r->map_h);
  put32(p + 88, r->map_max);
  put32(p + 92, r->seq);
}

//----------------------------------------------------------------------------------------------------------------------------------
// fw 0.4.13: signal quality (eye_core.h EYE_QM_*, docs/plans/canfd-eye-render.md section 18). Display only.

//The criteria, one row per metric: good, warn, good at EYE_Q_RELAX_BPS and above, hysteresis (all in the metric's unit). A
//value at or beyond `good` is GOOD, at or beyond `warn` WARN, else BAD; TIE is the one where lower is better. These are
//proposals ("recommended, unverified"): the 8 Mb/s width of 0.75 UI is the owner's, the others are the author's from the real
//2 / 8 Mb/s captures of the bench (section 18) and no standard's.
typedef struct
{
  int16_t good, warn, good_fast, hyst;
} qcrit_row;

static const qcrit_row qcrit_table[EYE_QM_N] =
{
  {  20,   0,  20,  3 },       //EYE_QM_MARGIN: % of the mask; below 0 there are hits
  { 800, 600, 750, 20 },       //EYE_QM_WIDTH: per mille of the UI
  { 700, 500, 700, 30 },       //EYE_QM_HEIGHT: per mille of the swing
  { 200, 350, 200, 20 },       //EYE_QM_TIE: peak to peak, per mille of the UI (lower is better)
};

void eye_qcrit_default(uint8_t metric, uint32_t bps, int16_t *good, int16_t *warn)
{
  const qcrit_row *r = &qcrit_table[(metric < EYE_QM_N) ? metric : 0];

  *good = (bps >= EYE_Q_RELAX_BPS) ? r->good_fast : r->good;
  *warn = r->warn;
}

static uint32_t shown_bps(const eye_cfg *c)
{
  return ((c->phase == EYE_PHASE_DATA) && (c->data_bps > c->nominal_bps)) ? c->data_bps : c->nominal_bps;
}

void eye_qcrit_get(const eye_state *s, uint8_t metric, int16_t *good, int16_t *warn)
{
  if(metric >= EYE_QM_N)
    metric = 0;

  if(s->q_hand & (1u << metric))
  {
    *good = s->q_crit[metric][0];
    *warn = s->q_crit[metric][1];
  }
  else
    eye_qcrit_default(metric, shown_bps(&s->cfg), good, warn);
}

//-1 valid, else the SET_QUALITY body offset of the first bad field (2 the metric, 4 good, 6 warn)
int eye_qcrit_check(uint8_t metric, int32_t good, int32_t warn)
{
  static const int16_t lo[EYE_QM_N] = { -100, 0, -1000, 0 }, hi[EYE_QM_N] = { 300, 1000, 1000, 2000 };

  if(metric >= EYE_QM_N)
    return 2;
  if((good < lo[metric]) || (good > hi[metric]))
    return 4;
  if((warn < lo[metric]) || (warn > hi[metric]))
    return 6;
  if((metric == EYE_QM_TIE) ? (good >= warn) : (good <= warn))
    return 4;

  return -1;
}

void eye_qcrit_set(eye_state *s, uint8_t metric, int16_t good, int16_t warn)
{
  if(metric >= EYE_QM_N)
    return;

  s->q_crit[metric][0] = good;
  s->q_crit[metric][1] = warn;
  s->q_hand |= (uint8_t)(1u << metric);
}

void eye_qcrit_defaults(eye_state *s)
{
  s->q_hand = 0;
  memset(s->q_crit, 0, sizeof(s->q_crit));
}

//One metric, higher is better (TIE is passed negated): GOOD at or above `good`, WARN at or above `warn`, else BAD. Against the
//last grade `prev` a better grade needs the value `hyst` beyond the limit it crosses; a worse one is taken at once.
uint8_t eye_qgrade(int32_t v, int32_t good, int32_t warn, int32_t hyst, uint8_t prev)
{
  uint8_t raw = (v >= good) ? EYE_Q_GOOD : (v >= warn) ? EYE_Q_WARN : EYE_Q_BAD, strict, r;

  if((prev == EYE_Q_NONE) || (raw >= prev))
    return raw;

  strict = (v >= good + hyst) ? EYE_Q_GOOD : (v >= warn + hyst) ? EYE_Q_WARN : EYE_Q_BAD;
  r      = (strict > raw) ? strict : raw;
  return (r > prev) ? prev : r;
}

//fw 0.4.14: a clip warning of a capture keeps the gate shut for EYE_Q_GATE_HOLD captures; the rate-fit warning counts the captures in a row
//that have it (one odd run in a good bus is no mismatch; EYE_Q_GATE_RATE_N in a row is). Once per capture, before the evaluation: the
//evaluation itself may run again on a settings change
static void quality_hold(eye_state *s)
{
  if(s->warn & EYE_W_CLIPPED)
    s->q_hold[0] = EYE_Q_GATE_HOLD;
  else if(s->q_hold[0])
    s->q_hold[0]--;

  if(s->warn & EYE_W_RATE)
  {
    if(s->q_hold[1] < 255)
      s->q_hold[1]++;
  }
  else
    s->q_hold[1] = 0;
}

//fw 0.4.14: the validity gate. A grade says something about the signal only when the measurement is sound: the levels are known, the
//rate fits, nothing is clipped, enough was folded. Else the badge says why (COLLECTING: wait; N/A: fix the setup) instead of a grade
//that would read as a bad signal for what is a setup problem. The order is the order of the reasons a person would fix first.
static uint8_t quality_gate(const eye_state *s)
{
  const eye_cfg *c = &s->cfg;
  int            data_view = (c->phase == EYE_PHASE_DATA) && (c->data_bps > c->nominal_bps);

  if(s->ns_closed)                                //fw 0.4.19: nothing to judge: first, whatever else the setup says
    return EYE_QG_NOSIG;

  if((c->auto_status & (EYE_AUTO_MEASURING | EYE_AUTO_LEVELS)) == EYE_AUTO_MEASURING)
    return EYE_QG_AUTO;

  if(s->watch_cool || s->lvw_cool)
    return EYE_QG_COOL;

  if(s->q_hold[0])
    return EYE_QG_CLIP;

  if(data_view && (c->auto_status & EYE_AUTO_RATE_FAIL))
    return (s->rate_why == EYE_RATE_WHY_FEW) ? EYE_QG_NODATA : EYE_QG_RATE;

  if(s->q_hold[1] >= EYE_Q_GATE_RATE_N)
    return EYE_QG_RATE;

  if((s->wfm_tested < EYE_Q_GATE_WFM) || (s->tie_n < EYE_Q_MIN_TIE_N))
    return EYE_QG_FEW;

  return EYE_QG_OK;
}

//fw 0.4.19: the no-signal gate (eye_core.h EYE_NS_*, plan section 24). A capture has a signal when it holds at least 2 edges and its
//excursion (max - min of the probe's mV, the guard samples left out) reaches the swing floor; EYE_NS_CLOSE captures without one in a row shut
//the gate, the first with one opens it. ns_edge flags the capture that shut it after a signal was seen (an event).
static void ns_step(eye_state *s, uint32_t m, uint32_t g, uint32_t n)
{
  const int16_t *v = s->work;
  int32_t        floor_mv = (s->cfg.probe == EYE_PROBE_DIFF) ? EYE_NS_SWING_DIFF_MV : EYE_NS_SWING_SE_MV, vmin = 0x7FFFFFFF, vmax = -0x7FFFFFFF - 1;
  uint32_t       i;
  int            sig;

  for(i = g; i < n; i++)
  {
    if(v[i] < vmin)
      vmin = v[i];

    if(v[i] > vmax)
      vmax = v[i];
  }

  sig = (m >= 2) && (n > g) && (vmax - vmin >= floor_mv);
  s->ns_edge = 0;

  if(sig)
  {
    s->ns_run = 0;
    s->ns_seen = 1;
    s->ns_closed = 0;
    return;
  }

  if(s->ns_run < 255)
    s->ns_run++;

  if((s->ns_run >= EYE_NS_CLOSE) && !s->ns_closed)
  {
    s->ns_closed = 1;
    s->ns_edge = s->ns_seen ? 1 : 0;
  }
}

//fw 0.4.19: CAN_H (CH1) and CAN_L (CH2) in mV and the common mode, per state of VDiff (differential probe only; eye_core.h EYE_LN_*). A run of
//samples in one state counts without a guard (a quarter shown bit, at least EYE_LN_GUARD_MIN samples) at either end, which leaves the edges and
//the ringing after them out; a sample at an ADC end code (0 / 255) on either channel is left out too. This capture's sums per state are kept for
//the event log.
static void ln_floor_bin(int32_t v, int32_t den, uint32_t *h)
{
  int64_t b = eye_floor_div(v, den);

  if(b < 0)
    b = 0;

  if(b > EYE_LN_BINS - 1)
    b = EYE_LN_BINS - 1;

  h[b]++;
}

static void lines_add(eye_state *s, const uint8_t *ch1, const uint8_t *ch2, const int16_t *lut1, const int16_t *lut2, uint32_t g, uint32_t n)
{
  const int16_t *v = s->work;
  uint32_t       bps = shown_bps(&s->cfg), a, b, i, w;
  uint64_t       ui_ps;

  memset(s->ln_cap_n, 0, sizeof(s->ln_cap_n));
  memset(s->ln_cap_sh, 0, sizeof(s->ln_cap_sh));
  memset(s->ln_cap_sl, 0, sizeof(s->ln_cap_sl));
  memset(s->ln_cap_ss, 0, sizeof(s->ln_cap_ss));

  if((s->cfg.probe != EYE_PROBE_DIFF) || !bps || !s->sample_ps || (n < g + 2))
    return;

  ui_ps = (uint64_t)eye_div_round(1000000000000ll, bps);
  w     = (uint32_t)((ui_ps / 4) / s->sample_ps);

  if(w < EYE_LN_GUARD_MIN)
    w = EYE_LN_GUARD_MIN;

  a = g;
  while(a < n)
  {
    int32_t  x = v[a];
    uint8_t  st = (x >= EYE_LN_DOM_MV) ? 1 : ((x <= EYE_LN_REC_HI_MV) && (x >= EYE_LN_REC_LO_MV)) ? 2 : (x <= EYE_LN_NEG_MV) ? 3 : 0;
    uint32_t cn = 0;
    int64_t  csh = 0, csl = 0, css = 0;
    eye_ln  *l = (st == 1) ? &s->ln[EYE_LN_DOM] : &s->ln[EYE_LN_REC];

    b = a + 1;
    while(b < n)
    {
      int32_t y = v[b];
      uint8_t sy = (y >= EYE_LN_DOM_MV) ? 1 : ((y <= EYE_LN_REC_HI_MV) && (y >= EYE_LN_REC_LO_MV)) ? 2 : (y <= EYE_LN_NEG_MV) ? 3 : 0;

      if(sy != st)
        break;

      b++;
    }

    if(st && (b - a > 2 * w))
    {
      if(st == 3)
        s->ln_swap += (b - w) - (a + w);
      else
      {
        for(i = a + w; i < b - w; i++)
        {
          uint8_t c1 = ch1[i], c2 = ch2[i];
          int32_t h, lo, sm;

          if((c1 == 0) || (c1 == 255) || (c2 == 0) || (c2 == 255))
            continue;

          h  = lut1[c1];
          lo = lut2[c2];
          sm = h + lo;
          l->n++;
          l->sh += h;
          l->sl += lo;
          l->ss += sm;
          cn++;
          csh += h;
          csl += lo;
          css += sm;

          if(h < l->hmin)  l->hmin = h;
          if(h > l->hmax)  l->hmax = h;
          if(lo < l->lmin) l->lmin = lo;
          if(lo > l->lmax) l->lmax = lo;
          if(sm < l->smin) l->smin = sm;
          if(sm > l->smax) l->smax = sm;

          ln_floor_bin(h, EYE_LN_BIN_MV, l->hh);
          ln_floor_bin(lo, EYE_LN_BIN_MV, l->hl);
          ln_floor_bin(sm, 2 * EYE_LN_BIN_MV, l->hs);
        }

        if(cn)
        {
          uint32_t k = (st == 1) ? EYE_LN_DOM : EYE_LN_REC;

          s->ln_cap_n[k]  += cn;
          s->ln_cap_sh[k] += csh;
          s->ln_cap_sl[k] += csl;
          s->ln_cap_ss[k] += css;
        }
      }
    }

    a = b;
  }
}

//fw 0.4.19: the event log. A capture is logged when it holds mask hits, shut the no-signal gate after a signal was seen, or moved the dominant
//differential / a common mode by EYE_EV_STEP_MV or more from the reference (everything counted before it; needs EYE_EV_REF_N reference and
//EYE_EV_CAP_N own settled samples). Only while the gate is ok or still collecting (a hit during Auto setup, a re-measure, a clip or a wrong
//rate is not a bus event). The ring keeps EYE_EV_N, newest first; the worst capture (most hits) keeps its raw record. Information only.
static void events_step(eye_state *s, const uint8_t *ch1, const uint8_t *ch2, uint32_t g, uint32_t n)
{
  uint8_t  gate, log_ok, kind;
  uint32_t dn = s->ln_cap_n[EYE_LN_DOM], rn = s->ln_cap_n[EYE_LN_REC];
  int      dv = (dn >= EYE_EV_CAP_N), rv = (rn >= EYE_EV_CAP_N);
  int32_t  dd_c = 0, rd_c = 0, dc_c = 0, rc_c = 0;

  (void)g;

  if(!s->ev_t0_set)                               //the capture's own Auto setup may have cleared the counters after the first look
  {
    s->ev_t0     = s->now_ms;
    s->ev_t0_set = 1;
  }

  gate   = quality_gate(s);
  log_ok = (gate == EYE_QG_OK) || (gate == EYE_QG_FEW);
  kind   = (log_ok && s->cap_hits) ? EYE_EV_HITS : 0;

  if(s->ns_edge)
    kind |= EYE_EV_NOSIG;

  if(dv)
  {
    dd_c = (int32_t)eye_div_round(s->ln_cap_sh[EYE_LN_DOM] - s->ln_cap_sl[EYE_LN_DOM], dn);
    dc_c = (int32_t)eye_div_round(s->ln_cap_ss[EYE_LN_DOM], 2 * (int64_t)dn);
  }

  if(rv)
  {
    rd_c = (int32_t)eye_div_round(s->ln_cap_sh[EYE_LN_REC] - s->ln_cap_sl[EYE_LN_REC], rn);
    rc_c = (int32_t)eye_div_round(s->ln_cap_ss[EYE_LN_REC], 2 * (int64_t)rn);
  }

  if(log_ok)
  {
    uint32_t k;

    for(k = 0; k < 2; k++)
    {
      uint32_t idx = (k == 0) ? EYE_LN_DOM : EYE_LN_REC;
      const eye_ln *a = &s->ln[idx];
      uint32_t cn = s->ln_cap_n[idx], ref_n = a->n - cn;
      int32_t  cd = (k == 0) ? dd_c : rd_c, cc = (k == 0) ? dc_c : rc_c;

      if((cn >= EYE_EV_CAP_N) && (ref_n >= EYE_EV_REF_N))
      {
        int32_t rd = (int32_t)eye_div_round((a->sh - s->ln_cap_sh[idx]) - (a->sl - s->ln_cap_sl[idx]), ref_n);
        int32_t rc = (int32_t)eye_div_round(a->ss - s->ln_cap_ss[idx], 2 * (int64_t)ref_n);

        if((abs(cd - rd) >= EYE_EV_STEP_MV) || (abs(cc - rc) >= EYE_EV_STEP_MV))
          kind |= EYE_EV_LEVEL;
      }
    }
  }

  if(kind)
  {
    eye_event ev;

    memset(&ev, 0, sizeof(ev));

    if((s->cfg.mask_shape != EYE_MASK_OFF) && s->cap_uis)
    {
      ev.valid     |= EYE_EV_V_MARGIN;
      ev.margin_pct = (int16_t)eye_div_round((int32_t)s->cap_scale_pm - 1000, 10);
    }

    ev.dom_mv = (int16_t)dd_c;
    ev.rec_mv = (int16_t)rd_c;

    if(dv)
    {
      ev.valid |= EYE_EV_V_DOM | EYE_EV_V_CM;
      ev.cm_mv  = (int16_t)dc_c;
    }

    if(rv)
    {
      ev.valid |= EYE_EV_V_REC;

      if(!dv)
      {
        ev.valid |= EYE_EV_V_CM;
        ev.cm_mv  = (int16_t)rc_c;
      }
    }

    s->ev_now_ms = s->now_ms - s->ev_t0;
    ev.t_ms      = s->ev_now_ms;
    ev.capture   = s->captures;
    ev.hits      = s->cap_hits;
    ev.kind      = kind;
    memmove(&s->ev_ring[1], &s->ev_ring[0], (EYE_EV_N - 1) * sizeof(eye_event));
    s->ev_ring[0] = ev;

    if(s->ev_count < EYE_EV_N)
      s->ev_count++;

    if(!s->ev_total)
      s->ev_first_ms = s->ev_now_ms;

    s->ev_last_ms = s->ev_now_ms;
    s->ev_total++;
  }

  s->ev_now_ms = s->now_ms - s->ev_t0;

  if(log_ok && s->cap_hits && (!s->wr_valid || (s->cap_hits > s->wr_hits)))
  {
    s->wr_valid   = 1;
    s->wr_n       = (uint16_t)n;
    s->wr_hits    = s->cap_hits;
    s->wr_capture = s->captures;
    s->wr_ps      = s->sample_ps;
    s->wr_t_ms    = s->ev_now_ms;
    memcpy(s->wr_ch[0], ch1, n);
    memcpy(s->wr_ch[1], ch2, n);
  }
}

int eye_event_get(const eye_state *s, uint32_t k, eye_event *e)
{
  if(k >= s->ev_count)
    return 0;

  *e = s->ev_ring[k];
  return 1;
}

const uint8_t *eye_worst_record(const eye_state *s, uint32_t ch, uint32_t *n)
{
  if(!s->wr_valid || (ch > 1))
    return NULL;

  if(n)
    *n = s->wr_n;

  return s->wr_ch[ch];
}

//fw 0.4.17, bit recovery since fw 0.4.19: the ISO 11898-2:2016 recessive bit width tBit(Bus), information only (eye_core.h EYE_RW_*, plan sections 22
//and 24). Which recessive runs are single bits is told by the engine's own bit recovery, not by the measured width: a falling edge and the rising
//edge next to it, both on the run's bit grid (use), one bit apart (k1, set by run_fold). Around such a pair the width is VDiff from the falling
//crossing of EYE_RW_LO_MV (after it was at or above EYE_RW_HI_MV: armed) to the next rising crossing of EYE_RW_HI_MV, both interpolated linearly
//(Q16 samples, integer only), searched from half a shown bit before the falling edge to the rising edge (the falling 0.5 V crossing comes after
//the edge's threshold crossing on a long line) and the next rising crossing up to half a bit past it. A pulse whose VDiff never fell to
//EYE_RW_LO_MV between the two edges is counted in rw_nr (did not reach recessive) and has no width. A pulse that touches an edge the ACK
//edge filter dropped in this capture is not counted (the receivers' ACK edge is off the data grid by the loop delay). Differential probe only.
//Every capture adds its pulses; the validity gate (quality_gate) decides what is shown (recw_fill). Never touches a counter, the map, the
//verdict or a grade.
static void recw_add(eye_state *s, const cap_ctx *x, uint32_t g, uint32_t n)
{
  const eye_cfg  *c = &s->cfg;
  const int16_t  *v = s->work;
  const eye_edge *e = s->edges;
  uint32_t        bps = shown_bps(c), j;
  int64_t         margin, half;
  int32_t         lo = EYE_RW_LO_MV, hi = EYE_RW_HI_MV;

  if((c->probe != EYE_PROBE_DIFF) || !bps || !s->sample_ps || (n < g + 2) || x->rw_ack_over)
    return;

  margin = (int64_t)((((uint64_t)EYE_RW_ACK_MARGIN_PS) << 16) / s->sample_ps);
  half   = (int64_t)(s->t_shown_q16 >> 1);

  for(j = 1; j < s->nedges; j++)
  {
    int64_t  ts, te, f = 0, r = 0, w, kf, d;
    int64_t  sa, sb, a0, a1, a2, k;
    int32_t  a, b, vmin;
    int      armed, found, touched = 0;
    uint32_t t;

    if(!(e[j].k1 && e[j].use && e[j - 1].use && (e[j].pol == 1) && (e[j - 1].pol == 0)))
      continue;

    ts = e[j - 1].t;
    te = e[j].t;

    //not reached: the lowest sample between the two edges stays above EYE_RW_LO_MV
    sa = (ts + 65535) >> 16;
    if(sa < (int64_t)g)
      sa = g;
    sb = te >> 16;
    if(sb > (int64_t)n - 1)
      sb = (int64_t)n - 1;

    if(sa <= sb)
    {
      vmin = 0x7FFFFFFF;
      for(k = sa; k <= sb; k++)
        if(v[k] < vmin)
          vmin = v[k];

      if(vmin > lo)
      {
        s->rw_nr++;
        continue;
      }
    }

    d  = ts - half;
    a0 = (d < 0) ? 0 : (d >> 16);
    if(a0 < (int64_t)g)
      a0 = g;
    a1 = (te >> 16) + 1;
    if(a1 > (int64_t)n - 1)
      a1 = (int64_t)n - 1;

    armed = (v[a0] >= hi);
    found = 0;
    for(k = a0 + 1; k <= a1; k++)
    {
      if(armed && (v[k - 1] > lo) && (lo >= v[k]))
      {
        a = v[k - 1];
        b = v[k];
        f = ((k - 1) << 16) + ((((int64_t)(a - lo)) << 16) / (a - b));
        found = 1;
        break;
      }

      if(v[k] >= hi)
        armed = 1;
    }

    if(!found)
      continue;

    kf = f >> 16;
    a2 = ((te + half) >> 16) + 1;
    if(a2 > (int64_t)n - 1)
      a2 = (int64_t)n - 1;

    found = 0;
    for(k = kf + 1; k <= a2; k++)
      if((v[k - 1] < hi) && (hi <= v[k]))
      {
        a = v[k - 1];
        b = v[k];
        r = ((k - 1) << 16) + ((((int64_t)(hi - a)) << 16) / (b - a));
        found = 1;
        break;
      }

    if(!found)
      continue;

    w = (((r - f) * (int64_t)s->sample_ps) + 32768) >> 16;     //ps

    for(t = 0; t < x->rw_ack_n; t++)
      if(((int64_t)x->rw_ack_t[t] + margin >= f) && ((int64_t)x->rw_ack_t[t] <= r + margin))
        touched = 1;

    if(touched)
      continue;

    s->rw_n++;
    s->rw_sum += (uint64_t)w;

    if((uint32_t)w < s->rw_min)
      s->rw_min = (uint32_t)w;

    if((uint32_t)w > s->rw_max)
      s->rw_max = (uint32_t)w;
  }
}

//The recessive bit width of the quality body: the state (collecting / ok / n/a and why), the accumulated numbers, and the ISO table of the
//shown rate (Table 13 within 2 % of 2 Mbit/s, Table 14 within 2 % of 5 Mbit/s; none elsewhere) with the comparison of the mean and of the
//smallest / largest pulse against it. q->gate must be current.
static void recw_fill(const eye_state *s, eye_quality *q)
{
  const eye_cfg *c = &s->cfg;
  uint32_t       bps = shown_bps(c);
  uint64_t       lo, hi;

  q->rw_state = EYE_RW_ST_COLLECT;
  q->rw_reason = EYE_RW_R_NONE;
  q->rw_table = EYE_RW_T_NONE;
  q->rw_cmp = 0;
  q->rw_n = q->rw_min_ps = q->rw_mean_ps = q->rw_max_ps = 0;
  q->rw_lo_ns = q->rw_hi_ns = 0;
  q->rw_ui_ps = bps ? (uint32_t)eye_div_round(1000000000000ll, bps) : 0;

  if(c->probe != EYE_PROBE_DIFF)
  {
    q->rw_state  = EYE_RW_ST_NA;
    q->rw_reason = EYE_RW_R_SINGLE;
    return;
  }

  q->rw_n = s->rw_n;

  if(s->rw_n)
  {
    q->rw_min_ps  = s->rw_min;
    q->rw_max_ps  = s->rw_max;
    q->rw_mean_ps = (uint32_t)((s->rw_sum + s->rw_n / 2) / s->rw_n);
  }

  if((bps >= 2000000 - 2000000 / 100 * EYE_RW_TOL_PCT) && (bps <= 2000000 + 2000000 / 100 * EYE_RW_TOL_PCT))
  {
    q->rw_table = EYE_RW_T_13;
    q->rw_lo_ns = 435;
    q->rw_hi_ns = 530;
  }
  else if((bps >= 5000000 - 5000000 / 100 * EYE_RW_TOL_PCT) && (bps <= 5000000 + 5000000 / 100 * EYE_RW_TOL_PCT))
  {
    q->rw_table = EYE_RW_T_14;
    q->rw_lo_ns = 155;
    q->rw_hi_ns = 210;
  }

  if(q->rw_table && s->rw_n)
  {
    lo = (uint64_t)q->rw_lo_ns * 1000;
    hi = (uint64_t)q->rw_hi_ns * 1000;

    if((q->rw_mean_ps >= lo) && (q->rw_mean_ps <= hi))
      q->rw_cmp |= EYE_RW_C_MEAN;

    if((q->rw_min_ps >= lo) && (q->rw_max_ps <= hi))
      q->rw_cmp |= EYE_RW_C_RANGE;
  }

  if(q->gate != EYE_QG_OK)
  {
    q->rw_state  = ((q->gate == EYE_QG_FEW) || (q->gate == EYE_QG_AUTO) || (q->gate == EYE_QG_COOL)) ? EYE_RW_ST_COLLECT : EYE_RW_ST_NA;
    q->rw_reason = EYE_RW_R_GATE;
  }
  else if(s->rw_n < EYE_RW_MIN_N)
    q->rw_reason = EYE_RW_R_FEW;
  else
    q->rw_state = EYE_RW_ST_OK;
}

//fw 0.4.16: the reference margins (never graded): horizontal (per mille of the UI), vertical (mV), and the mask scale at which 0.1 % of the
//folded samples hit (% of the mask; bins of 1 %, the upper edge of the first bin where the hits reach a thousandth, +100 when they do not
//reach it below twice the mask; needs EYE_Q_RATE01_MIN_N samples)
static void quality_ref_margins(const eye_state *s, eye_quality *q)
{
  mask_geo g;

  mask_geo_get(&s->cfg, &g);

  if(s->q_hw_q16 != 0x7FFFFFFF)
  {
    int32_t v = (int32_t)eye_div_round(((int64_t)s->q_hw_q16 - g.w) * 1000, 65536);

    q->hmargin_pm = (int16_t)((v > 32767) ? 32767 : (v < -32768) ? -32768 : v);
    q->valid     |= EYE_QV_HMARGIN;
  }

  if(s->q_hh_mv != 0x7FFFFFFF)
  {
    int32_t v = s->q_hh_mv - g.h;

    q->vmargin_mv = (int16_t)((v > 32767) ? 32767 : (v < -32768) ? -32768 : v);
    q->valid     |= EYE_QV_VMARGIN;
  }

  if(s->q_hist_n >= EYE_Q_RATE01_MIN_N)
  {
    uint64_t cum = 0;
    uint32_t b;
    int32_t  pct = 100;

    for(b = 0; b < EYE_Q_HIST_BINS; b++)
    {
      cum += s->q_hist[b];

      if(cum * 1000 >= s->q_hist_n)
      {
        pct = (int32_t)((b + 1) * EYE_Q_HIST_BIN_PM / 10) - 100;
        break;
      }
    }

    q->rate01_pct = (int8_t)pct;
    q->valid     |= EYE_QV_RATE01;
  }
}

//The pct-th percentile of a 20 mV histogram: the centre of the first bin where the count reaches pct % of n
static int16_t ln_pct(const uint32_t *h, uint32_t n, uint32_t pct)
{
  uint64_t cum = 0;
  uint32_t b;

  for(b = 0; b < EYE_LN_BINS; b++)
  {
    cum += h[b];

    if(cum * 100 >= (uint64_t)n * pct)
      break;
  }

  if(b >= EYE_LN_BINS)
    b = 0;

  return (int16_t)(b * EYE_LN_BIN_MV + EYE_LN_BIN_MV / 2);
}

static int16_t clamp16(int64_t v)
{
  return (int16_t)((v > 32767) ? 32767 : (v < -32768) ? -32768 : v);
}

//fw 0.4.19, lines_fill: the quality body's line levels (information only): the state, per state the mean / min / max / p5 / p95 of CAN_H, CAN_L and
//the common mode, and which means lie outside the ISO 11898-2:2016 ranges (EYE_LN_TOL_MV tolerance)
static void lines_fill(const eye_state *s, eye_quality *q)
{
  uint32_t idx, j;
  int32_t  t = EYE_LN_TOL_MV;

  q->ln_state  = EYE_LN_ST_COLLECT;
  q->ln_reason = EYE_LN_R_FEW;
  q->ln_valid  = 0;
  q->ln_out    = 0;
  q->ln_n[0]   = s->ln[EYE_LN_REC].n;
  q->ln_n[1]   = s->ln[EYE_LN_DOM].n;
  q->ln_swap   = s->ln_swap;
  memset(q->ln, 0, sizeof(q->ln));

  if(s->cfg.probe != EYE_PROBE_DIFF)
  {
    q->ln_state  = EYE_LN_ST_NA;
    q->ln_reason = EYE_LN_R_SINGLE;
    return;
  }

  for(idx = 0; idx < 2; idx++)
  {
    const eye_ln *a = &s->ln[idx];
    int16_t      *row = q->ln[idx];

    if(a->n < EYE_LN_MIN_N)
      continue;

    q->ln_valid |= (uint8_t)(1u << idx);

    for(j = 0; j < 3; j++)
    {
      int64_t        sm = (j == 0) ? a->sh : (j == 1) ? a->sl : a->ss;
      int32_t        mn = (j == 0) ? a->hmin : (j == 1) ? a->lmin : a->smin;
      int32_t        mx = (j == 0) ? a->hmax : (j == 1) ? a->lmax : a->smax;
      const uint32_t *hist = (j == 0) ? a->hh : (j == 1) ? a->hl : a->hs;
      int64_t        den = (j == 2) ? 2 : 1;

      row[5 * j + EYE_LN_F_MEAN] = clamp16(eye_div_round(sm, (int64_t)a->n * den));
      row[5 * j + EYE_LN_F_MIN]  = clamp16(eye_div_round(mn, den));
      row[5 * j + EYE_LN_F_MAX]  = clamp16(eye_div_round(mx, den));
      row[5 * j + EYE_LN_F_P5]   = ln_pct(hist, a->n, 5);
      row[5 * j + EYE_LN_F_P95]  = ln_pct(hist, a->n, 95);
    }
  }

  if(q->ln_valid)
  {
    q->ln_state  = EYE_LN_ST_OK;
    q->ln_reason = EYE_LN_R_NONE;
  }

  if(q->ln_valid & EYE_LN_V_REC)
  {
    const int16_t *r = q->ln[EYE_LN_REC];

    if((r[EYE_LN_LINE_H + EYE_LN_F_MEAN] < EYE_LN_ISO_REC_LO - t) || (r[EYE_LN_LINE_H + EYE_LN_F_MEAN] > EYE_LN_ISO_REC_HI + t))
      q->ln_out |= EYE_LN_OUT_H_REC;

    if((r[EYE_LN_LINE_L + EYE_LN_F_MEAN] < EYE_LN_ISO_REC_LO - t) || (r[EYE_LN_LINE_L + EYE_LN_F_MEAN] > EYE_LN_ISO_REC_HI + t))
      q->ln_out |= EYE_LN_OUT_L_REC;
  }

  if(q->ln_valid & EYE_LN_V_DOM)
  {
    const int16_t *r = q->ln[EYE_LN_DOM];

    if((r[EYE_LN_LINE_H + EYE_LN_F_MEAN] < EYE_LN_ISO_HDOM_LO - t) || (r[EYE_LN_LINE_H + EYE_LN_F_MEAN] > EYE_LN_ISO_HDOM_HI + t))
      q->ln_out |= EYE_LN_OUT_H_DOM;

    if((r[EYE_LN_LINE_L + EYE_LN_F_MEAN] < EYE_LN_ISO_LDOM_LO - t) || (r[EYE_LN_LINE_L + EYE_LN_F_MEAN] > EYE_LN_ISO_LDOM_HI + t))
      q->ln_out |= EYE_LN_OUT_L_DOM;
  }
}

static void events_fill(const eye_state *s, eye_quality *q)
{
  q->ev_total    = s->ev_total;
  q->ev_first_ms = s->ev_first_ms;
  q->ev_last_ms  = s->ev_last_ms;
  q->ev_now_ms   = s->ev_now_ms;
  q->ev_count    = s->ev_count;
  q->wr_valid    = s->wr_valid;
  q->wr_n        = s->wr_valid ? s->wr_n : 0;
  q->wr_hits     = s->wr_valid ? s->wr_hits : 0;
  q->wr_capture  = s->wr_valid ? s->wr_capture : 0;
  q->wr_ps       = s->wr_valid ? s->wr_ps : 0;
  q->wr_t_ms     = s->wr_valid ? s->wr_t_ms : 0;
}

//fw 0.4.19: the install-check hints (eye_core.h EYE_HINT_*, plan section 24): pointers, never a verdict; most severe first (the order of the codes),
//at most EYE_HINT_MAX. Uses the gate, the line statistics, the edge shape Rec -> Dom and the event count of the quality body.
uint8_t eye_hints(const eye_quality *q, const eye_refl *r, uint8_t *out)
{
  uint8_t  fired[EYE_HINT_N] = { 0 };
  uint32_t k, cnt = 0;

  if(q->gate == EYE_QG_NOSIG)
    fired[EYE_HINT_NOSIG] = 1;

  if((q->gate == EYE_QG_RATE) || (q->gate == EYE_QG_NODATA))
    fired[EYE_HINT_RATE] = 1;

  if(q->ln_state == EYE_LN_ST_OK)
  {
    uint32_t i;

    if((q->ln_swap >= EYE_LN_MIN_N) && (q->ln_swap > q->ln_n[EYE_LN_DOM]))
      fired[EYE_HINT_SWAP] = 1;

    if(q->ln_out)
      fired[EYE_HINT_LEVEL] = 1;

    if(q->ln_valid & EYE_LN_V_DOM)
    {
      int32_t dd = (int32_t)q->ln[EYE_LN_DOM][EYE_LN_LINE_H + EYE_LN_F_MEAN] - q->ln[EYE_LN_DOM][EYE_LN_LINE_L + EYE_LN_F_MEAN];

      if(dd >= EYE_HINT_TERM_HI_MV)
        fired[EYE_HINT_TERM_HI] = 1;
      else if(dd < EYE_HINT_LOAD_LO_MV)
        fired[EYE_HINT_LOAD_LO] = 1;
    }

    for(i = 0; i < 2; i++)
      if((q->ln_valid >> i) & 1)
        if((int32_t)q->ln[i][EYE_LN_LINE_CM + EYE_LN_F_P95] - q->ln[i][EYE_LN_LINE_CM + EYE_LN_F_P5] >= EYE_HINT_CM_SPREAD_MV)
          fired[EYE_HINT_CM] = 1;

    if((q->ln_valid == (EYE_LN_V_REC | EYE_LN_V_DOM)) &&
       (abs((int32_t)q->ln[EYE_LN_DOM][EYE_LN_LINE_CM + EYE_LN_F_MEAN] - q->ln[EYE_LN_REC][EYE_LN_LINE_CM + EYE_LN_F_MEAN]) >= EYE_HINT_CM_SHIFT_MV))
      fired[EYE_HINT_CM] = 1;
  }

  if(r && r->ok[0] && r->step[0] && (r->step_pm[0] >= EYE_HINT_REFL_MIN_PM) && r->dist_ok && (r->dist_dm[0] >= EYE_HINT_REFL_MIN_DM))  //only where a step is detected (shown rate <= 2 Mb/s): above it the first step is the edge itself (healthy 6.3 m bus at 5 Mb/s: 80 %)
    fired[EYE_HINT_REFL] = 1;

  if(q->ev_total)
    fired[EYE_HINT_EVENTS] = 1;

  for(k = 1; (k < EYE_HINT_N) && (cnt < EYE_HINT_MAX); k++)
    if(fired[k])
      out[cnt++] = (uint8_t)k;

  return (uint8_t)cnt;
}

void eye_quality_update(eye_state *s)
{
  const eye_cfg *c = &s->cfg;
  eye_quality   *q = &s->q;
  eye_result     r;
  int32_t        swing = s->lvl_ok && (s->lvl_probe == c->probe) ? (int32_t)s->lvl_hi - s->lvl_lo : 0;
  uint8_t        m, worst = EYE_Q_NONE;
  int32_t        val[EYE_QM_N] = { 0, 0, 0, 0 };

  eye_result_get(s, &r);
  memset(q, 0, sizeof(*q));
  q->decider    = 0xFF;
  q->hand       = s->q_hand;
  q->dom_low    = (c->probe == EYE_PROBE_CH2);
  q->wfm_tested = s->wfm_tested;
  q->wfm_failed = s->wfm_failed;
  q->ref        = (c->flags & EYE_FLAG_MASK_REL) ? 1 : 0;

  for(m = 0; m < EYE_QM_N; m++)
    eye_qcrit_get(s, m, &q->good[m], &q->warn[m]);

  if(swing > 0)
  {
    q->valid  |= EYE_QV_LEVELS;
    q->dom_mv  = q->dom_low ? s->lvl_lo : s->lvl_hi;
    q->rec_mv  = q->dom_low ? s->lvl_hi : s->lvl_lo;

    if(c->probe == EYE_PROBE_DIFF)
      q->dom_range = (q->dom_mv < EYE_Q_DOM_LO_MV) ? EYE_QD_BELOW : (q->dom_mv > EYE_Q_DOM_HI_MV) ? EYE_QD_ABOVE : EYE_QD_INSIDE;
  }

  if(s->wfm_tested)
  {
    if(c->mask_shape != EYE_MASK_OFF)
    {
      q->valid     |= EYE_QV_MARGIN;
      q->margin_pct = (int16_t)eye_div_round((int32_t)s->q_scale_pm - 1000, 10);
      val[EYE_QM_MARGIN] = q->margin_pct;
      quality_ref_margins(s, q);
    }

    q->valid   |= EYE_QV_WIDTH;
    q->width_pm = (r.sp_lo_pm != EYE_PM_NONE) ? r.eye_width_pm : 0;
    val[EYE_QM_WIDTH] = q->width_pm;

    if((r.eye_height_mv != EYE_HEIGHT_NONE) && (swing > 0))
    {
      q->valid    |= EYE_QV_HEIGHT;
      q->height_mv = r.eye_height_mv;
      q->height_pm = (int16_t)eye_div_round((int64_t)r.eye_height_mv * 1000, swing);
      val[EYE_QM_HEIGHT] = q->height_pm;
    }
    else if(r.eye_height_mv != EYE_HEIGHT_NONE)
      q->height_mv = r.eye_height_mv;

    if((s->tie_n >= EYE_Q_MIN_TIE_N) && r.ui_ps)
    {
      q->valid    |= EYE_QV_TIE;
      q->tie_pp_ps = r.tie_pp_ps;
      q->tie_pp_pm = (uint16_t)eye_div_round((int64_t)r.tie_pp_ps * 1000, r.ui_ps);
      val[EYE_QM_TIE] = q->tie_pp_pm;
    }
  }

  for(m = 0; m < EYE_QM_N; m++)
  {
    uint8_t g = EYE_Q_NONE;
    int32_t h = qcrit_table[m].hyst;

    if(q->valid & (1u << m))
      g = (m == EYE_QM_TIE) ? eye_qgrade(-val[m], -q->good[m], -q->warn[m], h, s->q_prev[m]) :
                              eye_qgrade(val[m], q->good[m], q->warn[m], h, s->q_prev[m]);

    q->mgrade[m] = g;
    s->q_prev[m] = g;

    if(g > worst)
      worst = g;
  }

  q->grade = worst;

  if(worst != EYE_Q_NONE)
  {
    for(m = 0; m < EYE_QM_N; m++)
      if(q->mgrade[m] == worst)
      {
        q->decider = m;
        break;
      }

    q->provisional = (s->wfm_tested < EYE_Q_MIN_WFM);
  }

  //fw 0.4.14: the gate. The metrics keep their values (the hysteresis memory above went on); no grade is given while it is shut.
  q->gate       = quality_gate(s);
  q->filter     = s->ack_filter;
  q->ack_edges  = s->ack_edges;
  q->ack_hits   = s->ack_hits;
  recw_fill(s, q);                                //fw 0.4.17: information only

  if(q->gate != EYE_QG_OK)
  {
    q->grade       = EYE_Q_NONE;
    q->decider     = 0xFF;
    q->provisional = 0;
    memset(q->mgrade, 0, sizeof(q->mgrade));
  }
}

//The edge histograms: the signal around every isolated edge of a capture (s->work, mV of the probe, the edges in s->edges)
static void refl_add(eye_state *s, uint32_t m, uint32_t g, uint32_t n, uint32_t sample_ps)
{
  const eye_edge *e = s->edges;
  int32_t  sw = (int32_t)s->lvl_hi - s->lvl_lo;
  uint64_t ahead, behind;
  uint32_t i;

  if(!s->lvl_ok || (s->lvl_probe != s->cfg.probe) || (sw < EYE_AUTO_MIN_SEP_MV) || !sample_ps)
    return;

  if(!s->refl_sw)
  {
    s->refl_lo = s->lvl_lo;                       //the bins stay where they started until the counters are cleared
    s->refl_sw = (uint16_t)sw;
    s->refl_k  = (int32_t)((1000u << 16) / (EYE_REFL_BIN_PM * (uint32_t)sw));
  }

  ahead  = ((uint64_t)EYE_REFL_AHEAD_PS << 16) / sample_ps;
  behind = ((uint64_t)EYE_REFL_BEHIND_PS << 16) / sample_ps;

  for(i = 0; i < m; i++)
  {
    uint32_t cs = (uint32_t)((e[i].t + 32768) >> 16), j;
    uint8_t  d  = e[i].pol ? 0 : 1, bi[EYE_REFL_W];
    int      sat = 0;

    if((cs < g + EYE_REFL_W / 2) || (cs + EYE_REFL_W / 2 > n))
      continue;
    if((i + 1 < m) && ((uint64_t)(e[i + 1].t - e[i].t) < ahead))
      continue;
    if(i && ((uint64_t)(e[i].t - e[i - 1].t) < behind))
      continue;

    for(j = 0; j < EYE_REFL_W; j++)
    {
      int32_t b = (((int32_t)s->work[cs - EYE_REFL_W / 2 + j] - s->refl_lo) * s->refl_k >> 16) + EYE_REFL_LO_BINS;

      b = (b < 0) ? 0 : (b > EYE_REFL_BINS - 1) ? EYE_REFL_BINS - 1 : b;
      bi[j] = (uint8_t)b;

      if(s->refl_h[d][j][b] == 255)
        sat = 1;
    }

    if(sat)
    {
      uint8_t *h = &s->refl_h[d][0][0];

      for(j = 0; j < EYE_REFL_W * EYE_REFL_BINS; j++)
        h[j] >>= 1;
    }

    for(j = 0; j < EYE_REFL_W; j++)
      s->refl_h[d][j][bi[j]]++;

    s->refl_n[d]++;
  }
}

//The median of every column of one histogram, in per mille of the swing (0 = the low level) into p[EYE_REFL_W]; 0 when a column is empty
static int refl_median(const uint8_t h[EYE_REFL_W][EYE_REFL_BINS], int32_t *p)
{
  uint32_t j, b;

  for(j = 0; j < EYE_REFL_W; j++)
  {
    uint32_t total = 0, cum = 0;

    for(b = 0; b < EYE_REFL_BINS; b++)
      total += h[j][b];

    if(!total)
      return 0;

    for(b = 0; b < EYE_REFL_BINS; b++)
    {
      uint32_t cn = h[j][b];

      if(cn && (2 * (cum + cn) >= total))
      {
        p[j] = ((int32_t)b - EYE_REFL_LO_BINS) * EYE_REFL_BIN_PM + (int32_t)((EYE_REFL_BIN_PM * (total - 2 * cum)) / (2 * cn));
        break;
      }

      cum += cn;
    }
  }

  return 1;
}

//Crossing of `lv` between column j - 1 and j (p[j - 1] < lv <= p[j]), in 1/16 of a sample
static int32_t refl_cross_q4(const int32_t *p, int32_t j, int32_t lv)
{
  int32_t d = p[j] - p[j - 1];

  return 16 * (j - 1) + (2 * 16 * (lv - p[j - 1]) + d) / (2 * d);
}

//One profile (per mille of the swing, 0 = the level the edge starts from) into slot k of r
static void refl_analyse(const int32_t *p, uint32_t sample_ps, uint32_t ui_ps, eye_refl *r, uint32_t k)
{
  int32_t  j10 = -1, j90 = -1, js = -1, je, fast = 0, lvl, j, nw;
  int32_t  q[EYE_REFL_W];

  for(j = 1; j < EYE_REFL_W; j++)
    if((p[j] >= 100) && (p[j - 1] < 100))
    {
      j10 = j;
      break;
    }

  if(j10 < 0)
    return;

  r->ok[k] = 1;

  for(j = j10; j < EYE_REFL_W; j++)
    if(p[j] >= 900)
    {
      j90 = j;
      break;
    }

  if(j90 >= 0)
  {
    int32_t d = refl_cross_q4(p, j90, 900) - refl_cross_q4(p, j10, 100);

    r->rt_ok[k] = 1;
    r->rt_ps[k] = (uint32_t)(((int64_t)d * sample_ps + 8) / 16);

    if(ui_ps)
    {
      r->rt_ui_pm[k] = (uint16_t)eye_div_round((int64_t)r->rt_ps[k] * 1000, ui_ps);
      r->rt_label[k] = (r->rt_ui_pm[k] < EYE_REFL_RT_GOOD) ? EYE_Q_GOOD : (r->rt_ui_pm[k] <= EYE_REFL_RT_BAD) ? EYE_Q_WARN : EYE_Q_BAD;
    }
  }

  //The first step: after the fast rise the profile flattens (less than EYE_REFL_FLAT per mille per sample) and stays within
  //EYE_REFL_RISE of where it flattened
  for(j = j10; j < EYE_REFL_W - 1; j++)
    if(p[j + 1] - p[j] < EYE_REFL_FLAT)
    {
      js = j;
      break;
    }

  if(js < 0)
    return;

  for(j = j10 - 1; j < js; j++)
    if(p[j + 1] - p[j] > fast)
      fast = p[j + 1] - p[j];

  je = js;
  while((je + 1 < EYE_REFL_W) && (p[je + 1] <= p[js] + EYE_REFL_RISE))
    je++;

  nw = je - js + 1;

  //The median of the plateau's columns (insertion sort of at most EYE_REFL_W values)
  for(j = 0; j < nw; j++)
  {
    int32_t v = p[js + j], i = j;

    while((i > 0) && (q[i - 1] > v))
    {
      q[i] = q[i - 1];
      i--;
    }

    q[i] = v;
  }

  lvl = q[nw / 2];
  r->step_pm[k]  = (uint16_t)((lvl < 0) ? 0 : lvl);
  r->width_ps[k] = (uint32_t)nw * sample_ps;
  r->step[k]     = (uint8_t)((fast >= EYE_REFL_FAST) && (lvl < EYE_REFL_MAX_STEP) && (r->width_ps[k] >= EYE_REFL_MIN_W_PS));
  r->dist_dm[k]  = (uint16_t)((r->width_ps[k] + 500) / 1000);
}

void eye_refl_read(const eye_state *s, eye_refl *r)
{
  const eye_cfg *c = &s->cfg;
  uint32_t       bps = shown_bps(c), ui_ps = bps ? (uint32_t)eye_div_round(1000000000000ll, bps) : 0;
  uint32_t       k, dir;
  int32_t        p[EYE_REFL_W];

  memset(r, 0, sizeof(*r));
  r->dist_ok = (uint8_t)(bps <= EYE_REFL_DIST_MAX_BPS);        //fw 0.4.16: no step is detected above 2 Mb/s (plan section 21)

  if(!s->refl_sw || !s->sample_ps)
    return;

  for(k = 0; k < 2; k++)
  {
    //k 0 = Rec -> Dom: the voltage rises when the dominant level is the higher one (not with CH2, CANL), else it falls
    dir    = ((k == 0) == (c->probe != EYE_PROBE_CH2)) ? 0 : 1;
    r->n[k] = s->refl_n[dir];

    if((s->refl_n[dir] < EYE_REFL_MIN_N) || !refl_median(s->refl_h[dir], p))
      continue;

    if(dir)
    {
      uint32_t j;

      for(j = 0; j < EYE_REFL_W; j++)
        p[j] = 1000 - p[j];                       //a falling edge: progress away from the level it starts at
    }

    refl_analyse(p, s->sample_ps, ui_ps, r, k);
  }
}

void eye_quality_get(const eye_state *s, eye_quality *q, eye_refl *r)
{
  uint8_t m;

  *q = s->q;
  q->hand       = s->q_hand;
  q->filter     = s->ack_filter;                  //fw 0.4.14: live, also right after a switch
  q->ref        = (s->cfg.flags & EYE_FLAG_MASK_REL) ? 1 : 0;   //fw 0.4.16: likewise
  q->ack_edges  = s->ack_edges;
  q->ack_hits   = s->ack_hits;

  for(m = 0; m < EYE_QM_N; m++)                    //the criteria in force, also before the first waveform and after a change
    eye_qcrit_get(s, m, &q->good[m], &q->warn[m]);

  recw_fill(s, q);                                 //fw 0.4.17: live as well (the probe or the rate may have changed since the last capture)
  q->rw_nr = s->rw_nr;
  lines_fill(s, q);                                //fw 0.4.19: the line levels, the event log and the hints (the hints read the edge shape)
  events_fill(s, q);
  eye_refl_read(s, r);
  q->hint_n = eye_hints(q, r, q->hint);
}

void eye_quality_pack(const eye_state *s, uint8_t *p)
{
  eye_quality q;
  eye_refl    r;
  uint32_t    k, i;

  eye_quality_get(s, &q, &r);
  memset(p, 0, EYE_QUALITY_LEN);
  p[0] = q.grade;
  p[1] = q.provisional;
  p[2] = q.decider;
  p[3] = q.valid;
  p[4] = s->q_overlay;
  p[5] = q.hand;
  p[6] = q.dom_range;
  p[7] = q.dom_low;

  for(i = 0; i < EYE_QM_N; i++)
    p[8 + i] = q.mgrade[i];

  p[12] = q.ref;                                  //fw 0.4.16 (protocol 1.40): the mask mode, the reference margins
  p[13] = (uint8_t)q.rate01_pct;
  put16(p + 14, (uint16_t)q.vmargin_mv);
  put16(p + 118, (uint16_t)q.hmargin_pm);

  put16(p + 16, (uint16_t)q.margin_pct);
  put16(p + 18, q.width_pm);
  put16(p + 20, (uint16_t)q.height_mv);
  put16(p + 22, (uint16_t)q.height_pm);
  put32(p + 24, q.tie_pp_ps);
  put16(p + 28, q.tie_pp_pm);
  put16(p + 30, s->q_scale_pm);
  put16(p + 32, (uint16_t)q.dom_mv);
  put16(p + 34, (uint16_t)q.rec_mv);
  put32(p + 36, q.wfm_tested);
  put32(p + 40, q.wfm_failed);

  for(i = 0; i < EYE_QM_N; i++)
  {
    put16(p + 44 + 2 * i, (uint16_t)q.good[i]);
    put16(p + 52 + 2 * i, (uint16_t)q.warn[i]);
  }

  for(k = 0; k < 2; k++)
  {
    uint8_t *b = p + 60 + 28 * k;

    b[0] = r.ok[k];
    b[1] = r.rt_ok[k];
    b[2] = r.step[k];
    b[3] = r.rt_label[k];
    put32(b + 4, r.n[k]);
    put32(b + 8, r.rt_ps[k]);
    put16(b + 12, r.rt_ui_pm[k]);
    put16(b + 14, r.step_pm[k]);
    put32(b + 16, r.width_ps[k]);
    put16(b + 20, r.dist_dm[k]);
    b[22] = r.dist_ok;                            //fw 0.4.16
  }

  p[116] = q.gate;                                //fw 0.4.14 (protocol 1.39)
  p[117] = q.filter;
  put32(p + 120, q.ack_edges);
  put32(p + 124, q.ack_hits);

  p[128] = q.rw_state;                            //fw 0.4.17 (protocol 1.41): the recessive bit width, information only
  p[129] = q.rw_reason;
  p[130] = q.rw_table;
  p[131] = q.rw_cmp;
  put32(p + 132, q.rw_n);
  put32(p + 136, q.rw_min_ps);
  put32(p + 140, q.rw_mean_ps);
  put32(p + 144, q.rw_max_ps);
  put32(p + 148, q.rw_ui_ps);
  put16(p + 152, q.rw_lo_ns);
  put16(p + 154, q.rw_hi_ns);
  put32(p + 156, q.rw_nr);                        //fw 0.4.19 (protocol 1.42)

  p[160] = q.ln_state;                            //the line levels and the common mode, information only
  p[161] = q.ln_reason;
  p[162] = q.ln_valid;
  p[163] = q.ln_out;
  put32(p + 164, q.ln_n[0]);
  put32(p + 168, q.ln_n[1]);
  put32(p + 172, q.ln_swap);

  for(k = 0; k < 2; k++)
    for(i = 0; i < EYE_LN_FIELDS; i++)
      put16(p + 176 + 30 * k + 2 * i, (uint16_t)q.ln[k][i]);

  p[236] = q.hint_n;                              //the install-check hints
  for(i = 0; i < EYE_HINT_MAX; i++)
    p[237 + i] = q.hint[i];

  put32(p + 244, q.ev_total);                     //the event log
  put32(p + 248, q.ev_first_ms);
  put32(p + 252, q.ev_last_ms);
  put32(p + 256, q.ev_now_ms);
  p[260] = q.ev_count;
  p[261] = q.wr_valid;
  put16(p + 262, q.wr_n);
  put32(p + 264, q.wr_hits);
  put32(p + 268, q.wr_capture);
  put32(p + 272, q.wr_ps);
  put32(p + 276, q.wr_t_ms);

  for(k = 0; k < q.ev_count; k++)
  {
    const eye_event *ev = &s->ev_ring[k];
    uint8_t         *b = p + 280 + 24 * k;

    put32(b + 0, ev->t_ms);
    put32(b + 4, ev->capture);
    put32(b + 8, ev->hits);
    put16(b + 12, (uint16_t)ev->margin_pct);
    put16(b + 14, (uint16_t)ev->dom_mv);
    put16(b + 16, (uint16_t)ev->rec_mv);
    put16(b + 18, (uint16_t)ev->cm_mv);
    b[20] = ev->kind;
    b[21] = ev->valid;
  }
}

//----------------------------------------------------------------------------------------------------------------------------------
// Drawing helpers

int32_t eye_row_q4(const eye_state *s, int32_t mv)
{
  int32_t span = (int32_t)s->cfg.v_max_mv - s->cfg.v_min_mv;

  return (int32_t)eye_floor_div((int64_t)(s->cfg.v_max_mv - mv) * EYE_H * 16, span);
}

static int32_t col_q4(int32_t phase_q16)
{
  //Display column of a phase in the shown UI copy (-0.5 .. 1.5 UI -> 0 .. EYE_W)
  return (int32_t)eye_floor_div((int64_t)(phase_q16 + 32768) * EYE_UI_COLS * 16, 65536);
}

uint32_t eye_mask_outline(const eye_state *s, int32_t *x_q4, int32_t *y_q4)
{
  mask_geo g;
  int32_t  top, mid, bot;

  mask_geo_get(&s->cfg, &g);

  if(!g.on)
    return 0;

  top = eye_row_q4(s, g.vc + g.h);
  mid = eye_row_q4(s, g.vc);
  bot = eye_row_q4(s, g.vc - g.h);

  if(s->cfg.mask_shape == EYE_MASK_RECT)
  {
    x_q4[0] = col_q4(g.sp - g.w);  y_q4[0] = top;
    x_q4[1] = col_q4(g.sp + g.w);  y_q4[1] = top;
    x_q4[2] = col_q4(g.sp + g.w);  y_q4[2] = bot;
    x_q4[3] = col_q4(g.sp - g.w);  y_q4[3] = bot;
    return 4;
  }

  x_q4[0] = col_q4(g.sp - g.w);        y_q4[0] = mid;
  x_q4[1] = col_q4(g.sp - g.w + g.c);  y_q4[1] = top;
  x_q4[2] = col_q4(g.sp + g.w - g.c);  y_q4[2] = top;
  x_q4[3] = col_q4(g.sp + g.w);        y_q4[3] = mid;
  x_q4[4] = col_q4(g.sp + g.w - g.c);  y_q4[4] = bot;
  x_q4[5] = col_q4(g.sp - g.w + g.c);  y_q4[5] = bot;
  return 6;
}

void eye_decay(eye_state *s, uint32_t k16, uint32_t seed)
{
  uint32_t i, mx = 0;

  if(k16 >= 65536)
    return;

  for(i = 0; i < EYE_W * EYE_H; i++)
  {
    uint32_t v = s->map[i];

    if(v)
    {
      v = (v * k16 + ((seed + 25033u * i) & 0xFFFF)) >> 16;
      s->map[i] = (uint16_t)v;

      if(v > mx)
        mx = v;
    }
  }

  s->map_max = mx;
}

//----------------------------------------------------------------------------------------------------------------------------------
// canfd-render: colour-graded persistence (docs/plans/canfd-eye-render.md)

//Ramps: (position per mille, R, G, B). Heat (Keysight-like): a near-black grey-blue for the rarest cells, then blue,
//cyan, green, yellow, orange, red and a white core; the HSV value never falls. Green: dark to bright green, white core.
//Teal (single family): near black, dark teal, cyan, green, lime, white only in the top 3 %, the luminance rising all the
//way. Mirrored by canfd_eye.py (_RAMPS).
static const int16_t eye_ramp_heat[][4] =
{
  {    0,  14,  16,  34 }, {  150,   0,  34, 112 }, {  320,   0, 110, 205 }, {  480,   0, 215, 215 },
  {  620,  40, 225,  40 }, {  760, 245, 235,   0 }, {  880, 255, 130,   0 }, {  950, 255,  40,  20 },
  { 1000, 255, 250, 235 },
};
static const int16_t eye_ramp_mono[][4] =
{
  {    0,   0,  26,   8 }, {  300,   0,  80,  22 }, {  600,   0, 160,  40 }, {  850,  40, 235,  60 },
  {  950, 170, 255, 170 }, { 1000, 235, 255, 235 },
};
static const int16_t eye_ramp_luma[][4] =
{
  {    0,   4,  14,  16 }, {  250,   0,  60,  64 }, {  500,   0, 150, 160 }, {  700,   0, 210, 120 },
  {  880, 130, 240,  60 }, {  970, 200, 255, 150 }, { 1000, 255, 255, 255 },
};

void eye_palette(uint16_t *pal, uint8_t display)
{
  uint32_t      p = display & EYE_DISP_PAL;
  const int16_t (*r)[4] = (p == EYE_PAL_MONO) ? eye_ramp_mono : (p == EYE_PAL_LUMA) ? eye_ramp_luma : eye_ramp_heat;
  uint32_t      nr = (p == EYE_PAL_MONO) ? sizeof(eye_ramp_mono) / sizeof(eye_ramp_mono[0]) :
                     (p == EYE_PAL_LUMA) ? sizeof(eye_ramp_luma) / sizeof(eye_ramp_luma[0]) :
                                           sizeof(eye_ramp_heat) / sizeof(eye_ramp_heat[0]);
  uint32_t      l, k, c;

  pal[0] = 0;

  for(l = 1; l <= EYE_LEVELS; l++)
  {
    int32_t t = (int32_t)((l - 1) * 1000 / (EYE_LEVELS - 1)), rgb[3];

    for(k = 0; (k + 2 < nr) && (t >= r[k + 1][0]); k++)
      ;

    for(c = 0; c < 3; c++)
      rgb[c] = r[k][c + 1] + (int32_t)eye_div_round((int64_t)(r[k + 1][c + 1] - r[k][c + 1]) * (t - r[k][0]),
                                                    r[k + 1][0] - r[k][0]);

    pal[l] = (uint16_t)(((rgb[0] >> 3) << 11) | ((rgb[1] >> 2) << 5) | (rgb[2] >> 3));
  }
}

//round(256 log2(1 + m / 64)), m 0 .. 63
static const uint8_t eye_lg_frac[64] =
{
    0,   6,  11,  17,  22,  28,  33,  38,  44,  49,  54,  59,  63,  68,  73,  78,
   82,  87,  92,  96, 100, 105, 109, 113, 118, 122, 126, 130, 134, 138, 142, 146,
  150, 154, 157, 161, 165, 169, 172, 176, 179, 183, 186, 190, 193, 197, 200, 203,
  207, 210, 213, 216, 220, 223, 226, 229, 232, 235, 238, 241, 244, 247, 250, 253,
};

uint32_t eye_log2_q8(uint32_t v)
{
  uint32_t e;

  if(!v)
    return 0;
  if(v > 65536)
    v = 65536;

  e = 31u - (uint32_t)__builtin_clz(v);                      //ARM926: one CLZ

  return (e << 8) + eye_lg_frac[(((v << 15) >> e) >> 9) & 63];
}

uint32_t eye_norm(const eye_state *s, uint8_t display)
{
  uint32_t hist[128], i, lit = 0, need, acc = 0, top, cap;

  if(s->map_max <= 1)
    return 0;

  if(display & EYE_DISP_LINEAR)
    return s->map_max - 1;

  cap = eye_log2_q8(s->map_max + 1) - 256;
  memset(hist, 0, sizeof(hist));

  for(i = 0; i < EYE_W * EYE_H; i++)
    if(s->map[i])
    {
      hist[(eye_log2_q8((uint32_t)s->map[i] + 1) - 256) >> 5]++;
      lit++;
    }

  need = (uint32_t)(((uint64_t)lit * EYE_NORM_PERMILLE + 999) / 1000);

  for(i = 0; i < 128; i++)
  {
    acc += hist[i];
    if(acc >= need)
      break;
  }

  top = (i + 1) << 5;
  return (top < cap) ? top : cap;
}

//Q16 steps per unit of the scale
static uint32_t eye_level_k(uint32_t top)
{
  return top ? (((uint32_t)(EYE_LEVELS - 1) << 16) + top / 2) / top : 0;
}

static uint32_t eye_level_k_apply(uint32_t count, uint32_t k, uint8_t display)
{
  uint32_t u, l;

  if(count > 65535)
    count = 65535;

  u = (display & EYE_DISP_LINEAR) ? count - 1 : eye_log2_q8(count + 1) - 256;
  l = 1 + (uint32_t)(((uint64_t)u * k + 32768) >> 16);
  return (l > EYE_LEVELS) ? EYE_LEVELS : l;
}

uint32_t eye_level(uint32_t count, uint32_t top, uint8_t display)
{
  return count ? eye_level_k_apply(count, eye_level_k(top), display) : 0;
}

void eye_render(const eye_state *s, uint16_t *dst, uint32_t stride, const uint16_t *pal)
{
  const eye_cfg *c = &s->cfg;
  uint8_t        disp = c->display;
  uint32_t       k = eye_level_k(eye_norm(s, disp)), row, x;
  int32_t        hit_top = EYE_H, hit_bot = -1, span = c->v_max_mv - c->v_min_mv, dxq[EYE_UI_COLS];
  mask_geo       g;
  uint8_t        lv[1024];                                   //the steps of counts 1 .. 1023, once per frame

  for(x = 1; x < 1024; x++)
    lv[x] = (uint8_t)eye_level_k_apply(x, k, disp);

  //Rows the mask covers; the cells are tested at their centres: lit cells take EYE_HIT_565 while the mask has hits,
  //empty ones the dim fill
  mask_geo_get(c, &g);
  if(g.on)
  {
    hit_top = (int32_t)eye_floor_div(((int64_t)(c->v_max_mv - (g.vc + g.h))) * EYE_H, span);
    hit_bot = (int32_t)eye_floor_div(((int64_t)(c->v_max_mv - (g.vc - g.h))) * EYE_H, span);

    //Phase of each column's centre in the centre copy, Q16 of the UI, from the sample point (one division per column)
    for(x = 0; x < EYE_UI_COLS; x++)
      dxq[x] = (int32_t)eye_floor_div(((int64_t)(2 * (int32_t)x + 1)) * 65536, 2 * EYE_UI_COLS) - g.sp;
  }

  for(row = 0; row < EYE_H; row++)
  {
    static const uint16_t zero[EYE_W];
    const uint16_t *m = &s->map[row * EYE_W], *up = row ? m - EYE_W : zero, *dn = (row + 1 < EYE_H) ? m + EYE_W : zero;
    uint16_t       *d0 = dst + 2 * row * stride, *d1 = d0 + stride;
    int             mrow = ((int32_t)row >= hit_top) && ((int32_t)row <= hit_bot), glow = !(disp & EYE_DISP_SHARP);
    int32_t         dy = 0;
    uint32_t        v[EYE_W + 2];                            //glow: the vertical [1 2 1] sums, a zero column each side (fw 0.4.10)

    if(mrow)
      dy = c->v_max_mv - (int32_t)(((2 * row + 1) * (uint32_t)span) / (2 * EYE_H)) - g.vc;

    if(glow)
    {
      v[0] = v[EYE_W + 1] = 0;
      for(x = 0; x < EYE_W; x++)
        v[x + 1] = (uint32_t)up[x] + 2u * m[x] + dn[x];
    }

    for(x = 0; x < EYE_W; x++)
    {
      uint32_t cnt = m[x];
      uint16_t col;
      int      in = 0;

      //Glow (fw 0.4.10, docs/plans/glow-ab): the kernel H [1 6 1] / 8 x V [1 2 1] / 4 (sum 32) of the measured cells, rounded to
      //nearest, and a measured cell is never darker than step 1 (a lone count of 1 weighs 8 / 32 and would round to nothing).
      //A cell next to a measured one is lit only where the neighbours' weight is enough: the opening of the eye stays open.
      //Display only: the map, the counters and the verdict are those of the raw samples. 6 x v = (v << 2) + (v << 1)
      if(glow)
      {
        cnt = (v[x] + (v[x + 1] << 2) + (v[x + 1] << 1) + v[x + 2] + 16) >> 5;
        if(m[x] && !cnt)
          cnt = 1;
      }

      if(!cnt && !mrow)
        continue;

      //The centre copy of the mask (the outline drawn): phase of the cell centre in Q16 of the UI
      if(mrow && (x >= EYE_HALF_COLS) && (x < EYE_HALF_COLS + EYE_UI_COLS))
        in = eye_mask_inside(dxq[x - EYE_HALF_COLS], dy, g.w, g.c, g.h);

      if(!cnt)
      {
        if(!in)
          continue;
        col = EYE_FILL_565;
      }
      else
        //Hit colour on measured cells only (the glow of a sample outside the mask keeps its palette colour)
        col = (in && s->mask_hits && m[x]) ? EYE_HIT_565 : pal[(cnt < 1024) ? lv[cnt] : eye_level_k_apply(cnt, k, disp)];

      d0[2 * x] = col;
      d0[2 * x + 1] = col;
      d1[2 * x] = col;
      d1[2 * x + 1] = col;
    }
  }
}

void eye_render_classic(const eye_state *s, uint16_t *dst, uint32_t stride, const uint16_t *pal)
{
  uint8_t  lut[257];
  uint64_t rq = s->map_max ? ((1ull << 32) + s->map_max - 1) / s->map_max : 0;
  uint32_t i, row, x;

  for(i = 0; i <= 256; i++)
    lut[i] = (uint8_t)(1 + ((254 * (uint32_t)eye_isqrt64((uint64_t)i << 8)) >> 8));

  for(row = 0; row < EYE_H; row++)
  {
    const uint16_t *m = &s->map[row * EYE_W];
    uint16_t       *d0 = dst + 2 * row * stride, *d1 = d0 + stride;

    for(x = 0; x < EYE_W; x++)
    {
      uint32_t cnt = m[x];
      uint16_t col = pal[0];

      if(cnt)
      {
        uint64_t q = ((uint64_t)cnt * rq) >> 16;

        col = pal[lut[(q > 65536) ? 256 : (uint32_t)(q >> 8)]];
      }

      d0[2 * x] = col;
      d0[2 * x + 1] = col;
      d1[2 * x] = col;
      d1[2 * x + 1] = col;
    }
  }
}
