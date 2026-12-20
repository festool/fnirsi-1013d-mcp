//----------------------------------------------------------------------------------------------------------------------------------
// ui_eye.c - the CAN FD eye's touch controls as data (see ui_eye.h). Host-tested: host_tests/test_ui.c, test_session.c.
//----------------------------------------------------------------------------------------------------------------------------------

#include "ui_eye.h"
#include "ui_settings.h"

//----------------------------------------------------------------------------------------------------------------------------------
// EYE_CTRL actions

uint8 ui_eye_ctrl_plan(uint8 action, uint8 state, int spectrum_on, int bode_on, int roll_on, ui_eye_plan *p)
{
  p->close_bode = p->spectrum_off = p->roll_off = p->clear = 0;

  switch(action)
  {
    case EYE_A_START:
      if(state == EYE_ST_OFF)
      {
        p->close_bode   = bode_on ? 1 : 0;
        p->spectrum_off = spectrum_on ? 1 : 0;
        p->roll_off     = roll_on ? 1 : 0;
        p->clear        = 1;       //canfd-render fw 0.4.6: a new start is a new test (a resume from paused keeps the counts)
        return EYE_ST_RUNNING;
      }

      return (state == EYE_ST_PAUSED) ? EYE_ST_RUNNING : state;

    case EYE_A_PAUSE:
      return (state == EYE_ST_RUNNING) ? EYE_ST_PAUSED : state;

    case EYE_A_RESET:
      //eye_clear_counts takes a finished test back to running
      p->clear = 1;
      return (state == EYE_ST_DONE) ? EYE_ST_RUNNING : state;

    case EYE_A_EXIT:
      return EYE_ST_OFF;

    default:
      return state;
  }
}

//----------------------------------------------------------------------------------------------------------------------------------
// The eye screen's buttons

int ui_eye_btn_at(uint32 x, uint32 y)
{
  int i;

  if((y < UI_EYE_BTN_Y) || (y >= UI_EYE_BTN_Y + UI_EYE_BTN_H))
    return -1;

  for(i = 0; i < UI_EYE_BUTTONS; i++)
    if((x >= (uint32)UI_EYE_BTN_X(i)) && (x < (uint32)UI_EYE_BTN_X(i) + UI_EYE_BTN_W))
      return i;

  return -1;
}

const char *ui_eye_btn_label(int button, uint8 state)
{
  switch(button)
  {
    case UI_EYE_B_RUN:   return (state == EYE_ST_PAUSED) ? "Resume" : (state == EYE_ST_DONE) ? "Done" : "Pause";
    case UI_EYE_B_RESET: return "Reset";
    case UI_EYE_B_QUALITY: return "Quality";
    case UI_EYE_B_SETUP: return "Setup";
    case UI_EYE_B_EXIT:  return "Exit";
    default:             return "";
  }
}

uint8 ui_eye_btn_action(int button, uint8 state)
{
  if(state == EYE_ST_OFF)
    return EYE_A_STATUS;

  switch(button)
  {
    case UI_EYE_B_RUN:
      return (state == EYE_ST_RUNNING) ? EYE_A_PAUSE : (state == EYE_ST_PAUSED) ? EYE_A_START : EYE_A_STATUS;

    case UI_EYE_B_RESET: return EYE_A_RESET;
    case UI_EYE_B_EXIT:  return EYE_A_EXIT;
    default:             return EYE_A_STATUS;     //Setup opens the page, Quality shows the overlay: no action
  }
}

//----------------------------------------------------------------------------------------------------------------------------------
// The setup page

#define C0            UI_SET_COL0_X
#define C1            UI_SET_COL1_X

//Rows at the Settings screen's y (74, then every 54 px), the group titles 18 px above the first rows
const ui_eye_group ui_eye_groups[UI_EYE_GROUPS] =
{
  { "Bus",          C0, 56 },
  { "Eye and mask", C1, 56 },
};

const ui_eye_row ui_eye_rows[UI_EYE_ROWS] =
{
  { "Nominal rate", UI_EYE_K_STEP, C0,  74 },
  { "Data rate",    UI_EYE_K_STEP, C0, 128 },
  { "Phase shown",  UI_EYE_K_TAP,  C0, 182 },
  { "Probe",        UI_EYE_K_TAP,  C0, 236 },
  { "Clock",        UI_EYE_K_TAP,  C0, 290 },
  { "Threshold",    UI_EYE_K_STEP, C1,  74 },
  { "Sample point", UI_EYE_K_STEP, C1, 128 },
  { "Mask",         UI_EYE_K_TAP,  C1, 182 },
  { "Mask margin",  UI_EYE_K_STEP, C1, 236 },
  { "Display",      UI_EYE_K_TAP,  C1, 290 },      //canfd-render
  { "Guides",       UI_EYE_K_TAP,  C0, 344 },      //canfd-render (the left column's free slot above the defaults)
  { "Trace",        UI_EYE_K_TAP,  C1, 344 },      //canfd-render: measured dots / drawn lines (the info is one line)
  { "Auto setup",   UI_EYE_K_TAP,  C1, 426 },      //canfd-render: under the info and note lines, level with Defaults
};

const char *const ui_eye_title          = "CAN FD eye setup";
const char *const ui_eye_defaults_label = "Eye defaults";
const char *const ui_eye_study_label    = "Study";
const char *const ui_eye_info[UI_EYE_INFO_LINES] =
{
  "(hand) = not the rates' preset; Eye defaults restores it.",
};

static int inside(uint32 x, uint32 y, uint32 x0, uint32 y0, uint32 w, uint32 h)
{
  return (x >= x0) && (x < x0 + w) && (y >= y0) && (y < y0 + h);
}

uint32 ui_eye_minus_x(int row)
{
  return ui_eye_rows[row].x + UI_SET_ROW_W - 2 * UI_SET_STEP_W - UI_SET_STEP_GAP - 2;
}

int ui_eye_hit(uint32 x, uint32 y, int *part)
{
  const ui_eye_row *r;
  uint32            mx;
  int               i;

  *part = UI_SET_P_ROW;

  if(inside(x, y, UI_SET_BACK_X, UI_SET_BACK_Y, UI_SET_BACK_W, UI_SET_BACK_H))   //ui_page_back_hit's rectangle
    return UI_EYE_BACK;

  if(inside(x, y, UI_EYE_DEF_X, UI_EYE_DEF_Y, UI_EYE_DEF_W, UI_EYE_DEF_H))
    return UI_EYE_DEFAULTS;

  if(inside(x, y, UI_EYE_STUDY_X, UI_EYE_STUDY_Y, UI_EYE_STUDY_W, UI_EYE_STUDY_H))
    return UI_EYE_STUDY;

  for(i = 0; i < UI_EYE_ROWS; i++)
  {
    r = &ui_eye_rows[i];

    if(!inside(x, y, r->x, r->y, UI_SET_ROW_W, UI_SET_ROW_H))
      continue;

    if(r->kind != UI_EYE_K_STEP)
      return i;

    mx = ui_eye_minus_x(i);

    if(inside(x, y, mx, r->y + 2, UI_SET_STEP_W, UI_SET_STEP_H))
    {
      *part = UI_SET_P_MINUS;
      return i;
    }

    if(inside(x, y, mx + UI_SET_STEP_W + UI_SET_STEP_GAP, r->y + 2, UI_SET_STEP_W, UI_SET_STEP_H))
    {
      *part = UI_SET_P_PLUS;
      return i;
    }

    return -1;
  }

  return -1;
}

//----------------------------------------------------------------------------------------------------------------------------------
// Values

static char *put(char *p, const char *s)
{
  while(*s)
    *p++ = *s++;

  *p = 0;
  return p;
}

static char *putu(char *p, uint32 v)
{
  char t[10];
  int  n = 0;

  do
  {
    t[n++] = (char)('0' + v % 10);
    v /= 10;
  } while(v);

  while(n)
    *p++ = t[--n];

  *p = 0;
  return p;
}

static char *puti(char *p, int32 v)
{
  if(v < 0)
  {
    *p++ = '-';
    return putu(p, (uint32)(-v));
  }

  return putu(p, (uint32)v);
}

//v / div with its non-zero decimals (div 10, 100 or 1000): 83333 / 1000 -> "83.333", 2500 / 1000 -> "2.5"
static char *put_dec(char *p, uint32 v, uint32 div)
{
  uint32 f = v % div;

  p = putu(p, v / div);

  if(f)
  {
    *p++ = '.';

    for(div /= 10; div && f; div /= 10)
    {
      *p++ = (char)('0' + f / div);
      f %= div;
    }

    *p = 0;
  }

  return p;
}

