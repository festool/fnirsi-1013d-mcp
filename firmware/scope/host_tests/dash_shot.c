// dash_shot.c - the UI skin's component catalogue and a dashboard mock of the Quality overlay (UI restyle PROTOTYPE, host render only).
// args: catalog | dash | catalog-flat (the stock look of the same components for the comparison)
// The dashboard's values are the 2 Mb/s bench example of the Quality overlay (docs/plans/quality-shots/2M_oneterm_overlay.png); the
// layout is a mock: no firmware screen draws it. Uses only ui_skin.c and the panel's fonts.
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "types.h"
#include "variables.h"
#include "display_lib.h"
#include "ui_skin.h"
#include "ui_fmt.h"

static void tx(uint32 x, uint32 y, uint32 col, PFONTDATA f, const char *s)
{
  display_set_font(f);
  display_set_fg_color(col);
  display_text(x, y, (int8 *)s);
}

static void txc(uint32 x, uint32 w, uint32 y, uint32 col, PFONTDATA f, const char *s)
{
  tx(x + (w - ui_text_width(f, s)) / 2, y, col, f, s);
}

static void fillbg(void)
{
  display_set_fg_color(SK_BG);
  display_fill_rect(0, 0, 800, 480);
}

static void pill(uint32 x, uint32 y, uint32 w, uint32 h, int mode, const char *l, uint32 ft, uint32 fb)
{
  uint32 tc = ui_skin_btn(x, y, w, h, (h >= 40) ? 10 : 8, (h >= 40) ? 3 : 2, mode, ft, fb);

  txc(x, w - 3, y + (h - 16) / 2 - 1, tc, &font_3, l);
}

static void tab(uint32 x, uint32 y, uint32 w, uint32 h, int active, const char *l)
{
  if(active)
  {
    ui_skin_inset(x, y, w - 2, h - 2, 9, SK_WELL_T, SK_WELL_B);
    txc(x, w - 2, y + (h - 2 - 16) / 2, SK_CYAN, &font_3, l);
  }
  else
  {
    ui_skin_raised(x, y, w, h, 9, 2, 0x00343D49, 0x00262D36, SK_BG);
    txc(x, w - 2, y + (h - 2 - 16) / 2 - 1, SK_LABEL, &font_3, l);
  }
}

static void card(uint32 x, uint32 y, uint32 w, uint32 h)
{
  ui_skin_raised(x, y, w, h, 12, 4, 0x00313945, 0x00232A33, SK_BG);
}

static void gauge_card(uint32 x, uint32 y, uint32 w, uint32 h, const char *label, const char *num, uint32 pct, uint32 tick, uint32 col,
                       const char *crit, const char *word)
{
  uint32 cx = x + w / 2 - 2, cy = y + 94, wd = ui_text_width(&font_2, word) + 20;

  card(x, y, w, h);
  txc(x, w - 4, y + 12, SK_LABEL, &font_2, label);
  ui_skin_ring(cx, cy, 52, 11, pct, col, 0x002A313A, tick);
  txc(cx - 40, 80, cy - 12, SK_TXT, &font_5, num);
  txc(x, w - 4, y + 156, SK_DIM, &font_2, crit);
  ui_skin_rrect(x + (w - 4 - wd) / 2, y + 172, wd, 20, 10, ui_skin_mix(col, 0, 150), ui_skin_mix(col, 0, 200));
  ui_skin_rrect(x + (w - 4 - wd) / 2 + 1, y + 173, wd - 2, 18, 9, ui_skin_gloss_top(col), ui_skin_gloss_bot(col));
  txc(x + (w - 4 - wd) / 2, wd, y + 175, 0x00101214, &font_2, word);
}

static void well_value(uint32 x, uint32 y, uint32 w, const char *label, const char *val, uint32 col)
{
  ui_skin_inset(x, y, w, 44, 9, SK_WELL_T, SK_WELL_B);
  tx(x + 12, y + 6, SK_LABEL, &font_2, label);
  tx(x + 12, y + 22, col, &font_3, val);
}

