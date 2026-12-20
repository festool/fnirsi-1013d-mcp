// study_shot.c - a Study page of the CAN FD eye (eye_study_ui.c with the Settings screen's page helpers and display_lib.c) rendered on
// the host: a picture of the page for the docs, drawn by the very code the panel runs (same fonts, same helpers). Not part of "all".
//
// args:   the page 1 .. EYE_STUDY_PAGES (default 1), then optionally "prev", "next" or "close": that button drawn pressed
// stdout: the 800 x 480 RGB565 screen (little-endian u16), row-major
//
// What the page helpers reach in the firmware (the clock module, the FPGA setters of the Settings screen's other pages) is never called
// here; the link ignores those symbols (-Wl,--unresolved-symbols=ignore-all), the render only draws.

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "types.h"
#include "variables.h"
#include "display_lib.h"
#include "eye_study.h"

uint32 maindisplaybuffer[SCREEN_SIZE / 2];
uint16 displaybuffertmp[SCREEN_SIZE];
SCOPESETTINGS    scopesettings;
FPGASETTINGS     fpgasettings;
volatile uint32  timer0ticks;
uint8            havetouch;
uint16           xtouch, ytouch;
const uint8      left_REF_pointer_icon[1], left_pointer_icon[1], right_pointer_icon[1], top_pointer_icon[1];

int main(int argc, char **argv)
{
  int page = (argc > 1) ? atoi(argv[1]) - 1 : 0, pressed = -1;

  if((page < 0) || (page >= EYE_STUDY_PAGES))
    return 2;

  if(argc > 2)
    pressed = !strcmp(argv[2], "prev") ? ES_B_PREV : !strcmp(argv[2], "next") ? ES_B_NEXT : !strcmp(argv[2], "close") ? ES_B_CLOSE : -1;

  display_set_dimensions(SCREEN_WIDTH, SCREEN_HEIGHT);
  display_set_screen_buffer((uint16 *)maindisplaybuffer);
  eye_study_draw(page, pressed);
  fwrite(maindisplaybuffer, 2, 800 * 480, stdout);
  return 0;
}