char *ui_eye_fmt_bps(char *p, uint32 bps)
{
  if(!bps)
    return put(p, "Off (CAN)");

  if(bps >= 1000000)
  {
    p = put_dec(p, bps / 1000, 1000);
    return put(p, " Mb/s");
  }

  p = put_dec(p, bps, 1000);
  return put(p, " kb/s");
}

char *ui_eye_ctrl_value(char *p, const eye_cfg *c)
{
  uint32 bps = ((c->phase == EYE_PHASE_DATA) && c->data_bps) ? c->data_bps : c->nominal_bps;
  uint32 unit = (bps >= 1000000) ? 1000000 : 1000, v = bps / unit;
  uint32 q = (v >= 100) ? 1 : (v >= 10) ? 10 : 100;
  uint32 s = (uint32)(((uint64)bps * q) / unit);

  //three significant digits at most, trailing zeros dropped: 83333 -> "83.3k", 1000000 -> "1M", 2500000 -> "2.5M"
  p = (q == 1) ? putu(p, s) : put_dec(p, s, q);
  return put(p, (unit == 1000000) ? "M" : "k");
}

int ui_eye_value(int row, const eye_cfg *c, char *buf)
{
  char *p = buf;

  buf[0] = 0;

  switch(row)
  {
    case UI_EYE_R_NOMINAL:
      ui_eye_fmt_bps(p, c->nominal_bps);
      return UI_SET_T_ON;

    case UI_EYE_R_DATA:
      ui_eye_fmt_bps(p, c->data_bps);
      return (c->data_bps > c->nominal_bps) ? UI_SET_T_ON : UI_SET_T_OFF;

    case UI_EYE_R_PHASE:
      put(p, (c->phase == EYE_PHASE_DATA) ? "Data" : "Nominal");
      return (c->data_bps > c->nominal_bps) ? UI_SET_T_ON : UI_SET_T_NA;

    case UI_EYE_R_PROBE:
      put(p, (c->probe == EYE_PROBE_CH1) ? "CH1 (CANH)" : (c->probe == EYE_PROBE_CH2) ? "CH2 (CANL)" : "CH1 - CH2");
      return UI_SET_T_ON;

    case UI_EYE_R_CLOCK:
      put(p, (c->clock == EYE_CLOCK_FIXED) ? "Fixed" : "Recovered");
      return UI_SET_T_ON;

    case UI_EYE_R_THRESHOLD:
      p = puti(p, c->threshold_mv);
      put(p, " mV");
      return UI_SET_T_ON;

    case UI_EYE_R_SP:
      p = put_dec(p, eye_cfg_sp_pm(c), 10);
      if(!(eye_cfg_sp_pm(c) % 10))
        p = put(p, ".0");
      p = put(p, " %");
      //canfd-render: not the rates' preset = set by hand (the shown phase's point)
      if(eye_preset_hand(c) & ((c->phase == EYE_PHASE_DATA) ? EYE_PRE_SP_DATA : EYE_PRE_SP_NOMINAL))
        put(p, " (hand)");
      return UI_SET_T_ON;

    case UI_EYE_R_MASK:
      p = put(p, (c->mask_shape == EYE_MASK_RECT) ? "Rectangle" : (c->mask_shape == EYE_MASK_HEX) ? "Hexagon" : "Off");
      //fw 0.4.16: the mask mode after the shape (ISO Fixed: the worst-case receive thresholds, an absolute keep-out zone; REL: the
      //Auto-Track reference mask, moved by Auto setup, not a standard check)
      if(c->mask_shape != EYE_MASK_OFF)
        p = put(p, (c->flags & EYE_FLAG_MASK_REL) ? " REL" : " ISO");
      if((c->mask_shape != EYE_MASK_OFF) && ((c->flags & EYE_FLAG_MASK_HAND) ||
                                             (eye_preset_hand(c) & (EYE_PRE_MASK_HW | EYE_PRE_MASK_CORNER))))
        put(p, " (hand)");
      else if((c->mask_shape != EYE_MASK_OFF) && (c->flags & EYE_FLAG_MASK_REL))
        put(p, " (ref)");
      return (c->mask_shape == EYE_MASK_OFF) ? UI_SET_T_OFF : UI_SET_T_ON;

    case UI_EYE_R_DISPLAY:
      put(p, (c->display & EYE_DISP_CLASSIC) ? "Classic" :
             ((c->display & EYE_DISP_PAL) == EYE_PAL_MONO) ? "Graded green" :
             ((c->display & EYE_DISP_PAL) == EYE_PAL_LUMA) ? "Graded teal" : "Graded heat");
      return UI_SET_T_ON;

    case UI_EYE_R_GUIDES:
      //Classic draws its own threshold / band lines whatever this says: grey there
      put(p, (c->display & EYE_DISP_NOGUIDES) ? "Off" : "On");
      return ((c->display & (EYE_DISP_NOGUIDES | EYE_DISP_CLASSIC)) ? UI_SET_T_OFF : UI_SET_T_ON);

    case UI_EYE_R_TRACE:
      //Classic is dots whatever this says: grey there
      put(p, (c->display & EYE_DISP_LINES) ? "Lines (drawn)" : (c->display & EYE_DISP_SHARP) ? "Dots (measured)"
                                                                                         : "Glow (measured)");
      return (c->display & EYE_DISP_CLASSIC) ? UI_SET_T_OFF : UI_SET_T_ON;

    case UI_EYE_R_AUTO:
      put(p, (c->flags & EYE_FLAG_AUTO_OFF) ? "Off" : "On (at start)");
      return (c->flags & EYE_FLAG_AUTO_OFF) ? UI_SET_T_OFF : UI_SET_T_ON;

    case UI_EYE_R_MARGIN:
      if(c->mask_margin_pct > 0)
        *p++ = '+';
      p = puti(p, c->mask_margin_pct);
      put(p, " %");
      return (c->mask_shape == EYE_MASK_OFF) ? UI_SET_T_NA : UI_SET_T_ON;

    default:
      return UI_SET_T_NA;
  }
}

//----------------------------------------------------------------------------------------------------------------------------------
// Steps

static const uint32 ui_eye_nominal_ladder[] = { 125000, 250000, 500000, 1000000 };
static const uint32 ui_eye_data_ladder[]    = { 0, 1000000, 2000000, 4000000, 5000000, 8000000 };

#define LADDER_N(l)   (sizeof(l) / sizeof((l)[0]))

//The next ladder value after v in direction dir (values that are not on the ladder step to their neighbour), skipping
//the values ok() refuses; 0 and *out unchanged at the end
static int ladder_next(const uint32 *l, uint32 n, uint32 v, int dir, uint32 lo, uint32 *out)
{
  uint32 i;

  if(dir > 0)
  {
    for(i = 0; i < n; i++)
      if((l[i] > v) && ((l[i] == 0) || (l[i] >= lo)))
      {
        *out = l[i];
        return 1;
      }
  }
  else
  {
    for(i = n; i > 0; i--)
      if((l[i - 1] < v) && ((l[i - 1] == 0) || (l[i - 1] >= lo)))
      {
        *out = l[i - 1];
        return 1;
      }
  }

  return 0;
}

