//----------------------------------------------------------------------------------------------------------------------------------
// eye_study_ui.c - the Study pages of the CAN FD eye (fw 0.4.18), drawn and run on the device. The text, the geometry and the
// Prev / Next rule are eye_study.c's (host-tested); the look is the Settings screen's (ui_settings_ui.c ui_page_*).
//
// Reached from the Study button of the eye's setup page (eye_setup.c). A modal page like Setup: Prev / Next turn the pages (clamped,
// the button of an end is drawn grey and does nothing), Close and the header's Back leave; a host request leaves it as Back does
// (PC_UI_YIELD, docs/ui-guidelines.md section 4). It saves nothing and changes no setting; the caller draws its own page again.
// The page last shown is shown again on the next visit.
//----------------------------------------------------------------------------------------------------------------------------------

#include "types.h"
#include "variables.h"
#include "display_lib.h"
#include "touchpanel.h"
#include "pc_hooks.h"
#include "ui_fmt.h"
#include "ui_settings.h"
#include "eye_study.h"
#include "ui_skin.h"

#define ES_GREY_TEXT   0x00707070

static int es_page;

static void es_button(int b, int pressed)
{
  uint32      x = ES_BTN_X(b), w = ES_BTN_W;
  const char *l = eye_study_btn_label(b);

  if(eye_study_btn_live(b, es_page))
  {
    ui_page_button(x, ES_BTN_Y, w, ES_BTN_H, l, pressed);
    return;
  }

  //An end of the ladder: the box without a label (a blank, not "": the button helper reads the label's second character), the word in grey
  ui_page_button(x, ES_BTN_Y, w, ES_BTN_H, " ", 0);
  ui_page_text(x + (w - ui_text_width(&font_3, l)) / 2, ES_BTN_Y + (ES_BTN_H - 16) / 2, ES_GREY_TEXT, 16, l);
}

//The whole page: header, body, legend, the three buttons (pressed: the button drawn pressed, -1 none, ES_B_BACK the header's)
void eye_study_draw(int page, int pressed)
{
  const eye_study_page *p = &eye_study_pages[page];
  char                  h[64], n[8];
  int                   i, b;

  es_page = page;
  ui_page_header("Study", eye_study_header(h, page));

  //Skin: the lines sit in a recessed reading well
  if(ui_skin_on)
    ui_skin_inset(6, 56, 788, ES_LEGEND_Y - 60, 10, SK_WELL_T, SK_WELL_B);

  if(pressed == ES_B_BACK)
    ui_page_back(1);

  for(i = 0; i < p->n; i++)
  {
    const eye_study_line *l = &p->line[i];
    uint32                y = (uint32)eye_study_line_y(p, i);

    if(l->kind == ES_K_GAP)
      continue;

    ui_page_text(ES_X, y, eye_study_kind_colour(l->kind), 16, l->text);

    if(l->tag)
      ui_page_text(ES_RIGHT - ui_text_width(&font_3, l->tag), y, eye_study_tag_colour(l->tag), 16, l->tag);
  }

  for(i = 0; i < 2; i++)
    ui_page_text(ES_X, ES_LEGEND_Y + i * ES_LEGEND_DY, UI_PAGE_TEXT_DIM, 13, eye_study_legend[i]);

  for(b = 0; b < ES_BUTTONS; b++)
    es_button(b, b == pressed);

  //The page number in the middle of the button row
  n[0] = (char)('1' + page);
  n[1] = ' ';
  n[2] = '/';
  n[3] = ' ';
  n[4] = (char)('0' + EYE_STUDY_PAGES);
  n[5] = 0;
  ui_page_text(400 - ui_text_width(&font_5, n) / 2, ES_BTN_Y + 10, UI_PAGE_TEXT_DIM, 24, n);
}

void eye_study_run(void)
{
  int t, np;

  if((es_page < 0) || (es_page >= EYE_STUDY_PAGES))
    es_page = 0;

  eye_study_draw(es_page, -1);

  while(1)
  {
    tp_i2c_read_status();

    //A host request leaves the page as Back does (protocol 1.23)
    if(PC_UI_YIELD())
      break;

    if(!havetouch)
      continue;

    t = eye_study_hit(xtouch, ytouch);

    if((t == ES_B_CLOSE) || (t == ES_B_BACK))
    {
      if(t == ES_B_BACK)
        ui_page_back(1);
      else
        eye_study_draw(es_page, t);

      tp_i2c_wait_for_touch_release();
      break;
    }

    if(((t == ES_B_PREV) || (t == ES_B_NEXT)) && eye_study_btn_live(t, es_page))
    {
      np = eye_study_nav(es_page, (t == ES_B_PREV) ? -1 : 1);
      eye_study_draw(es_page, t);
      tp_i2c_wait_for_touch_release();
      eye_study_draw(np, -1);
      continue;
    }

    //A grey end button or a touch between targets: nothing happens
    tp_i2c_wait_for_touch_release();
  }
}
