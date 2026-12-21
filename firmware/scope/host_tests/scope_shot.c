// scope_shot.c - the Scope screen (menu.c's chrome, scope_functions.c's cards) and the CAN FD eye screen (eye_view.c) rendered
// on the host by the firmware's own drawing code, with the UI skin (ui_skin.c) switched on or off. UI restyle PROTOTYPE; not part
// of "all". Nothing here runs on the device.
//
// args:   scope | eye | eyeov | toggle | toggleeye   [skin0 | skin1 | skin2]   (default skin1)
//         toggle / toggleeye: the REAL Settings > UI style path (ui_settings_run driven by scripted touches), see main()
// stdin:  for eye / eyeov: the eye_cli input blob ("EYE1", ...), as eye_shot.c reads it
// stdout: the 800 x 480 RGB565 screen (little-endian u16), row-major
//
// The plot area of the scope screen is a synthetic trace (the real acquisition is not on the host); the chrome is the real code.
// Link note: -Wl,--unresolved-symbols=ignore-all, as study_shot; the render never calls what is unresolved.

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

#include "types.h"
#include "variables.h"
#include "display_lib.h"
#include "ui_skin.h"
#include "ui_fmt.h"
#include "ui_meas.h"
#include "scope_functions.h"
#include "menu.h"
#include "eye_view.h"
#include "eye_core.h"
#include "ui_settings.h"
#include "ui_ctrl.h"
#include "ctrl_page.h"
#include "trig_ui.h"


void scope_draw_grid(void);
void scope_draw_grid_lines(void);

static void line_trace(uint32 color, double amp, double off, double phase)
{
  int x, py = -1;

  display_set_fg_color(color);
  for(x = 2; x < 728; x++)
  {
    double t = fmod((x + phase) / 242.0, 1.0), v;
    int    y;

    v = (t < 0.5) ? (1.0 - exp(-t * 14.0)) : (exp(-(t - 0.5) * 14.0));
    y = (int)(off - amp * v + ((x * 7919) % 5) - 2 * 0.0);
    if(py >= 0)
      display_draw_line(x - 1, py, x, y);
    py = y;
  }
}

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

static int         opt_gduty = 50, opt_gfreq = 1000;

static void defaults(void)
{
  memset(&scopesettings, 0, sizeof(scopesettings));
  memset(&fpgasettings, 0, sizeof(fpgasettings));
  ui_ms_scope_defaults(scopesettings.measuresstate[0]);
  ui_ms_scope_defaults(scopesettings.measuresstate[1]);
  scopesettings.channel1.enable = 1; scopesettings.channel2.enable = 1;
  scopesettings.channel1.magnification = 1; scopesettings.channel2.magnification = 1;
  scopesettings.triggermode = 0; scopesettings.triggeredge = 0; scopesettings.triggerchannel = 0;
  scopesettings.triggerhorizontalposition = 357; scopesettings.rightmenustate = 0;
  fpgasettings.gen_freq = opt_gfreq; fpgasettings.gen_duty = opt_gduty; fpgasettings.gen_enable = 1;
  scopesettings.channel1.color = CHANNEL1_COLOR;  scopesettings.channel1.buttonxpos = CH1_BUTTON_XPOS;
  scopesettings.channel1.touchedcolor = CH1_TOUCHED_COLOR; scopesettings.channel1.buttontext = "CH1";
  scopesettings.channel2.color = CHANNEL2_COLOR;  scopesettings.channel2.buttonxpos = CH2_BUTTON_XPOS;
  scopesettings.channel2.touchedcolor = CH2_TOUCHED_COLOR; scopesettings.channel2.buttontext = "CH2";
  scopesettings.channel1.coupling = 0; scopesettings.channel2.coupling = 0;
  scopesettings.channel1.displayvoltperdiv = 2; scopesettings.channel2.displayvoltperdiv = 2;
  scopesettings.runstate = 1;                //"RUN" chip / STOP button
  scopesettings.samplerate = 7; scopesettings.timeperdiv = 18;
  scopesettings.batterychargelevel = 17; scopesettings.batterycharging = 0;
  scopesettings.gridbrightness = 25; scopesettings.gridenable = 1;
  scopesettings.screenbrightness = 100;
}


//----------------------------------------------------------------------------------------------------------------------------------
// toggle / toggleeye: Settings > UI style through the real code. ui_settings_run() runs its own touch loop; tp_i2c_read_status() is
// replaced here by a script (first definition wins at link: --allow-multiple-definition): each call clears the last touch, then
// plays the next step: a snapshot of the screen, or a tap. The screens are the real ones (scope_setup_main_screen +
// scope_display_trace_data, or the eye view through scope_display_trace_data's spectrum hook).

static const char *tg_prefix;
static int         tg_step, tg_eye;
static uint16_t    tg_saved[800 * 480];