int ui_eye_step(const eye_cfg *cur, int row, int dir, eye_cfg *req, uint32_t *mask)
{
  char   v[24];
  int32  t;
  uint32 u;

  *req  = *cur;
  *mask = 0;

  if(ui_eye_value(row, cur, v) == UI_SET_T_NA)
    return 0;

  switch(row)
  {
    case UI_EYE_R_NOMINAL:
      if(!ladder_next(ui_eye_nominal_ladder, LADDER_N(ui_eye_nominal_ladder), cur->nominal_bps, dir, 0, &u))
        return 0;
      req->nominal_bps = u;

      //A data rate below the new nominal one has no place: classic CAN
      if(req->data_bps && (req->data_bps < u))
        req->data_bps = 0;
      *mask = EYE_M_RATES;
      break;

    case UI_EYE_R_DATA:
      if(!ladder_next(ui_eye_data_ladder, LADDER_N(ui_eye_data_ladder), cur->data_bps, dir, cur->nominal_bps, &u))
        return 0;
      req->data_bps = u;
      *mask = EYE_M_RATES;
      break;

    case UI_EYE_R_PHASE:
      req->phase = (cur->phase == EYE_PHASE_DATA) ? EYE_PHASE_NOMINAL : EYE_PHASE_DATA;
      *mask = EYE_M_PHASE;
      break;

    case UI_EYE_R_PROBE:
    {
      eye_cfg d;

      eye_cfg_defaults(&d, (uint8)((cur->probe + 1) % 3));
      eye_cfg_mask_defaults(&d, (cur->flags & EYE_FLAG_MASK_REL) ? 1 : 0);      //fw 0.4.16: the mask mode's own values
      req->probe         = d.probe;
      req->threshold_mv  = d.threshold_mv;
      req->hysteresis_mv = d.hysteresis_mv;
      req->band_lo_mv    = d.band_lo_mv;
      req->band_hi_mv    = d.band_hi_mv;
      req->v_min_mv      = d.v_min_mv;
      req->v_max_mv      = d.v_max_mv;
      req->mask_vc_mv    = d.mask_vc_mv;
      req->mask_hh_mv    = d.mask_hh_mv;
      *mask = EYE_M_PROBE | EYE_M_LEVELS | EYE_M_RANGE | EYE_M_MASK;
      break;
    }

    case UI_EYE_R_CLOCK:
      req->clock = (cur->clock == EYE_CLOCK_FIXED) ? EYE_CLOCK_RECOVERED : EYE_CLOCK_FIXED;
      *mask = EYE_M_CLOCK;
      break;

    case UI_EYE_R_THRESHOLD:
      //50 mV steps on the 50 mV grid (a value set by the host joins the grid at its first step), inside the range
      t = (int32)cur->threshold_mv;
      t = (dir > 0) ? (t - ((t % 50 + 50) % 50) + 50) : (t - (((t % 50 + 50) % 50) ? ((t % 50 + 50) % 50) : 50));
      if((t < cur->v_min_mv) || (t > cur->v_max_mv))
        return 0;
      req->threshold_mv = (int16)t;
      *mask = EYE_M_LEVELS;
      break;

    case UI_EYE_R_SP:
    {
      uint16 *sp = (cur->phase == EYE_PHASE_DATA) ? &req->sp_data_pm : &req->sp_nominal_pm;

      t = (int32)*sp;
      t = (dir > 0) ? (t - t % 25 + 25) : (t - ((t % 25) ? t % 25 : 25));
      if((t < 100) || (t > 950))
        return 0;
      *sp = (uint16)t;
      *mask = EYE_M_SAMPLE_POINT;
      break;
    }

    case UI_EYE_R_MASK:
    {
      //fw 0.4.16: Hexagon ISO -> Rectangle ISO -> Hexagon REL -> Rectangle REL -> Off -> Hexagon ISO. The mode goes with the shape
      //(PERSIST carries it, the engine resets the mask's centre / half height and clears the eye on a change)
      uint8 rel = (uint8)((cur->flags & EYE_FLAG_MASK_REL) ? 1 : 0), shape = cur->mask_shape;

      if(shape == EYE_MASK_OFF)
      {
        shape = EYE_MASK_HEX;
        rel   = 0;
      }
      else if(shape == EYE_MASK_HEX)
        shape = EYE_MASK_RECT;
      else if(!rel)
      {
        shape = EYE_MASK_HEX;
        rel   = 1;
      }
      else
        shape = EYE_MASK_OFF;

      req->mask_shape = shape;
      req->flags      = (uint8)((cur->flags & ~EYE_FLAG_MASK_REL) | (rel ? EYE_FLAG_MASK_REL : 0));
      *mask = EYE_M_MASK | EYE_M_PERSIST;
      break;
    }

    case UI_EYE_R_MARGIN:
      t = (int32)cur->mask_margin_pct;
      t = (dir > 0) ? (t - ((t % 10 + 10) % 10) + 10) : (t - (((t % 10 + 10) % 10) ? ((t % 10 + 10) % 10) : 10));
      if((t < -50) || (t > 100))
        return 0;
      req->mask_margin_pct = (int16)t;
      *mask = EYE_M_MASK;
      break;

    case UI_EYE_R_DISPLAY:
      //Graded heat -> green -> teal -> Classic -> Graded heat; the intensity and spread bits stay
      if(cur->display & EYE_DISP_CLASSIC)
        req->display = (uint8)(cur->display & ~(EYE_DISP_CLASSIC | EYE_DISP_PAL));
      else if((cur->display & EYE_DISP_PAL) + 1 < EYE_PAL_COUNT)
        req->display = (uint8)(cur->display + 1);
      else
        req->display = (uint8)((cur->display & ~EYE_DISP_PAL) | EYE_DISP_CLASSIC);
      *mask = EYE_M_PERSIST;
      break;

    case UI_EYE_R_GUIDES:
      req->display = (uint8)(cur->display ^ EYE_DISP_NOGUIDES);
      *mask = EYE_M_PERSIST;
      break;

    case UI_EYE_R_AUTO:
      req->flags = (uint8)(cur->flags ^ EYE_FLAG_AUTO_OFF);
      *mask = EYE_M_PERSIST;
      break;

    case UI_EYE_R_TRACE:
      //Dots -> Glow -> Lines -> Dots (Lines sharp: the drawn lines without glow)
      if(cur->display & EYE_DISP_LINES)
        req->display = (uint8)(cur->display | EYE_DISP_SHARP) & (uint8)~EYE_DISP_LINES;
      else if(cur->display & EYE_DISP_SHARP)
        req->display = (uint8)(cur->display & ~EYE_DISP_SHARP);
      else
        req->display = (uint8)(cur->display | EYE_DISP_LINES | EYE_DISP_SHARP);
      *mask = EYE_M_PERSIST;
      break;

    default:
      return 0;
  }

  //No data phase left (classic CAN, or data = nominal): the nominal phase is shown
  if((req->phase == EYE_PHASE_DATA) && (req->data_bps <= req->nominal_bps))
  {
    req->phase = EYE_PHASE_NOMINAL;
    *mask |= EYE_M_PHASE;
  }

  return 1;
}

void ui_eye_defaults_req(const eye_cfg *cur, eye_cfg *req, uint32_t *mask)
{
  *req  = *cur;
  *mask = EYE_M_DEFAULTS;
}

char *ui_eye_hand_names(char *p, uint8 hand)
{
  int first = 1;

  p[0] = 0;

#define HAND_NAME(bit, s) if(hand & (bit)) { if(!first) p = put(p, ", "); p = put(p, s); first = 0; }
  HAND_NAME(EYE_PRE_SP_NOMINAL, "SP nominal")
  HAND_NAME(EYE_PRE_SP_DATA, "SP data")
  HAND_NAME(EYE_PRE_SP_TOL, "tolerance")
  HAND_NAME(EYE_PRE_MASK_HW, "mask width")
  HAND_NAME(EYE_PRE_MASK_CORNER, "mask corner")
#undef HAND_NAME

  return p;
}

int ui_eye_preset_dialog(const eye_cfg *cur, const eye_cfg *req, uint32_t mask, ui_eye_pre *d)
{
  eye_cfg  n;
  uint32_t eff;
  char    *p;

  if(eye_cfg_merge(cur, mask, 0, req, &n, &eff) != -1)
    return 0;

  if((n.sp_nominal_pm == cur->sp_nominal_pm) && (n.sp_data_pm == cur->sp_data_pm) && (n.sp_tol_ppm == cur->sp_tol_ppm) &&
     (n.mask_hw_pm == cur->mask_hw_pm) && (n.mask_corner_pm == cur->mask_corner_pm))
    return 0;

  p = put(d->title, "Preset for ");
  p = ui_eye_fmt_bps(p, n.nominal_bps);
  if(n.data_bps)
  {
    p = put(p, " / ");
    ui_eye_fmt_bps(p, n.data_bps);
  }

  p = put(d->line[0], "Sample point ");
  p = put_dec(p, n.sp_nominal_pm, 10);
  p = put(p, " / ");
  p = put_dec(p, n.sp_data_pm, 10);
  p = put(p, " %, tolerance ");
  p = putu(p, n.sp_tol_ppm);
  put(p, " ppm");

  p = put(d->line[1], "Mask half width ");
  p = put_dec(p, n.mask_hw_pm, 10);
  p = put(p, " %, corner ");
  p = put_dec(p, n.mask_corner_pm, 10);
  put(p, " %");

  p = put(d->line[2], "Kept as set by hand: ");
  if(eye_preset_hand(&n))
    ui_eye_hand_names(p, eye_preset_hand(&n));
  else
    put(d->line[2], "Nothing is set by hand");

  d->text.title       = d->title;
  d->text.lines[0]    = d->line[0];
  d->text.lines[1]    = d->line[1];
  d->text.lines[2]    = d->line[2];
  d->text.nlines      = 3;
  d->text.cancel      = "Cancel";
  d->text.action      = "Apply";
  d->text.destructive = 0;
  return 1;
}

