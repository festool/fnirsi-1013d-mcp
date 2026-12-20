//----------------------------------------------------------------------------------------------------------------------------------
// eye_setup.c - the CAN FD eye's setup page (branch canfd-ui; docs/plans/canfd-eye-design.md section 6), drawn and run on
// the device. Rows, values, steps and hit areas are ui_eye.c's (host-tested); the look is the Settings screen's
// (ui_settings_ui.c ui_page_*).
//
// Reached from the eye screen's Setup button and from the CTRL page's "Eye setup" slot. fw 0.4.18: its Study button opens the
// physical-layer pages (eye_study_ui.c). A modal page like Settings: it
// saves the screen in displaybuffer4, owns it until Back and puts it back; a host request leaves it as Back does
// (PC_UI_YIELD, docs/ui-guidelines.md section 4). Every change goes through pc_eye_cfg_apply, the function the host's
// EYE_SET_CFG runs (eye_cfg_merge's check, pc_hal_eye_cfg_set's write and clearing), so GET_CFG shows it at once and the
// page re-reads the configuration after every step: what the host set last is what the page shows.
//----------------------------------------------------------------------------------------------------------------------------------

#include "types.h"
#include "variables.h"
#include "display_lib.h"
#include "touchpanel.h"
#include "fnirsi_1013d_scope.h"
#include "pc_hooks.h"
#include "pc_hal.h"
#include "pc_cmds.h"
#include "ui_settings.h"
#include "ui_eye.h"
#include "eye_view.h"
#include "eye_study.h"
#include "ui_skin.h"

pc_session *pc_glue_session(void);       //pc_hal_scope.c (fw 0.4.20: the Eye defaults button re-arms Auto setup)

extern DISPLAYDATA displaydata;          //display_lib.c: current buffers, colours, font

static eye_cfg     es_cfg;
static const char *es_note;
static ui_eye_pre  es_pre;

//Neumorphic (v5): the accent colour of each row's group (Bus, Eye and mask, Display, Auto setup), the same rule for the group title dots
#define ES_ACC_BUS      0x005CC8F0
#define ES_ACC_EYE      0x00FFB040
#define ES_ACC_DISPLAY  0x00C08CFF
#define ES_ACC_AUTO     0x0070E0A0

static uint32 es_accent(int row)
{
  if(row == UI_EYE_R_AUTO)
    return ES_ACC_AUTO;

  if(row == UI_EYE_R_DISPLAY || row == UI_EYE_R_GUIDES || row == UI_EYE_R_TRACE)
    return ES_ACC_DISPLAY;

  return (row >= UI_EYE_R_THRESHOLD && row <= UI_EYE_R_MARGIN) ? ES_ACC_EYE : ES_ACC_BUS;
}

static void es_row(int row, int part, int pressed)
{
  const ui_eye_row *r = &ui_eye_rows[row];
  char              v[24];
  int               tone = ui_eye_value(row, &es_cfg, v);

  ui_page_accent(es_accent(row));
  ui_page_row(r->x, r->y, r->label, v, tone, r->kind == UI_EYE_K_STEP, part, pressed);
  ui_page_accent(0);
}

static void es_note_line(void)
{
  //v5 draws the note 16 px high: the stock 20 px reached 4 px into the Auto setup row (y 426), see UI_EYE_NOTE_H_SKIN
  display_set_fg_color(ui_skin_ground());
  display_fill_rect(UI_EYE_NOTE_X, UI_EYE_NOTE_Y, 800 - 2 * UI_EYE_NOTE_X, ui_skin_on == 2 ? UI_EYE_NOTE_H_SKIN : UI_EYE_NOTE_H);

  if(es_note)
    ui_page_text(UI_EYE_NOTE_X + 2, UI_EYE_NOTE_Y, ORANGE_COLOR, 16, es_note);
}

static void es_page(void)
{
  int i;

  ui_page_header(ui_eye_title, 0);

  for(i = 0; i < UI_EYE_GROUPS; i++)
  {
    if(ui_skin_on == 2)
      ui_page_group(ui_eye_groups[i].x, ui_eye_groups[i].y, i ? ES_ACC_EYE : ES_ACC_BUS, ui_eye_groups[i].title);
    else
      ui_page_text(ui_eye_groups[i].x + 2, ui_eye_groups[i].y, UI_PAGE_TEXT_DIM, 13, ui_eye_groups[i].title);
  }

  for(i = 0; i < UI_EYE_ROWS; i++)
    es_row(i, UI_SET_P_ROW, 0);

  for(i = 0; i < UI_EYE_INFO_LINES; i++)
    ui_page_text(UI_SET_COL1_X + 2, UI_EYE_INFO_Y + i * UI_EYE_INFO_DY, UI_PAGE_TEXT_DIM, 13, ui_eye_info[i]);

  ui_page_accent(ES_ACC_EYE);
  ui_page_button(UI_EYE_DEF_X, UI_EYE_DEF_Y, UI_EYE_DEF_W, UI_EYE_DEF_H, ui_eye_defaults_label, 0);
  ui_page_accent(ES_ACC_DISPLAY);
  ui_page_button(UI_EYE_STUDY_X, UI_EYE_STUDY_Y, UI_EYE_STUDY_W, UI_EYE_STUDY_H, ui_eye_study_label, 0);   //fw 0.4.18
  ui_page_accent(0);
  es_note_line();
}