static void dash(void)
{
  fillbg();
  tx(12, 14, SK_TXT, &font_5, "Install check");
  tx(190, 20, SK_LABEL, &font_2, "Quality: provisional WARN, decided by Mask margin");
  pill(692, 4, 96, 44, 0, "Back", SK_NAVY_T, SK_NAVY_B);
  display_set_fg_color(0x00080A0D);
  display_draw_horz_line(50, 0, 799);
  display_set_fg_color(0x00363F4B);
  display_draw_horz_line(51, 0, 799);

  tab(12, 60, 120, 34, 1, "Quality");
  tab(140, 60, 120, 34, 0, "Levels");
  tab(268, 60, 120, 34, 0, "Edges");
  tab(396, 60, 120, 34, 0, "Study");

  gauge_card(12, 104, 190, 200, "Mask margin", "+17%", 42, 50, SK_AMBER, "good >= +20%", "WARN");
  gauge_card(208, 104, 190, 200, "Eye width", "0.84", 84, 80, SK_GREEN, "good >= 0.80 UI", "GOOD");
  gauge_card(404, 104, 190, 200, "Eye height", "98%", 98, 70, SK_GREEN, "good >= 70% of swing", "GOOD");
  gauge_card(600, 104, 188, 200, "TIE pk-pk (UI)", "14.1%", 35, 50, SK_GREEN, "good <= 20.0%", "GOOD");

  card(12, 316, 776, 104);
  tx(26, 324, SK_LABEL, &font_2, "Levels");
  well_value(26, 342, 150, "Dominant", "2.98 V", SK_CYAN);
  well_value(186, 342, 150, "Recessive", "0.06 V", SK_CYAN);
  well_value(346, 342, 150, "Swing", "2.92 V", SK_CYAN);
  tx(512, 324, SK_LABEL, &font_2, "Edges (reference only)");
  ui_skin_inset(512, 342, 262, 44, 9, SK_WELL_T, SK_WELL_B);
  tx(524, 347, 0x0070B8FF, &font_2, "Rec>Dom  RT 83 ns (17% UI)  Step 64%");
  tx(524, 366, 0x0070B8FF, &font_2, "Dom>Rec  RT 181 ns (36% UI) Step 34%");
  tx(26, 396, SK_DIM, &font_2, "Waveforms 12 of 100 for a final grade, mask failed 0 (0.0%)    Est. reflection ~6.5 m, not the bus length");

  pill(284, 430, 84, 44, 0, "Pause", SK_NAVY_T, SK_NAVY_B);
  pill(374, 430, 84, 44, 0, "Reset", SK_NAVY_T, SK_NAVY_B);
  pill(464, 430, 84, 44, 0, "Quality", 0x00349C62, 0x00175A38);
  pill(554, 430, 84, 44, 0, "Setup", SK_NAVY_T, SK_NAVY_B);
  pill(644, 430, 84, 44, 0, "Exit", SK_NAVY_T, SK_NAVY_B);
}

static void catalog(void)
{
  uint32 i, pcts[5] = { 0, 25, 50, 75, 100 };

  fillbg();
  tx(12, 10, SK_TXT, &font_5, "UI skin: components");
  tx(12, 44, SK_LABEL, &font_2, "Buttons: raised / pressed / on / disabled     Tabs: one active (inset, cyan)     Chips     Readout well");

  pill(12, 66, 110, 44, 0, "Raised", SK_FACE_T, SK_FACE_B);
  pill(132, 66, 110, 44, 1, "Pressed", SK_FACE_T, SK_FACE_B);
  pill(252, 66, 110, 44, 2, "On", SK_FACE_T, SK_FACE_B);
  ui_skin_raised(372, 66, 110, 44, 10, 3, 0x002B323B, 0x00212830, SK_BG);
  txc(372, 107, 66 + 14, SK_DIM, &font_3, "Disabled");
  pill(492, 66, 110, 44, 0, "Navy", SK_NAVY_T, SK_NAVY_B);
  pill(612, 66, 80, 44, 0, "RUN", ui_skin_gloss_top(0x0040D060), ui_skin_gloss_bot(0x0040D060));
  pill(700, 66, 80, 44, 0, "STOP", ui_skin_gloss_top(0x00FF4040), ui_skin_gloss_bot(0x00FF4040));

  tab(12, 126, 120, 34, 1, "Scope");
  tab(140, 126, 120, 34, 0, "Spectrum");
  tab(268, 126, 120, 34, 0, "Bode");
  ui_skin_chip(420, 126, 103, 35, 30, 0x00FFFF00, 0);
  tx(425, 135, 0x00000000, &font_2, "CH1");
  tx(458, 129, SK_TXT, &font_2, "DC  1X"); tx(458, 145, SK_TXT, &font_2, "1V/div");
  ui_skin_chip(533, 126, 103, 35, 30, 0x0000FFFF, 0);
  tx(538, 135, 0x00000000, &font_2, "CH2");
  tx(571, 129, SK_TXT, &font_2, "DC  1X"); tx(571, 145, SK_TXT, &font_2, "1V/div");
  ui_skin_inset(650, 126, 130, 34, 8, SK_WELL_T, SK_WELL_B);
  txc(650, 130, 135, SK_GREEN, &font_3, "2.000 Mb/s");

  card(12, 176, 250, 130);
  tx(26, 188, SK_LABEL, &font_2, "Card (depth 4)");
  tx(26, 212, SK_TXT, &font_5, "1.68 V");
  tx(26, 244, SK_LABEL, &font_2, "Vpp  CH1");
  ui_skin_inset(26, 266, 222, 30, 8, SK_WELL_T, SK_WELL_B);
  tx(38, 273, SK_CYAN, &font_3, "Inset well: readout");

  card(276, 176, 504, 130);
  for(i = 0; i < 5; i++)
  {
    uint32 col = (i < 2) ? SK_AMBER : (i == 4) ? SK_RED : SK_GREEN;
    char   t[8];

    t[0] = (char)('0' + pcts[i] / 100); t[1] = (char)('0' + (pcts[i] / 10) % 10); t[2] = (char)('0' + pcts[i] % 10); t[3] = '%'; t[4] = 0;
    ui_skin_ring(324 + i * 96, 242, 38, 8, pcts[i] ? pcts[i] : 1, col, 0x00262D36, (i == 2) ? 50 : 0);
    if(!pcts[i])
      ui_skin_ring(324, 242, 38, 8, 0, col, 0x00262D36, 0);
    txc(324 + i * 96 - 30, 60, 238, SK_TXT, &font_3, t + (t[0] == '0' ? (t[1] == '0' ? 2 : 1) : 0));
  }
  tx(290, 188, SK_LABEL, &font_2, "Ring gauge 0 / 25 / 50 / 75 / 100 %  (tick = limit)");
  tx(290, 288, SK_DIM, &font_2, "Accents: cyan info, green / amber / red grade");

  card(12, 322, 768, 90);
  tx(26, 332, SK_LABEL, &font_2, "Text on the card face:");
  tx(26, 352, SK_TXT, &font_3, "Primary 16 px  F2F5F8");
  tx(250, 352, SK_LABEL, &font_3, "Label 16 px  AEB8C4");
  tx(470, 352, SK_DIM, &font_3, "Dim 16 px  8C96A2");
  tx(26, 380, SK_LABEL, &font_2, "Label 13 px  AEB8C4");
  tx(250, 380, SK_DIM, &font_2, "Dim 13 px  8C96A2");
  tx(470, 380, SK_CYAN, &font_2, "Cyan 38D6F0");
  tx(580, 380, SK_PURPLE, &font_2, "Purple A974FF");
  tx(690, 380, SK_PINK, &font_2, "Pink FF62AE");
}