const ui_dlg_text ui_eye_dlg_defaults =
{
  "Eye defaults?",
  { "Every eye setting goes back to its default for the probe mode",
    "in use; the rates stay and what depends on them is set to",
    "their preset. The eye and its counters are cleared." },
  3, "Cancel", "Restore", 1
};

//mV as volts with two decimals: 1050 -> "1.05 V", -30 -> "-0.03 V"
static char *put_volts_sp(char *p, int32 mv)
{
  uint32 a = (uint32)((mv < 0) ? -mv : mv), cv = (a + 5) / 10;

  if((mv < 0) && cv)
    *p++ = '-';

  p = putu(p, cv / 100);
  *p++ = '.';
  *p++ = (char)('0' + (cv / 10) % 10);
  *p++ = (char)('0' + cv % 10);
  return put(p, " V");
}

//Takes ", trigger set" out of the line (p = its end, trig_at = where it would start); returns the new end
static char *drop_trigger(char *buf, char *trig_at, char *p)
{
  static const char t[] = ", trigger set";
  uint32 i;

  (void)buf;

  for(i = 0; i < sizeof(t) - 1; i++)
    if(trig_at[i] != t[i])
      return p;

  for(i = 0; trig_at[sizeof(t) - 1 + i]; i++)
    trig_at[i] = trig_at[sizeof(t) - 1 + i];

  trig_at[i] = 0;
  return trig_at + i;
}

int ui_eye_auto_text(const eye_cfg *c, uint8 why, char *buf)
{
  uint8 st = c->auto_status;
  char *p  = put(buf, "Auto setup: ");
  char *trig_at = p;

  if(st & EYE_AUTO_LEVELS)
  {
    eye_cfg r = *c;

    p = put(p, "Th ");
    p = put_volts_sp(p, c->threshold_mv);
    p = put(p, ", hyst ");
    p = put_volts_sp(p, c->hysteresis_mv);

    //The data rate (P3) comes after the levels. The line has room for about 88 characters (728 px of 8 px glyphs): a failed
    //rate drops "trigger set" and the mask's text is the short one
    r.phase = EYE_PHASE_DATA;

    if(st & EYE_AUTO_RATE_FAIL)
    {
      p = put(p, (why == EYE_RATE_WHY_FEW) ? "; no data phase seen, kept " :
                 (why == EYE_RATE_WHY_SNAP) ? "; data rate unusual, kept " :
                 (why == EYE_RATE_WHY_HAND) ? "; bus rate differs, kept " : "; data rate unknown, kept ");
      p = ui_eye_ctrl_value(p, &r);
    }
    else
    {
      trig_at = p;

      //fw 0.4.9: with a re-estimated rate that is the news: the trigger text stays out (the line has room for about 88)
      p = put(p, ((st & EYE_AUTO_TRIGGER) && (why != EYE_RATE_WHY_REEST) && (why != EYE_RATE_WHY_RELV)) ? ", trigger set" : "");

      //fw 0.4.12: the level watch measured the bus levels again: that is the news (and the phase text, said before, stays out)
      if(why == EYE_RATE_WHY_RELV)
        p = put(p, ", re-measured levels");

      if((why == EYE_RATE_WHY_RELV) && (st & EYE_AUTO_MASK_WARN))
        ;                                                         //(the long line: the levels and the mask warning are the news)
      else if(st & EYE_AUTO_MEASURING)
        p = put(p, ", measuring rate...");
      else if(st & EYE_AUTO_CANCELLED)
        p = put(p, ", data rate set by hand");
      else
      {
        //fw 0.4.9: the running watch replaced the rate after the bus changed it
        p = put(p, (why == EYE_RATE_WHY_REEST) ? ", re-estimated data " : ", data ");
        p = ui_eye_ctrl_value(p, &r);
        p = put(p, c->rate_hand ? " (checked)" : " (auto)");

        //fw 0.4.7: the phase Auto setup chose once the bus confirmed the data rate
        if((c->phase == EYE_PHASE_DATA) && !(c->flags & EYE_FLAG_PHASE_HAND) && (why != EYE_RATE_WHY_RELV) &&
           !((why == EYE_RATE_WHY_REEST) && (st & EYE_AUTO_MASK_WARN)))     //the long line's phase text goes first
          p = put(p, ", phase data");
      }

      //fw 0.4.7: the mask Auto setup centred on the levels (fw 0.4.16: only in Auto-Track, ", mask REL"; ISO Fixed names it ", mask ISO":
      //Auto setup measured the levels and left the mask where the standard puts it)
      if((c->mask_shape != EYE_MASK_OFF) && !(c->flags & EYE_FLAG_MASK_HAND) && !(st & EYE_AUTO_MASK_WARN))
        p = put(p, (c->flags & EYE_FLAG_MASK_REL) ? ", mask REL" : ", mask ISO");
    }

    if(st & EYE_AUTO_MASK_WARN)
      p = put(p, "; mask does not fit");

    //Too long for the line: the trigger text goes (it is the one the levels line can do without)
    if(((p - buf) > UI_EYE_AT_MAX) && !(st & EYE_AUTO_RATE_FAIL))
      p = drop_trigger(buf, trig_at, p);

    //fw 0.4.11: the display range Auto setup set from the levels; said when the line has room (it may take the trigger text's
    //place, never the other way round, and never goes over the 88 characters)
    if(!(c->flags & EYE_FLAG_RANGE_HAND))
    {
      if(((p - buf) + 12 > UI_EYE_AT_MAX) && !(st & EYE_AUTO_RATE_FAIL))
        p = drop_trigger(buf, trig_at, p);

      if((p - buf) + 12 <= UI_EYE_AT_MAX)
        p = put(p, ", range auto");
    }

    return (st & (EYE_AUTO_MASK_WARN | EYE_AUTO_RATE_FAIL)) ? UI_EYE_AT_WARN : UI_EYE_AT_INFO;
  }

  if(st & EYE_AUTO_NO_SIGNAL)
  {
    put(p, (st & EYE_AUTO_MEASURING) ? "no signal yet: two bus levels not found" :
                                       "no signal found; levels left as set");
    return UI_EYE_AT_WARN;
  }

  if(st & EYE_AUTO_MEASURING)
  {
    put(p, "200 MS/s, 16k record, Auto trigger; measuring bus levels...");
    return UI_EYE_AT_INFO;
  }

  if(st & EYE_AUTO_CANCELLED)
  {
    put(p, "levels set by hand");
    return UI_EYE_AT_INFO;
  }

  if(st & EYE_AUTO_PRESET)
  {
    put(p, "200 MS/s, 16k record, Auto trigger");
    return UI_EYE_AT_INFO;
  }

  buf[0] = 0;
  return UI_EYE_AT_NONE;
}

const char *ui_eye_refusal(int bad)
{
  switch(bad)
  {
    case 38: return "Not set: the mask would reach past the bit. Narrow it or move the sample point.";
    case 16: return "Not set: the data phase needs a data rate above the nominal rate.";
    case 12: return "Not set: the data rate must be off or at least the nominal rate.";
    default: return "Not set: the eye refused this value.";
  }
}

//----------------------------------------------------------------------------------------------------------------------------------
// canfd-render: the CTRL slot's key, the guides

uint32 ui_eye_ctrl_key(const eye_cfg *c)
{
  return ((c->phase == EYE_PHASE_DATA) && c->data_bps) ? c->data_bps : c->nominal_bps;
}

//mV as volts with two decimals ("0.90V", "-0.25V")
static char *put_volts(char *p, int32 mv, int unit)
{
  uint32 a = (uint32)((mv < 0) ? -mv : mv), cv = (a + 5) / 10;

  if((mv < 0) && cv)
    *p++ = '-';
  p = putu(p, cv / 100);
  *p++ = '.';
  *p++ = (char)('0' + (cv / 10) % 10);
  *p++ = (char)('0' + cv % 10);
  return put(p, unit ? "V" : "");
}

