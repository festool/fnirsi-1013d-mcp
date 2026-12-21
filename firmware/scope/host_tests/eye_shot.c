// eye_shot.c - the eye screen (eye_view.c with display_lib.c) rendered on the host: a picture of the screen for the docs and a
// check of the badge and overlay pixels (mcp/tests/test_canfd_eye_shot.py). Not part of "all".
//
// stdin:  the eye_cli input ("EYE1", n, sample_ps, captures, CFG, lut1, lut2, then ch1 / ch2 codes per capture)
// args:   "overlay" opens the quality overlay (page 1), "overlay2" its page 2 "Install check" (fw 0.4.19; the capture i is given eye_state.now_ms = 1000 + 50 i); "classic" is not needed (the CFG's display byte decides)
// stdout: the 800 x 480 RGB565 screen (little-endian u16), row-major
//
// eye_view.c is included (not linked) to reach its static engine; everything else it calls from the firmware is stubbed.

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#include "types.h"
#include "variables.h"
#include "touchpanel.h"
#include "pc_cmds.h"
#include "pc_hal.h"

//The firmware's globals the view and display_lib touch
uint32 maindisplaybuffer[SCREEN_SIZE / 2];
uint16 displaybuffertmp[SCREEN_SIZE];
SCOPESETTINGS    scopesettings;
FPGASETTINGS     fpgasettings;
volatile uint32  timer0ticks;
uint8            havetouch;
uint16           xtouch, ytouch;
const uint8      left_REF_pointer_icon[1], left_pointer_icon[1], right_pointer_icon[1], top_pointer_icon[1];

void     tp_i2c_read_status(void) {}
void     tp_i2c_wait_for_touch_release(void) {}
void     eye_setup_run(void) {}
void     pc_eye_ctrl(pc_session *s, uint8_t a) { (void)s; (void)a; }
pc_session *pc_glue_session(void) { return 0; }
void     pc_channel_eye_lut(int ch, int16_t *lut) { (void)ch; (void)lut; }
void     pc_hal_decim_current(pc_decim_cfg *c, int *w) { memset(c, 0, sizeof(*c)); *w = 0; }
uint32_t pc_hal_divider_now(void) { return 0; }
void     pc_hal_trigger_read(pc_hw_trigger *t) { memset(t, 0, sizeof(*t)); }
void     pc_hal_trigger_write(const pc_hw_trigger *t, uint8_t m) { (void)t; (void)m; }

#include "eye_view.c"

static uint8_t ch1[EYE_MAX_SAMPLES], ch2[EYE_MAX_SAMPLES];

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

int main(int argc, char **argv)
{
  uint8_t   hdr[16], cfgb[EYE_CFG_LEN], lb[1024];
  int16_t   lut1[256], lut2[256];
  uint32_t  n, ps, ncap, i, overlay = 0, steady = 0;
  eye_state *e;
  eye_cfg   c;

  for(i = 1; i < (uint32_t)argc; i++)
    if(!strcmp(argv[i], "overlay"))
      overlay = 1;
    else if(!strcmp(argv[i], "overlay2"))
      overlay = 2;
    else if(!strcmp(argv[i], "steady"))              //canfd-render: draw twice, 3 s apart: the hit flash is over in the second picture
      steady = 1;
    else if(!strncmp(argv[i], "tick=", 5))           //the clock of the first picture (ms)
      timer0ticks = (uint32_t)atoi(argv[i] + 5);

  if((fread(hdr, 1, 16, stdin) != 16) || memcmp(hdr, "EYE1", 4) || (fread(cfgb, 1, sizeof(cfgb), stdin) != sizeof(cfgb)) ||
     (fread(lb, 1, sizeof(lb), stdin) != sizeof(lb)))
    return 2;

  n = rd32(hdr + 4);
  ps = rd32(hdr + 8);
  ncap = rd32(hdr + 12);

  for(i = 0; i < 256; i++)
  {
    lut1[i] = (int16_t)(lb[2 * i] | (lb[2 * i + 1] << 8));
    lut2[i] = (int16_t)(lb[512 + 2 * i] | (lb[512 + 2 * i + 1] << 8));
  }

  display_set_dimensions(SCREEN_WIDTH, SCREEN_HEIGHT);
  e = eye_view_engine();
  eye_cfg_unpack(&c, cfgb);
  c.auto_status = cfgb[63];
  eye_set_cfg(e, &c);
  e->state = EYE_ST_RUNNING;

  for(i = 0; i < ncap; i++)
  {
    if((fread(ch1, 1, n, stdin) != n) || (fread(ch2, 1, n, stdin) != n))
      return 2;
    e->now_ms = 1000 + 50 * i;
    eye_add_capture(e, ch1, ch2, n, ps, lut1, lut2);
  }

  e->q_overlay = (uint8_t)overlay;
  eye_view_display();
  if(steady)
  {
    timer0ticks += 3000;
    eye_view_display();
  }
  fwrite(maindisplaybuffer, 2, 800 * 480, stdout);
  return 0;
}