long pc_glue_spectrum_display(void) { return tg_eye ? eye_view_display() : 0; }

static void tg_snap(const char *name)
{
  char  path[256];
  FILE *f;

  snprintf(path, sizeof(path), "%s_%s.raw", tg_prefix, name);
  f = fopen(path, "wb");
  fwrite(maindisplaybuffer, 2, 800 * 480, f);
  fclose(f);
}

static int         ctrlpage, foldrun, fold_done, moveslow;
static int         opt_trigmode, opt_trigedge, opt_trigtype, opt_trigch, opt_trigtouch, opt_ov2, opt_mcp, opt_stopped;
static const char *opt_press;

//v6: a V+ / V- tap waits here for the release: snapshot the pressed state to stdout and stop (the setting change after it needs the hardware)
long tp_i2c_wait_for_touch_release(void)
{
  if(opt_press)
  {
    fwrite(maindisplaybuffer, 2, 800 * 480, stdout);
    fflush(stdout);
    exit(0);
  }

  return 0;
}

//The CTRL page's Eye setup key shows the data rate of the configuration (the host has no pc_hal)
void pc_hal_eye_cfg_get(eye_cfg *c)
{
  eye_cfg_defaults(c, EYE_PROBE_DIFF);
  c->nominal_bps = 500000; c->data_bps = 2000000; c->phase = EYE_PHASE_DATA;
}

long tp_i2c_read_status(void)
{
  havetouch = 0;

  //fold: the CTRL page's Display fold-out is open (ctrl_page_touch): snapshot it, then tap outside it (it closes)
  if(foldrun)
  {
    if(!fold_done)
    {
      fold_done = 1;
      tg_snap("fold");
      xtouch = 100; ytouch = 100; havetouch = 1;
    }

    return 0;
  }

  switch(tg_step++)
  {
    case 0: tg_snap(tg_eye ? "eye_settings_stock" : "settings_stock"); xtouch = 120; ytouch = 390; havetouch = 1; break;   //tap UI style row (C0 x 12..394, y 376..423)
    case 1: tg_snap(tg_eye ? "eye_settings_neu" : "settings_neu");  xtouch = 740; ytouch = 20; havetouch = 1; break;       //Back
    case 2: xtouch = 120; ytouch = 390; havetouch = 1; break;                                                               //second visit: UI style again
    case 3: tg_snap(tg_eye ? "eye_settings_back_stock" : "settings_back_stock"); xtouch = 740; ytouch = 20; havetouch = 1; break;
  }

  return 0;
}

static void tg_fill_traces(void)
{
  uint8 *c1 = (uint8 *)channel1tracebuffer, *c2 = (uint8 *)channel2tracebuffer;
  int    i;

  for(i = 0; i < 12000; i++)
  {
    double t = fmod(i / 1000.0, 1.0), v = (t < 0.5) ? (1.0 - exp(-t * 14.0)) : exp(-(t - 0.5) * 14.0);

    c1[i] = (uint8)(160 - 60 * v + ((i * 7919) % 5));
    c2[i] = (uint8)(140 - 50 * v + ((i * 104729) % 5));
  }
}

static void tg_screen(void)
{
  scope_setup_main_screen();
  scope_display_trace_data();
}

static int tg_run(const char *prefix, int eye)
{
  int      diff = 0, i, first = 1;
  uint16_t *m = (uint16_t *)maindisplaybuffer;

  tg_prefix = prefix;
  tg_eye    = eye;
  tg_step   = 0;
  tg_screen();
  tg_snap(eye ? "eye_scope_stock" : "scope_stock");
  memcpy(tg_saved, m, sizeof(tg_saved));

  ui_settings_run();                       //steps 0..1: toggles to Neumorphic, Back
  tg_snap(eye ? "eye_scope_neu" : "scope_neu");
  fprintf(stderr, "style after first visit: %d (want 2)\n", ui_skin_on);

  ui_settings_run();                       //steps 2..3: toggles back to Stock, Back
  tg_snap(eye ? "eye_scope_stock2" : "scope_stock2");
  fprintf(stderr, "style after second visit: %d (want 0)\n", ui_skin_on);

  for(i = 0; i < 800 * 480; i++)
    if(m[i] != tg_saved[i])
    {
      diff++;
      if(first) { fprintf(stderr, "first differing pixel: x %d y %d\n", i % 800, i / 800); first = 0; }
    }

  fprintf(stderr, "stale check (stock -> neumorphic -> stock, whole screen): %d differing pixels\n", diff);
  return diff != 0;
}