int ui_eye_guide(int which, const eye_cfg *c, int32 *v, int32 *v2, char *buf)
{
  int    low_dom = c->probe == EYE_PROBE_CH2;
  int32  h = (c->mask_hh_mv * (100 + c->mask_margin_pct) + 50) / 100;
  uint32 sp = eye_cfg_sp_pm(c);
  char  *p = buf;

  *v2 = 0;
  buf[0] = 0;

  switch(which)
  {
    case UI_EYE_G_DOM:
    case UI_EYE_G_REC:
      *v = ((which == UI_EYE_G_DOM) != low_dom) ? c->band_hi_mv : c->band_lo_mv;
      p = put(p, (which == UI_EYE_G_DOM) ? "Dom " : "Rec ");
      put_volts(p, *v, 1);
      return 1;

    case UI_EYE_G_TH:
      *v = c->threshold_mv;
      put_volts(put(p, "Th "), *v, 1);
      return 1;

    case UI_EYE_G_MASK:
      if(c->mask_shape == EYE_MASK_OFF)
        return 0;
      *v  = c->mask_vc_mv - h;
      *v2 = c->mask_vc_mv + h;
      p = put_volts(put(p, "Mask "), *v, 0);
      *p++ = '-';
      p = put_volts(p, *v2, 1);
      //fw 0.4.16: the mode after the extent: ISO (absolute, 0.5 .. 0.9 V), hand (moved by hand), REL (Auto-Track reference mask)
      put(p, (c->flags & EYE_FLAG_MASK_REL) ? ((c->flags & EYE_FLAG_MASK_HAND) ? " REL hand" : " REL") :
             ((c->flags & EYE_FLAG_MASK_HAND) ? " hand" : " ISO"));
      return 1;

    case UI_EYE_G_SP:
      *v = (int32)sp;
      p = put(p, "SP ");
      p = put_dec(p, sp, 10);
      put(p, "%");
      return 1;

    default:
      return 0;
  }
}

//fw 0.4.16: the vertical scale (ui_eye.h)
int ui_eye_vticks(const eye_cfg *c, int32 *first_mv, int32 *step_mv)
{
  static const int32 ladder[8] = { 100, 200, 500, 1000, 2000, 5000, 10000, 20000 };
  int32 span = (int32)c->v_max_mv - c->v_min_mv, st = ladder[7], f, n = 0;
  int   i;

  for(i = 0; i < 8; i++)
    if(span <= 10 * ladder[i])
    {
      st = ladder[i];
      break;
    }

  f = (c->v_min_mv >= 0) ? ((c->v_min_mv + st - 1) / st) * st : -(((-(int32)c->v_min_mv) / st) * st);

  for(i = 0; f + i * st <= c->v_max_mv; i++)
    n++;

  *first_mv = f;
  *step_mv  = st;
  return (n > UI_EYE_VT_MAX) ? UI_EYE_VT_MAX : n;
}

char *ui_eye_vtick_label(char *buf, int32 mv)
{
  char  *p = buf;
  uint32 a = (uint32)((mv < 0) ? -mv : mv), f = a % 1000;

  if(!a)
  {
    *p++ = '0';
    *p = 0;
    return p;
  }

  if(mv < 0)
    *p++ = '-';

  p = putu(p, a / 1000);

  if(f)
  {
    *p++ = '.';
    *p++ = (char)('0' + f / 100);

    if(f % 100)
    {
      *p++ = (char)('0' + (f / 10) % 10);

      if(f % 10)
        *p++ = (char)('0' + f % 10);
    }
  }

  *p++ = 'V';
  *p = 0;
  return p;
}

void ui_eye_scale_text(const eye_cfg *c, char *buf)
{
  int32  f, st;
  uint32 a, fr;
  char  *p = put(buf, (c->probe == EYE_PROBE_CH1) ? "CH1 " : (c->probe == EYE_PROBE_CH2) ? "CH2 " : "diff ");

  (void)ui_eye_vticks(c, &f, &st);
  a  = (uint32)st / 1000;
  fr = (uint32)st % 1000;
  p = putu(p, a);

  if(fr)
  {
    *p++ = '.';
    *p++ = (char)('0' + fr / 100);

    if(fr % 100)
      *p++ = (char)('0' + (fr / 10) % 10);
  }

  put(p, " V/div");
}

void ui_eye_label_ys(const uint32 line_y[3], int mask, uint32 y_top, uint32 y_bot, uint32 out[4])
{
  uint32 ly[3], i, n, first = 0, last = 0;
  int    done[3] = { 0, 0, 0 };

  for(i = 0; i < 3; i++)
    ly[i] = (line_y[i] > y_top + UI_EYE_LABEL_H) ? line_y[i] - UI_EYE_LABEL_H : line_y[i] + 2;

  for(i = 0; i < 3; i++)
  {
    int k = -1;

    for(n = 0; n < 3; n++)
      if(!done[n] && ((k < 0) || (ly[n] < ly[k])))
        k = (int)n;
    out[k] = (i && (ly[k] < last + UI_EYE_LABEL_H)) ? last + UI_EYE_LABEL_H : ly[k];
    if(!i)
      first = out[k];
    last = out[k];
    done[k] = 1;
  }

  out[3] = 0;
  if(mask)
    out[3] = ((last + 2 * UI_EYE_LABEL_H <= y_bot) || (first < y_top + UI_EYE_LABEL_H)) ? last + UI_EYE_LABEL_H
                                                                                        : first - UI_EYE_LABEL_H;
}

//----------------------------------------------------------------------------------------------------------------------------------
// fw 0.4.13: signal quality as text (ui_eye.h)

static const char *const q_names[EYE_QM_N]  = { "Mask margin", "Eye width", "Eye height", "TIE pk-pk" };
static const char *const q_short[EYE_QM_N]  = { "Margin", "Width", "Height", "TIE" };
static const char *const q_grades[4]        = { "--", "GOOD", "WARN", "BAD" };

//v / div with exactly as many decimals as div has zeros (div 10, 100 or 1000): 857 / 1000 -> "0.857", 800 / 1000 -> "0.800"
static char *put_fix(char *p, uint32 v, uint32 div)
{
  uint32 f = v % div, d;

  p = putu(p, v / div);
  *p++ = '.';

  for(d = div / 10; d; d /= 10)
  {
    *p++ = (char)('0' + f / d);
    f %= d;
  }

  *p = 0;
  return p;
}

//A signed percentage, "+35%", "-12%", "+100%+" from the screen's cap
static char *put_margin(char *p, int32 pct)
{
  if(pct >= EYE_Q_SHOW_MAX_PCT)
    return put(p, "+100%+");

  if(pct >= 0)
    *p++ = '+';

  p = puti(p, pct);
  return put(p, "%");
}

//Per mille as hundredths ("0.86"), the screen's width figure
static char *put_hund(char *p, int32 pm)
{
  return put_fix(p, (uint32)(((pm < 0) ? 0 : pm) + 5) / 10, 100);
}

static char *put_pct_pm(char *p, int32 pm)
{
  p = puti(p, (pm >= 0) ? (pm + 5) / 10 : -((-pm + 5) / 10));
  return put(p, "%");
}

//The deciding metric's value for the badge
static char *put_metric(char *p, const eye_quality *q, int m)
{
  switch(m)
  {
    case EYE_QM_MARGIN: return put_margin(p, q->margin_pct);
    case EYE_QM_WIDTH:  p = put_hund(p, q->width_pm); return put(p, " UI");
    case EYE_QM_HEIGHT: return put_pct_pm(p, q->height_pm);
    default:            p = put_fix(p, q->tie_pp_pm, 10); return put(p, "% UI");
  }
}

int ui_eye_q_badge(const eye_quality *q, char *buf)
{
  char *p;

  //fw 0.4.14: the gate shut: COLLECTING / N/A in grey, never a grade
  switch(q->gate)
  {
    case EYE_QG_FEW:
      p = put(buf, "COLLECTING ");
      p = putu(p, (q->wfm_tested < EYE_Q_GATE_WFM) ? q->wfm_tested : EYE_Q_GATE_WFM);
      p = put(p, "/");
      putu(p, EYE_Q_GATE_WFM);
      return EYE_Q_NONE;
    case EYE_QG_AUTO:   put(buf, "COLLECTING - Auto setup"); return EYE_Q_NONE;
    case EYE_QG_COOL:   put(buf, "COLLECTING - re-measured"); return EYE_Q_NONE;
    case EYE_QG_RATE:   put(buf, "N/A - rate mismatch"); return EYE_Q_NONE;
    case EYE_QG_NODATA: put(buf, "N/A - no data phase"); return EYE_Q_NONE;
    case EYE_QG_CLIP:   put(buf, "N/A - clipped"); return EYE_Q_NONE;
    case EYE_QG_NOSIG:  put(buf, "N/A - no signal"); return EYE_Q_NONE;           //fw 0.4.19
    default: break;
  }

  //fw 0.4.16: the Auto-Track mask is a reference, not a standard check: no grade colour, "REF - Margin +35%" in the neutral tone
  if(q->ref)
  {
    p = put(buf, q->provisional ? "Prov. REF" : "REF");

    if(q->valid & EYE_QV_MARGIN)
    {
      p = put(p, " - Margin ");
      put_margin(p, q->margin_pct);
    }
    else if(q->grade == EYE_Q_NONE)
      put(p, " --");

    return EYE_Q_REF;
  }

  if(q->grade == EYE_Q_NONE)
  {
    put(buf, "Quality --");
    return EYE_Q_NONE;
  }

  p = put(buf, q->provisional ? "Prov. " : "");
  p = put(p, q_grades[q->grade]);

  if(q->decider < EYE_QM_N)
  {
    p = put(p, " - ");
    p = put(p, q_short[q->decider]);
    p = put(p, " ");
    put_metric(p, q, q->decider);
  }

  return q->grade;
}

