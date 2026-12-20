// page_shot.c - the full-screen pages (Settings, the eye's Setup, the eye's Study) rendered on the host by the panel's own page
// code (ui_settings_ui.c, eye_setup.c, eye_study_ui.c), with the UI skin on or off. UI restyle PROTOTYPE; not part of "all".
//
// args:   settings | setup | study [page] | dialog | dialog2    [skin0 | skin1 | skin2]
// stdout: the 800 x 480 RGB565 screen
// ui_settings_ui.c and eye_setup.c are included, not linked, to reach their static page drawers.

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

#include "types.h"
#include "variables.h"
#include "display_lib.h"
#include "ui_skin.h"
#include "ui_fmt.h"

#include "ui_settings_ui.c"
#include "eye_setup.c"
#include "eye_study.h"

//dialog: ui_confirm() runs its own touch loop; the first poll writes the screen and ends the run
void tp_i2c_read_status(void)
{
  fwrite(maindisplaybuffer, 2, 800 * 480, stdout);
  exit(0);
}

int main(int argc, char **argv)
{
  int i, page = 0, mode = 0;

  for(i = 1; i < argc; i++)
  {
    if(!strcmp(argv[i], "settings")) mode = 0;
    else if(!strcmp(argv[i], "setup")) mode = 1;
    else if(!strcmp(argv[i], "study")) mode = 2;
    else if(!strcmp(argv[i], "dialog")) mode = 3;
    else if(!strcmp(argv[i], "dialog2")) mode = 4;
    else if(!strcmp(argv[i], "skin0")) ui_skin_on = 0;
    else if(!strcmp(argv[i], "skin1")) ui_skin_on = 1;
    else if(!strcmp(argv[i], "skin2")) ui_skin_on = 2;
    else if(argv[i][0] >= '1' && argv[i][0] <= '9') page = atoi(argv[i]) - 1;
  }

  display_set_dimensions(SCREEN_WIDTH, SCREEN_HEIGHT);
  display_set_screen_buffer((uint16 *)maindisplaybuffer);

  if(mode == 0)
  {
    memset(&st, 0, sizeof(st));
    st.screen = 100; st.grid = 25; st.filemsg_wait = 1; st.cursors_locked = 1; st.autoset_new = 1; st.stamp = 0; st.refs = 0;
    st.rtc_present = 1; st.rtc_on = 1; st.hour = 11; st.minute = 34; st.day = 20; st.month = 12; st.year = 26;
    draw_page();
  }
  else if(mode == 1)
  {
    eye_cfg_defaults(&es_cfg, EYE_PROBE_DIFF);
    es_cfg.nominal_bps = 500000; es_cfg.data_bps = 2000000;
    es_note = 0;
    es_page();
  }
  else if(mode >= 3)
  {
    eye_cfg_defaults(&es_cfg, EYE_PROBE_DIFF);
    es_cfg.nominal_bps = 500000; es_cfg.data_bps = 2000000;
    es_note = 0;
    es_page();
    ui_confirm((mode == 3) ? &ui_eye_dlg_defaults : &ui_dlg_restore, 0);
  }
  else
    eye_study_draw(page, -1);

  fwrite(maindisplaybuffer, 2, 800 * 480, stdout);
  return 0;
}