void eye_setup_run(void)
{
  DISPLAYDATA save = displaydata;
  eye_cfg     req;
  uint32_t    mask, effects;
  int         t, part, bad, i;
  char        v[24];

  display_set_screen_buffer((uint16 *)maindisplaybuffer);
  display_set_destination_buffer(displaybuffer4);
  display_copy_rect_from_screen(0, 0, 800, 480);

  pc_hal_eye_cfg_get(&es_cfg);
  es_note = 0;
  es_page();

  while(1)
  {
    tp_i2c_read_status();

    //A host request leaves the page as Back does (protocol 1.23); what was changed here is kept
    if(PC_UI_YIELD())
      break;

    if(!havetouch)
      continue;

    t = ui_eye_hit(xtouch, ytouch, &part);

    if(t == UI_EYE_BACK)
    {
      ui_page_back(1);
      tp_i2c_wait_for_touch_release();
      break;
    }

    //fw 0.4.18: the Study pages (eye_study_ui.c); nothing is changed there, the setup page is drawn again on return
    if(t == UI_EYE_STUDY)
    {
      ui_page_button(UI_EYE_STUDY_X, UI_EYE_STUDY_Y, UI_EYE_STUDY_W, UI_EYE_STUDY_H, ui_eye_study_label, 1);
      tp_i2c_wait_for_touch_release();
      eye_study_run();

      if(PC_UI_YIELD())
        break;

      pc_hal_eye_cfg_get(&es_cfg);
      es_note = 0;
      es_page();
      continue;
    }

    if(t == UI_EYE_DEFAULTS)
    {
      ui_page_button(UI_EYE_DEF_X, UI_EYE_DEF_Y, UI_EYE_DEF_W, UI_EYE_DEF_H, ui_eye_defaults_label, 1);
      tp_i2c_wait_for_touch_release();

      if(ui_confirm(&ui_eye_dlg_defaults, 0))
      {
        ui_eye_defaults_req(&es_cfg, &req, &mask);
        if(pc_eye_cfg_apply(mask, 0, &req, &effects) < 0)
          pc_eye_defaults_rearm(pc_glue_session(), mask);   //fw 0.4.20: Auto setup runs again, as after an exit and a start
      }

      pc_hal_eye_cfg_get(&es_cfg);
      es_note = 0;
      es_page();
      continue;
    }

    //A grey row (no data phase, mask off) or a touch between targets: nothing happens
    if((t < 0) || (ui_eye_value(t, &es_cfg, v) == UI_SET_T_NA))
    {
      tp_i2c_wait_for_touch_release();
      continue;
    }

    es_row(t, part, 1);
    es_note = 0;

    if(ui_eye_step(&es_cfg, t, (part == UI_SET_P_MINUS) ? -1 : 1, &req, &mask))
    {
      int go = 1;

      //canfd-render: a rate step shows what the new rates bring (sample points, tolerance, mask) and applies them as one
      //set on Apply; Cancel leaves everything as it was. A step that changes none of them applies at once
      if((mask & EYE_M_RATES) && ui_eye_preset_dialog(&es_cfg, &req, mask, &es_pre))
      {
        tp_i2c_wait_for_touch_release();
        go = ui_confirm(&es_pre.text, 0);
        es_page();
      }

      if(go)
      {
        bad = pc_eye_cfg_apply(mask, 0, &req, &effects);

        if(bad >= 0)
          es_note = ui_eye_refusal(bad);
      }
    }

    pc_hal_eye_cfg_get(&es_cfg);
    tp_i2c_wait_for_touch_release();

    //Coupled rows (a probe's levels, the phase after a rate) change with it: every row again
    for(i = 0; i < UI_EYE_ROWS; i++)
      es_row(i, UI_SET_P_ROW, 0);

    es_note_line();
  }

  display_set_source_buffer(displaybuffer4);
  display_copy_rect_to_screen(0, 0, 800, 480);

  displaydata = save;
}