int main(int argc, char **argv)
{
  int  mode = 0, i;
  uint8_t hdr[16], cfgb[EYE_CFG_LEN], lb[1024];

  for(i = 1; i < argc; i++)
  {
    if(!strcmp(argv[i], "eye")) mode = 1;
    else if(!strcmp(argv[i], "eyeov")) mode = 2;
    else if(!strcmp(argv[i], "skin0")) ui_skin_on = 0;
    else if(!strcmp(argv[i], "skin1")) ui_skin_on = 1;
    else if(!strcmp(argv[i], "skin2")) ui_skin_on = 2;
    else if(!strcmp(argv[i], "toggle")) mode = 3;
    else if(!strcmp(argv[i], "toggleeye")) mode = 4;
    else if(!strcmp(argv[i], "ctrl")) ctrlpage = 1;
    else if(!strcmp(argv[i], "slow")) moveslow = 1;
    else if(!strcmp(argv[i], "fold")) { ctrlpage = 1; foldrun = 1; }
    else if(!strncmp(argv[i], "out=", 4)) tg_prefix = argv[i] + 4;
    else if(!strncmp(argv[i], "trigmode=", 9)) opt_trigmode = atoi(argv[i] + 9);       //v6: trigger chip variants (Auto / Single / Normal)
    else if(!strncmp(argv[i], "trigedge=", 9)) opt_trigedge = atoi(argv[i] + 9);       //0 rising, 1 falling
    else if(!strncmp(argv[i], "trigtype=", 9)) opt_trigtype = atoi(argv[i] + 9);       //0 Edge, 1 Pulse, 2 Nth
    else if(!strncmp(argv[i], "trigch=", 7))   opt_trigch = atoi(argv[i] + 7);         //0 CH1, 1 CH2, 2 EXT
    else if(!strncmp(argv[i], "trigtouch", 9)) opt_trigtouch = 1;                      //the chip drawn in its touched state
    else if(!strncmp(argv[i], "gduty=", 6)) opt_gduty = atoi(argv[i] + 6);              //v6: generator chip values
    else if(!strncmp(argv[i], "gfreq=", 6)) opt_gfreq = atoi(argv[i] + 6);
    else if(!strcmp(argv[i], "stopped")) opt_stopped = 1;                              //the RUN/STOP chip in its STOP state
    else if(!strcmp(argv[i], "mcp")) opt_mcp = 1;                                      //the MCP chip drawn as pc_hal_scope.c draws it (host connected)
    else if(!strcmp(argv[i], "ov2")) opt_ov2 = 1;                                      //eyeov: the Quality overlay's page 2
    else if(!strncmp(argv[i], "press=", 6)) opt_press = argv[i] + 6;                   //v6: ch1up | ch1down | ch2up | ch2down, snapshot while pressed
  }

  if(mode >= 3)
    ui_skin_on = 0;

  display_set_dimensions(SCREEN_WIDTH, SCREEN_HEIGHT);
  display_set_screen_buffer((uint16 *)maindisplaybuffer);
  display_set_bg_color(BLACK_COLOR);
  defaults();
  scopesettings.triggermode = opt_trigmode; scopesettings.triggeredge = opt_trigedge; scopesettings.triggerchannel = opt_trigch;
  if(opt_stopped) scopesettings.runstate = 0;
  trig_ui.type = (uint8)opt_trigtype;
  if(ctrlpage) scopesettings.rightmenustate = 1;
  scopesettings.movespeed = moveslow;
  memset(maindisplaybuffer, 0, sizeof(maindisplaybuffer));

  if(mode == 3)
  {
    tg_fill_traces();
    scopesettings.channel1.tracebuffer = (uint8 *)channel1tracebuffer;
    scopesettings.channel2.tracebuffer = (uint8 *)channel2tracebuffer;
    scopesettings.channel1.tracepoints = channel1pointsbuffer;
    scopesettings.channel2.tracepoints = channel2pointsbuffer;
    scopesettings.channel1.dc_shift_size = 220; scopesettings.channel2.dc_shift_size = 220;
    { int k; for(k = 0; k < 7; k++) { scopesettings.channel1.input_calibration[k] = scopesettings.channel2.input_calibration[k] = 1 << (VOLTAGE_SHIFTER - 3); } }
    scopesettings.channel1.traceposition = 300; scopesettings.channel2.traceposition = 180;
    scopesettings.samplecount = 12000; scopesettings.nofsamples = 6000;
    fpgasettings.totalsamples = 12000; fpgasettings.settriggerpoint = 1500;
    return tg_run(tg_prefix ? tg_prefix : "/tmp/hb/tg", 0);
  }

  if(mode == 0)
  {
    //One scope pass as the firmware does it: plot area + cards into displaybuffertmp, one rectangle copied to the screen
    uint32 x, y;
    int    n[2] = { 3, 3 }, shown[2] = { 1, 1 }, cap[2], slot0[2], ch;
    static const char *nm[3] = { "Freq", "Vpp", "Vavg" };
    static const char *v1[3] = { "1.000kHz", "1.68V", "-120mV" };
    static const char *v2[3] = { "1.000kHz", "1.52V", "-96mV" };

    memset(displaybuffertmp, 0, sizeof(displaybuffertmp));
    display_set_screen_buffer(displaybuffertmp);
    if(ui_skin_on == 2)
      ui_skin_plot_clear();
    scope_draw_grid();
    line_trace(CHANNEL2_COLOR, 120, 330, 40);
    line_trace(CHANNEL1_COLOR, 135, 322, 30);
    if(ui_skin_on == 2)
    {
      ui_skin_plot_frame();
      fprintf(stderr, "plot rect 2,48 728x432 stock; v4 2,48 728x432, corner cut %u px of %u\n", ui_skin_plot_cut_pixels(), 728 * 432);
    }

    ui_ms_scope_layout(n, shown, cap, slot0);
    for(ch = 0; ch < 2; ch++)
      for(i = 0; i < 3; i++)
      {
        ui_ms_scope_place(i, cap[ch], slot0[ch], &x, &y);
        scope_draw_card(x, y, ch ? CHANNEL2_COLOR : CHANNEL1_COLOR, nm[i], ch ? v2[i] : v1[i]);
      }

    display_set_screen_buffer((uint16 *)maindisplaybuffer);
    display_set_source_buffer(displaybuffertmp);
    display_copy_rect_to_screen(2, 48, 728, 432);
    scope_setup_main_screen();
  }
  else
  {
    eye_state *e;
    eye_cfg    c;
    uint32_t   n, ps, ncap;
    static uint8_t ch1[EYE_MAX_SAMPLES], ch2[EYE_MAX_SAMPLES];
    int16_t    lut1[256], lut2[256];

    if((fread(hdr, 1, 16, stdin) != 16) || memcmp(hdr, "EYE1", 4) || (fread(cfgb, 1, sizeof(cfgb), stdin) != sizeof(cfgb)) ||
       (fread(lb, 1, sizeof(lb), stdin) != sizeof(lb)))
      return 2;

    n = rd32(hdr + 4); ps = rd32(hdr + 8); ncap = rd32(hdr + 12);
    for(i = 0; i < 256; i++)
    {
      lut1[i] = (int16_t)(lb[2 * i] | (lb[2 * i + 1] << 8));
      lut2[i] = (int16_t)(lb[512 + 2 * i] | (lb[512 + 2 * i + 1] << 8));
    }

    e = eye_view_engine();
    eye_cfg_unpack(&c, cfgb);
    c.auto_status = cfgb[63];
    eye_set_cfg(e, &c);
    e->state = EYE_ST_RUNNING;
    for(i = 0; i < (int)ncap; i++)
    {
      if((fread(ch1, 1, n, stdin) != n) || (fread(ch2, 1, n, stdin) != n))
        return 2;
      eye_add_capture(e, ch1, ch2, n, ps, lut1, lut2);
    }
    e->q_overlay = (mode == 2) ? (opt_ov2 ? 2 : 1) : 0;
    if(mode == 4)
      return tg_run(tg_prefix ? tg_prefix : "/tmp/hb/tg", 1);
    eye_view_display();
    scope_setup_main_screen();
  }

  if(opt_trigtouch)
    scope_trigger_settings(1);

  if(opt_press)
  {
    int up = (strstr(opt_press, "up") != 0), ch2 = (strstr(opt_press, "ch2") != 0);

    xtouch = 760;
    ytouch = (ch2 ? UI_CTRL_STEP2_Y : UI_CTRL_STEP1_Y) + (up ? 10 : 70);
    ctrl_page_touch();
  }

  if(foldrun)
  {
    if(!tg_prefix) tg_prefix = "/tmp/hb/fold";
    xtouch = 760; ytouch = UI_CTRL_DISPLAY_Y + 10;
    ctrl_page_touch();
  }

  if(opt_mcp)
  {
    //pc_hal_scope.c pc_draw_chip_into(1): the slot is cleared, then the steady green chip with "MCP"
    display_set_fg_color(ui_skin_ground());
    display_fill_rect(TIME_TEXT_XPOS, TIME_TEXT_YPOS, TIME_TEXT_WIDTH, 17);
    display_set_fg_color(GREEN_COLOR);
    display_fill_rounded_rect(RUN_STOP_TEXT_XPOS, 3, RUN_STOP_TEXT_WIDTH, 17, 2);
    display_set_fg_color(BLACK_COLOR);
    display_set_font(&font_3);
    display_text(RUN_STOP_TEXT_XPOS + 4, 3, "MCP");
  }

  fwrite(maindisplaybuffer, 2, 800 * 480, stdout);
  return 0;
}