//The bar scale of a metric: the value at the empty end and at the full end (units of the metric; TIE runs backwards)
static int32 q_bar(int32 v, int32 lo, int32 hi, int rev)
{
  int32 f = (v - lo) * 1000 / (hi - lo);

  f = (f < 0) ? 0 : (f > 1000) ? 1000 : f;
  return rev ? 1000 - f : f;
}

void ui_eye_q_row(int m, const eye_quality *q, ui_eye_qrow *o)
{
  static const int32 lo[EYE_QM_N] = { -20, 400, 300, 0 }, hi[EYE_QM_N] = { 60, 1000, 1000, 500 };
  char *p;
  int32 v = 0;

  o->name[0] = o->value[0] = o->crit[0] = 0;
  o->tone     = ((m >= 0) && (m < EYE_QM_N) && !q->ref) ? q->mgrade[m] : EYE_Q_NONE;      //fw 0.4.16: REF: no grade colours or words
  o->deciding = (uint8)((q->grade != EYE_Q_NONE) && (q->decider == m) && !q->ref);
  o->fill_pm  = o->warn_pm = o->good_pm = -1;

  if((m < 0) || (m >= EYE_QM_N))
    return;

  put(o->name, q_names[m]);

  //The criteria in force
  p = put(o->crit, "good ");
  p = put(p, (m == EYE_QM_TIE) ? "<= " : ">= ");

  switch(m)
  {
    case EYE_QM_MARGIN:
      p = put_margin(p, q->good[m]);
      p = put(p, ", warn >= ");
      p = put_margin(p, q->warn[m]);
      break;
    case EYE_QM_WIDTH:
      p = put_hund(p, q->good[m]);
      p = put(p, " UI, warn >= ");
      p = put_hund(p, q->warn[m]);
      p = put(p, " UI");
      break;
    case EYE_QM_HEIGHT:
      p = put_pct_pm(p, q->good[m]);
      p = put(p, ", warn >= ");
      p = put_pct_pm(p, q->warn[m]);
      p = put(p, " of the swing");
      break;
    default:
      p = put_fix(p, (uint32)q->good[m], 10);
      p = put(p, "%, warn <= ");
      p = put_fix(p, (uint32)q->warn[m], 10);
      p = put(p, "% UI");
      break;
  }

  if(q->hand & (1u << m))
    put(p, " (hand)");

  if(!(q->valid & (1u << m)))
  {
    //Why there is no value
    put(o->value, "--");
    put(o->crit, (m == EYE_QM_MARGIN) ? (q->wfm_tested ? "needs a mask (Setup > Mask)" : "waiting for a waveform") :
                 (m == EYE_QM_HEIGHT) ? (q->wfm_tested ? "needs the bus levels of Auto setup" : "waiting for a waveform") :
                 (m == EYE_QM_TIE)    ? (q->wfm_tested ? "needs 20 edges" : "waiting for a waveform") :
                                        "waiting for a waveform");
    return;
  }

  p = o->value;

  switch(m)
  {
    case EYE_QM_MARGIN:
      put_margin(p, q->margin_pct);
      v = q->margin_pct;
      break;
    case EYE_QM_WIDTH:
      p = put_fix(p, q->width_pm, 1000);
      put(p, " UI");
      v = q->width_pm;
      break;
    case EYE_QM_HEIGHT:
      p = put_volts_sp(p, q->height_mv);
      p = put(p, " (");
      p = put_pct_pm(p, q->height_pm);
      put(p, ")");
      v = q->height_pm;
      break;
    default:
      p = put_fix(p, q->tie_pp_pm, 10);
      p = put(p, "% UI (");
      p = put_fix(p, (q->tie_pp_ps + 50) / 100, 10);
      put(p, " ns)");
      v = q->tie_pp_pm;
      break;
  }

  o->fill_pm = (int16)q_bar(v, lo[m], hi[m], m == EYE_QM_TIE);
  o->warn_pm = (int16)q_bar(q->warn[m], lo[m], hi[m], m == EYE_QM_TIE);
  o->good_pm = (int16)q_bar(q->good[m], lo[m], hi[m], m == EYE_QM_TIE);
}

int ui_eye_q_title(const eye_quality *q, char *buf)
{
  char *p = put(buf, "Quality: ");

  switch(q->gate)
  {
    case EYE_QG_FEW:
      p = put(p, "collecting, ");
      p = putu(p, (q->wfm_tested < EYE_Q_GATE_WFM) ? q->wfm_tested : EYE_Q_GATE_WFM);
      p = put(p, " of ");
      p = putu(p, EYE_Q_GATE_WFM);
      put(p, " waveforms before a grade");
      return EYE_Q_NONE;
    case EYE_QG_AUTO:   put(p, "collecting, Auto setup is measuring the bus levels"); return EYE_Q_NONE;
    case EYE_QG_COOL:   put(p, "collecting, the rate or the levels were just measured again"); return EYE_Q_NONE;
    case EYE_QG_RATE:   put(p, "N/A, the bit rate does not fit the bus (check the rates)"); return EYE_Q_NONE;
    case EYE_QG_NODATA: put(p, "N/A, Auto setup saw no data phase (classic CAN, idle bus)"); return EYE_Q_NONE;
    case EYE_QG_CLIP:   put(p, "N/A, samples are clipped (change the range or the scale)"); return EYE_Q_NONE;
    case EYE_QG_NOSIG:  put(p, "N/A, no signal (bus off or idle, probes, wrong channel)"); return EYE_Q_NONE;   //fw 0.4.19
    default: break;
  }

  if(q->ref)
  {
    put(p, "REF, Auto-Track mask: a reference, not a standard grade");
    return EYE_Q_REF;
  }

  if(q->grade == EYE_Q_NONE)
  {
    put(p, "no data yet");
    return EYE_Q_NONE;
  }

  p = put(p, q->provisional ? "provisional " : "");
  p = put(p, q_grades[q->grade]);

  if(q->decider < EYE_QM_N)
  {
    p = put(p, ", decided by ");
    put(p, q_names[q->decider]);
  }

  return q->grade;
}

int ui_eye_q_levels(const eye_quality *q, char *buf)
{
  char *p;

  if(!(q->valid & EYE_QV_LEVELS))
  {
    put(buf, "Levels: not measured (Auto setup measures them at a start)");
    return EYE_Q_NONE;
  }

  p = put(buf, "Dom ");
  p = put_volts_sp(p, q->dom_mv);
  p = put(p, "   Rec ");
  p = put_volts_sp(p, q->rec_mv);
  p = put(p, "   swing ");
  put_volts_sp(p, (q->dom_mv > q->rec_mv) ? q->dom_mv - q->rec_mv : q->rec_mv - q->dom_mv);
  return EYE_Q_NONE;
}

int ui_eye_q_range(const eye_quality *q, char *buf)
{
  buf[0] = 0;

  if(!(q->valid & EYE_QV_LEVELS))
    return EYE_Q_NONE;

  switch(q->dom_range)
  {
    case EYE_QD_INSIDE: put(buf, "Dominant inside 1.5 .. 3.0 V (label only, not graded)"); return EYE_Q_NONE;
    case EYE_QD_BELOW:  put(buf, "Dominant below 1.5 V: check the termination (label only)"); return EYE_Q_WARN;
    case EYE_QD_ABOVE:  put(buf, "Dominant above 3.0 V: check the termination (label only)"); return EYE_Q_WARN;
    default:            put(buf, "Dominant range 1.5 .. 3.0 V is for the differential probe"); return EYE_Q_NONE;
  }
}

int ui_eye_q_count(const eye_quality *q, char *buf)
{
  char  *p = put(buf, "Waveforms ");
  uint32 pm = q->wfm_tested ? (uint32)(((uint64)q->wfm_failed * 1000 + q->wfm_tested / 2) / q->wfm_tested) : 0;

  p = putu(p, q->wfm_tested);

  if(q->wfm_tested < EYE_Q_MIN_WFM)
  {
    p = put(p, " of ");
    p = putu(p, EYE_Q_MIN_WFM);
    p = put(p, " for a final grade");
  }

  p = put(p, ", mask failed ");
  p = putu(p, q->wfm_failed);
  p = put(p, " (");
  p = put_fix(p, pm, 10);
  put(p, "%)");
  return EYE_Q_NONE;
}