//The recipe built up step by step on one 120 x 52 button: 1 flat fill + 1 px edge (what "boxes with borders" gives), 2 + shadow
//offsets, 3 + highlight crescent, 4 + gradient face (the shipped recipe), 5 the pressed (inset) state of the same
static void recipe(void)
{
  uint32 i, x, y = 70, w = 120, h = 52, d = 3, k;

  fillbg();
  tx(12, 8, SK_TXT, &font_5, "Raised recipe, step by step");
  for(i = 0; i < 5; i++)
  {
    static const char *nm[5] = { "1 flat + border", "2 + shadow", "3 + highlight", "4 + gradient", "5 pressed" };

    x = 12 + i * 152;
    tx(x, y - 14, SK_LABEL, &font_2, nm[i]);

    if(i == 0)
    {
      ui_skin_rrect(x, y, w - d, h - d, 10, 0x00394350, 0x00394350);
      ui_skin_outline(x, y, w - d, h - d, 10, 0x00667282, 0x00667282);
    }
    else if(i == 1)
    {
      for(k = d; k >= 1; k--)
        ui_skin_rrect(x + k, y + k, w - d, h - d, 10, ui_skin_mix(SK_SHADOW, SK_BG, k * 256 / (d + 2)), ui_skin_mix(SK_SHADOW, SK_BG, k * 256 / (d + 2)));
      ui_skin_rrect(x, y, w - d, h - d, 10, 0x00394350, 0x00394350);
    }
    else if(i == 2)
    {
      for(k = d; k >= 1; k--)
        ui_skin_rrect(x + k, y + k, w - d, h - d, 10, ui_skin_mix(SK_SHADOW, SK_BG, k * 256 / (d + 2)), ui_skin_mix(SK_SHADOW, SK_BG, k * 256 / (d + 2)));
      ui_skin_rrect(x, y, w - d, h - d, 10, SK_HI, SK_HI);
      ui_skin_rrect(x + 1, y + 1, w - d - 1, h - d - 1, 10, 0x00394350, 0x00394350);
    }
    else if(i == 3)
      ui_skin_raised(x, y, w, h, 10, d, SK_FACE_T, SK_FACE_B, SK_BG);
    else
      ui_skin_btn(x, y, w, h, 10, d, 1, SK_FACE_T, SK_FACE_B);

    txc(x, w - d, y + 18, (i == 4) ? ITEM_ACTIVE_COLOR : SK_TXT, &font_3, "Button");
  }
}

int main(int argc, char **argv)
{
  display_set_dimensions(SCREEN_WIDTH, SCREEN_HEIGHT);
  display_set_screen_buffer((uint16 *)maindisplaybuffer);
  ui_skin_on = 1;

  if((argc > 1) && !strcmp(argv[1], "dash"))
    dash();
  else if((argc > 1) && !strcmp(argv[1], "recipe"))
    recipe();
  else
    catalog();

  fwrite(maindisplaybuffer, 2, 800 * 480, stdout);
  return 0;
}