int ui_eye_q_excluded(const eye_quality *q, char *buf)
{
  char *p;

  if(!q->filter)
  {
    put(buf, "ACK edge filter off: the ACK edges are in the hits and the TIE");
    return EYE_Q_WARN;
  }

  p = put(buf, "ACK edges left out: ");
  p = putu(p, q->ack_edges);
  p = put(p, " edges, ");
  p = putu(p, q->ack_hits);
  put(p, " hits (not graded)");
  return EYE_Q_NONE;
}

//fw 0.4.17: the recessive bit width tBit(Bus) of ISO 11898-2:2016 (Figure 5, Tables 13 / 14), information only: the text is in the neutral grey, never
//graded. mark ("OK", "OK, some out", "OUT"; "" without a limit table or a value) is drawn after the text by the caller in a small marker colour; the
//returned tone is the marker's (EYE_Q_NONE without one; in Auto-Track also NONE: that mode shows no grade colours). The limits are those of the
//transceiver test circuit: a bus value is only read against them.
int ui_eye_q_recw(const eye_quality *q, char *buf, char *mark)
{
  char *p = put(buf, "Rec width ");

  mark[0] = 0;

  if(q->rw_reason == EYE_RW_R_SINGLE)
  {
    put(p, "(info): n/a, single-ended probe");
    return EYE_Q_NONE;
  }

  if(q->rw_reason == EYE_RW_R_GATE)
  {
    put(p, (q->rw_state == EYE_RW_ST_NA) ? "(info): n/a, see the badge" : "(info): collecting, see the badge");
    return EYE_Q_NONE;
  }

  if(q->rw_state != EYE_RW_ST_OK)
  {
    p = put(p, "(info): collecting, ");
    p = putu(p, q->rw_n);
    p = put(p, " of ");
    p = putu(p, EYE_RW_MIN_N);
    put(p, " pulses");
    return EYE_Q_NONE;
  }

  p = putu(p, (q->rw_mean_ps + 500) / 1000);
  p = put(p, " ns (info)  ");

  if(q->rw_table)
  {
    p = put(p, "ISO ");
    p = putu(p, q->rw_lo_ns);
    p = put(p, "-");
    p = putu(p, q->rw_hi_ns);
    p = put(p, " ns  n=");
    p = putu(p, q->rw_n);
    put(p, "  ");
    put(mark, (q->rw_cmp & EYE_RW_C_RANGE) ? "OK" : (q->rw_cmp & EYE_RW_C_MEAN) ? "OK, some out" : "OUT");

    if(q->ref)
      return EYE_Q_NONE;

    return (q->rw_cmp & EYE_RW_C_RANGE) ? EYE_Q_GOOD : (q->rw_cmp & EYE_RW_C_MEAN) ? EYE_Q_WARN : EYE_Q_BAD;
  }

  p = put(p, "no ISO limit, nominal ");
  p = putu(p, (q->rw_ui_ps + 500) / 1000);
  p = put(p, " ns  n=");
  putu(p, q->rw_n);
  return EYE_Q_NONE;
}

int ui_eye_q_refl(const eye_refl *r, int k, char *buf)
{
  //fw 0.4.16: Rec>Dom is the representative edge; Dom>Rec (aux) carries the transceiver's active-to-passive release knee and overestimates
  char *p = put(buf, k ? "Dom>Rec aux  " : "Rec>Dom  ");

  if(!r->ok[k])
  {
    if(!r->n[k])
      put(p, "no isolated edges yet (needs the levels of Auto setup)");
    else if(r->n[k] < EYE_REFL_MIN_N)
    {
      p = put(p, "collecting edges (");
      p = putu(p, r->n[k]);
      p = put(p, " of ");
      p = putu(p, EYE_REFL_MIN_N);
      put(p, ")");
    }
    else
      put(p, "edge profile not readable");

    return EYE_Q_NONE;
  }

  if(r->rt_ok[k])
  {
    p = put(p, "RT ");
    p = putu(p, (r->rt_ps[k] + 500) / 1000);
    p = put(p, " ns (");
    p = putu(p, (r->rt_ui_pm[k] + 5) / 10);
    p = put(p, "% UI)  ");
  }
  else
    p = put(p, "RT over the window  ");

  //fw 0.4.16: above 2 Mb/s no step is detected (the edge takes a quarter of the UI): "Clean" would say more than was measured
  if(!r->dist_ok)
  {
    put(p, "Step n/a (2M only)");
    return EYE_Q_NONE;
  }

  if(r->step[k])
  {
    p = put(p, "Step ");
    p = putu(p, (r->step_pm[k] + 5) / 10);
    p = put(p, "% for ");
    p = putu(p, (r->width_ps[k] + 500) / 1000);
    put(p, " ns");
    return EYE_Q_WARN;
  }

  put(p, "Clean");
  return EYE_Q_GOOD;
}

int ui_eye_q_refl_note(const eye_refl *r, char *buf)
{
  char *p;

  buf[0] = 0;

  if(!r->dist_ok)
  {
    put(buf, "Reflection distance: n/a (2M only)");
    return EYE_Q_NONE;
  }

  //fw 0.4.16: the distance comes from the Rec>Dom edge alone (Dom>Rec is auxiliary and reads long)
  if(!(r->ok[0] && r->step[0]))
    return EYE_Q_NONE;

  p = put(buf, "Est. reflection ~");
  p = put_fix(p, r->dist_dm[0], 10);
  put(p, " m (Rec>Dom; 5 ns/m round trip), not the bus length");
  return EYE_Q_NONE;
}

//----------------------------------------------------------------------------------------------------------------------------------
// fw 0.4.19: overlay page 2, "Install check" (docs/plans/canfd-eye-render.md section 24). Information only, never graded: the CAN_H / CAN_L levels
// and the common mode per state, the recessive bit width's detail, the event log's summary and the install-check hints with their source tags.

//mV as volts with three decimals: 3962 -> "3.962", -30 -> "-0.030" (no unit)
static char *put_v3(char *p, int32 mv)
{
  uint32 a = (uint32)((mv < 0) ? -mv : mv);

  if(mv < 0)
    *p++ = '-';

  p = putu(p, a / 1000);
  *p++ = '.';
  *p++ = (char)('0' + (a / 100) % 10);
  *p++ = (char)('0' + (a / 10) % 10);
  *p++ = (char)('0' + a % 10);
  *p = 0;
  return p;
}

//mV as volts with two decimals, no unit: 3962 -> "3.96"
static char *put_v2(char *p, int32 mv)
{
  uint32 a = (uint32)((mv < 0) ? -mv : mv), cv = (a + 5) / 10;

  if((mv < 0) && cv)
    *p++ = '-';

  p = putu(p, cv / 100);
  *p++ = '.';
  *p++ = (char)('0' + (cv / 10) % 10);
  *p++ = (char)('0' + cv % 10);
  *p = 0;
  return p;
}

//ms as seconds with a decimal: 12345 -> "12.3 s"
static char *put_secs(char *p, uint32 ms)
{
  p = put_fix(p, ms / 100, 10);
  return put(p, " s");
}

void ui_eye_q_page_tag(int page, char *buf)
{
  buf[0] = (char)('0' + ((page < 1) ? 1 : (page > 2) ? 2 : page));
  buf[1] = '/';
  buf[2] = '2';
  buf[3] = 0;
}

int ui_eye_q2_title(const eye_quality *q, char *buf)
{
  (void)q;
  put(buf, "Install check (information only, not graded)");
  return EYE_Q_NONE;
}

//One state's line levels: "Dom  H 3.962 V (3.91-4.02)  L 1.612 V (1.56-1.67)" (mean, then p5 to p95); mark: which mean lies outside the
//ISO 11898-2:2016 range by more than the tolerance ("OUT H", "OUT L", "OUT H+L"), "" when inside; the tone WARN with a mark
int ui_eye_q2_line(const eye_quality *q, int state, char *buf, char *mark)
{
  const int16_t *r = q->ln[state ? EYE_LN_DOM : EYE_LN_REC];
  uint8_t        bit = state ? EYE_LN_V_DOM : EYE_LN_V_REC, out = state ? (EYE_LN_OUT_H_DOM | EYE_LN_OUT_L_DOM) : (EYE_LN_OUT_H_REC | EYE_LN_OUT_L_REC);
  char          *p = put(buf, state ? "Dom  " : "Rec  ");

  mark[0] = 0;

  if(q->ln_state == EYE_LN_ST_NA)
  {
    put(p, state ? "CAN_H / CAN_L levels: n/a, single-ended probe" : "(they need the differential probe)");
    return EYE_Q_NONE;
  }

  if(!(q->ln_valid & bit))
  {
    p = put(p, "collecting, ");
    p = putu(p, q->ln_n[state ? EYE_LN_DOM : EYE_LN_REC]);
    p = put(p, " of ");
    p = putu(p, EYE_LN_MIN_N);
    put(p, " settled samples");
    return EYE_Q_NONE;
  }

  p = put(p, "H ");
  p = put_v3(p, r[EYE_LN_LINE_H + EYE_LN_F_MEAN]);
  p = put(p, " V (");
  p = put_v2(p, r[EYE_LN_LINE_H + EYE_LN_F_P5]);
  p = put(p, "-");
  p = put_v2(p, r[EYE_LN_LINE_H + EYE_LN_F_P95]);
  p = put(p, ")  L ");
  p = put_v3(p, r[EYE_LN_LINE_L + EYE_LN_F_MEAN]);
  p = put(p, " V (");
  p = put_v2(p, r[EYE_LN_LINE_L + EYE_LN_F_P5]);
  p = put(p, "-");
  p = put_v2(p, r[EYE_LN_LINE_L + EYE_LN_F_P95]);
  p = put(p, ")  ");

  if(q->ln_out & out)
  {
    uint8_t hb = state ? EYE_LN_OUT_H_DOM : EYE_LN_OUT_H_REC, lb = state ? EYE_LN_OUT_L_DOM : EYE_LN_OUT_L_REC;

    put(mark, ((q->ln_out & hb) && (q->ln_out & lb)) ? "OUT H+L" : (q->ln_out & hb) ? "OUT H" : "OUT L");
    return EYE_Q_WARN;
  }

  put(mark, "in range");
  return EYE_Q_NONE;
}

//The common mode (CAN_H + CAN_L) / 2: "Common mode  Dom 2.787 V  Rec 2.745 V  spread 90 / 80 mV" (spread = p5 to p95)
int ui_eye_q2_cm(const eye_quality *q, char *buf)
{
  char *p = put(buf, "Common mode  ");
  int   k;

  if(q->ln_state == EYE_LN_ST_NA)
  {
    put(p, "n/a, single-ended probe");
    return EYE_Q_NONE;
  }

  for(k = 1; k >= 0; k--)
  {
    const int16_t *r = q->ln[k ? EYE_LN_DOM : EYE_LN_REC];
    uint8_t        bit = k ? EYE_LN_V_DOM : EYE_LN_V_REC;

    p = put(p, k ? "Dom " : "Rec ");

    if(q->ln_valid & bit)
    {
      p = put_v3(p, r[EYE_LN_LINE_CM + EYE_LN_F_MEAN]);
      p = put(p, " V  ");
    }
    else
      p = put(p, "--  ");
  }

  p = put(p, "spread ");

  for(k = 1; k >= 0; k--)
  {
    const int16_t *r = q->ln[k ? EYE_LN_DOM : EYE_LN_REC];

    if(q->ln_valid & (k ? EYE_LN_V_DOM : EYE_LN_V_REC))
      p = putu(p, (uint32)(r[EYE_LN_LINE_CM + EYE_LN_F_P95] - r[EYE_LN_LINE_CM + EYE_LN_F_P5]));
    else
      p = put(p, "--");

    p = put(p, k ? " / " : " mV");
  }

  return EYE_Q_NONE;
}

int ui_eye_q2_iso(char *buf)
{
  put(buf, "ISO 11898-2:2016: H dom 2.75-4.5, L dom 0.5-2.25, rec 2.0-3.0 V");
  return EYE_Q_NONE;
}

int ui_eye_q2_accuracy(char *buf)
{
  put(buf, "Absolute accuracy about 0.1 V (zero error, 10X): hints only");
  return EYE_Q_NONE;
}

//The recessive bit width's detail: "Rec width: n=985, single bits not reached: 0" (see page 1 for the width)
int ui_eye_q2_recw(const eye_quality *q, char *buf)
{
  char *p = put(buf, "Rec width: ");

  if(q->rw_reason == EYE_RW_R_SINGLE)
  {
    put(p, "n/a, single-ended probe");
    return EYE_Q_NONE;
  }

  p = put(p, "n=");
  p = putu(p, q->rw_n);
  p = put(p, ", single bits not reached: ");
  putu(p, q->rw_nr);
  return (q->rw_nr && (q->rw_nr * 20 >= q->rw_n + q->rw_nr)) ? EYE_Q_WARN : EYE_Q_NONE;
}

//The event log: "Events 3, first t=12.3 s, last t=95.1 s"; "" in k = 1 without a kept worst capture
int ui_eye_q2_events(const eye_quality *q, int k, char *buf)
{
  char *p;

  buf[0] = 0;

  if(!k)
  {
    p = put(buf, "Events ");
    p = putu(p, q->ev_total);

    if(q->ev_total)
    {
      p = put(p, ", first t=");
      p = put_secs(p, q->ev_first_ms);
      p = put(p, ", last t=");
      put_secs(p, q->ev_last_ms);
    }
    else
      put(p, " (mask hits, signal lost, level steps)");

    return q->ev_total ? EYE_Q_WARN : EYE_Q_NONE;
  }

  if(!q->wr_valid)
    return EYE_Q_NONE;

  p = put(buf, "Worst capture: ");
  p = putu(p, q->wr_hits);
  p = put(p, " hits, #");
  p = putu(p, q->wr_capture);
  p = put(p, ", t=");
  put_secs(p, q->wr_t_ms);
  return EYE_Q_NONE;
}

//The hints into lines[k] (>= 96 bytes each), every one with its source tag ([2016] the standard, [meas] bench measurement, [fw] firmware
//heuristic); returns how many. r gives the reflection distance.
int ui_eye_q2_hints(const eye_quality *q, const eye_refl *r, char lines[EYE_HINT_MAX][96])
{
  uint32 k;

  for(k = 0; (k < q->hint_n) && (k < EYE_HINT_MAX); k++)
  {
    char *p = lines[k];

    switch(q->hint[k])
    {
      case EYE_HINT_NOSIG:
        put(p, "[fw] No signal: bus off or idle, probes off the bus, wrong channel");
        break;
      case EYE_HINT_RATE:
        put(p, "[fw] Bit rate does not fit the bus: check the nominal / data rate");
        break;
      case EYE_HINT_SWAP:
        put(p, "[2016] CAN_H reads below CAN_L: probes or CH1 / CH2 swapped");
        break;
      case EYE_HINT_LEVEL:
        put(p, "[2016] A line level is outside the ISO range (see OUT above)");
        break;
      case EYE_HINT_TERM_HI:
        p = put(p, "[meas] Dominant ");
        p = put_volts_sp(p, q->ln[EYE_LN_DOM][EYE_LN_LINE_H + EYE_LN_F_MEAN] - q->ln[EYE_LN_DOM][EYE_LN_LINE_L + EYE_LN_F_MEAN]);
        put(p, ", 2.4 V expected: a termination missing?");
        break;
      case EYE_HINT_LOAD_LO:
        p = put(p, "[2016] Dominant ");
        p = put_volts_sp(p, q->ln[EYE_LN_DOM][EYE_LN_LINE_H + EYE_LN_F_MEAN] - q->ln[EYE_LN_DOM][EYE_LN_LINE_L + EYE_LN_F_MEAN]);
        put(p, " under 2.0 V: extra termination or heavy load?");
        break;
      case EYE_HINT_CM:
        put(p, "[meas] Common mode noisy or shifted: ground / supply noise, stub");
        break;
      case EYE_HINT_REFL:
        p = put(p, "[fw] Reflection step");

        if(r->dist_ok)
        {
          p = put(p, " at ~");
          p = put_fix(p, r->dist_dm[0], 10);
          p = put(p, " m");
        }

        put(p, ": stub or unterminated branch?");
        break;
      case EYE_HINT_EVENTS:
        put(p, "[fw] Events logged: the fault comes and goes (loose contact?)");
        break;
      default:
        put(p, "?");
        break;
    }
  }

  return (int)k;
}

int ui_eye_q2_hint_head(const eye_quality *q, char *buf)
{
  put(buf, q->hint_n ? "Possible causes (pointers, not a verdict):" : "Possible causes: none indicated by these checks");
  return EYE_Q_NONE;
}

int ui_eye_q_inside(uint32 x, uint32 y)
{
  return (x >= UI_EYE_Q_X) && (x < UI_EYE_Q_X + UI_EYE_Q_W) && (y >= UI_EYE_Q_Y) && (y < UI_EYE_Q_Y + UI_EYE_Q_H);
}
