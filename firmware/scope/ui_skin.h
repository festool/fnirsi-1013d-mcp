//----------------------------------------------------------------------------------------------------------------------------------
// ui_skin.h - the "raised panels" skin (PROTOTYPE, host renders only; docs/plans/ui-restyle-prototype.md).
//
// Draws the chrome (buttons, chips, cards, wells, page rows, ring gauges) with a sense of depth using only display_lib's
// horizontal line primitive: integer corner tables, a per-row colour step for the vertical gradient, stacked offset shapes
// for the shadow, a 1 px crescent for the top-left highlight. No blur, no alpha blending, no floating point, no sin/cos.
// ui_skin_on = 0 keeps the stock look (every call site keeps its old code path), so nothing changes until it is switched on.
//
// Colours are 0x00RRGGBB like the rest of display_lib. Footprints: every helper stays inside the rectangle it is given (the
// shadow is part of the footprint), so hit areas and neighbours are untouched.
//----------------------------------------------------------------------------------------------------------------------------------

#ifndef UI_SKIN_H
#define UI_SKIN_H

#include "types.h"

#ifndef UI_SKIN_DEFAULT
#define UI_SKIN_DEFAULT       0
#endif

extern uint8 ui_skin_on;
extern uint8 ui_skin_epoch;     //bumped by ui_skin_set: every cached frame built under another style is rebuilt on its next use

//The runtime switch (Settings > UI style): 0 = stock, anything else = the neumorphic skin (level 2). Level 1 is the prototype's
//earlier look and is reachable only through the UI_SKIN_DEFAULT build option / the host tools. Returns 1 when the style changed
//(the caller redraws the screen it is on).
int  ui_skin_set(int neumorphic);        //0 stock, 1 skin v1 (slate chrome, coloured block chips), 2 skin v2 (slate ground, LED chips, inset plot and cards)

//Palette (docs/plans/ui-restyle-prototype.md section 2)
#define SK_BG          0x00171B21      //ground of the top bar, right bar and full-screen pages
#define SK_FACE_T      0x00465362      //raised face, top
#define SK_FACE_B      0x002B323C      //raised face, bottom
#define SK_HI          0x008A98AB      //top-left highlight
#define SK_SHADOW      0x00020304      //darkest shadow band
#define SK_WELL_T      0x000C0F13      //inset well, top
#define SK_WELL_B      0x00141920      //inset well, bottom
#define SK_WELL_DK     0x00050607      //inset well, top-left rim
#define SK_WELL_LT     0x00404B58      //inset well, bottom-right rim
#define SK_NAVY_T      0x004868A8      //navigation / page button face (the stock dark blue family)
#define SK_NAVY_B      0x00243A66
#define SK_TXT         0x00F2F5F8      //primary text
#define SK_LABEL       0x00AEB8C4      //small grey labels
#define SK_DIM         0x008C96A2      //disabled / tertiary
#define SK_CYAN        0x0038D6F0
#define SK_GREEN       0x003FD07A
#define SK_PURPLE      0x00A974FF
#define SK_AMBER       0x00FFB000
#define SK_PINK        0x00FF62AE
#define SK_RED         0x00FF4040

//Skin v2 palette (ui_skin_on == 2): the whole screen sits on one slate ground, keys are slate with no colour fill, the state is an LED bar
#define SK2_GROUND     0x002D333C
#define SK2_FACE_T     0x00434C59
#define SK2_FACE_B     0x00363E49
#define SK2_HI         0x006E7A8B
#define SK2_SHADOW     0x00111418
#define SK2_WELL_T     0x001C2026      //inset card face
#define SK2_WELL_B     0x00232830
#define SK2_PLOT       0x00101316      //plot well face (the grid and the traces are drawn on it)
#define SK2_CARD_T     0x00262D36      //inset card face (lighter than the plot well so the recess reads)
#define SK2_CARD_B     0x002C343E
#define SK2_TOP_Y      3               //top-bar keys: y 3, 41 high (face 38 rows + shadow, above the bar's end at 44)
#define SK2_TOP_H      41
#define SK2_RIM_DK     0x000B0D10
#define SK2_RIM_LT     0x004E5967
#define SK2_STOP_TXT   0x00FF7070      //red text on a slate face (4.5:1 or better)
#define SK2_RUN_TXT    0x0050E090

//Value colour by kind (skin v2, on a value well; the rule table is docs/plans/ui-restyle-prototype.md section 14). A kind keeps its colour on every
//screen; the channel identity colours stay for LEDs and labels. All at 4.5:1 or better on SK2_WELL_T / SK2_WELL_B
#define SK2_V_COUPLING 0x008FB8F0      //coupling + probe (DC 1X)                 sky blue
#define SK2_V_VERT     0x00FFB070      //volts / div (vertical scale)             peach
#define SK2_V_RATE     0x0070E0A0      //sample rate (acquisition)                mint
#define SK2_V_TIME     0x00C9A8FF      //time / div (horizontal scale)            lilac
#define SK2_V_MODE     0x00F0A0C8      //trigger mode (Auto / Normal / Single)    pink
#define SK2_V_EDGE     0x00FF8F7A      //trigger edge symbol                      coral
#define SK2_V_LEVEL    0x007FE0D8      //trigger level / duty percent             teal
#define SK2_V_FREQ     0x00FFA040      //frequency                                orange
#define SK2_V_FAST     0x00FF7F66      //Move fast                                warm red-orange
#define SK2_V_SLOW     0x0078C8FF      //Move slow                                cool blue

//Skin v2 helpers. LED bar: a dark groove with the colour inside it and a dimmer row above as the glow. Plot well: clear + frame (below)
void ui_skin_led(uint32 x, uint32 y, uint32 w, uint32 colour);
extern uint8 ui_skin_chip_noled;                                                    //1: the next chip draws no LED bar (a second label line sits where it goes)
void ui_skin_value_well(uint32 x, uint32 y, uint32 w, uint32 h, int active);
uint32 ui_skin_key(uint32 x, uint32 y, uint32 w, uint32 h, uint32 r, uint32 d, int mode, uint32 tint);
void ui_skin_led_slim(uint32 x, uint32 y, uint32 w, uint32 colour);                 //3 px bar, no socket or glow (the 18 px RUN/STOP key)
void ui_skin_led_v(uint32 x, uint32 y, uint32 h, uint32 colour);                    //3 px wide bar of height h                      //3 px high bar of width w
uint32 ui_skin_led_text(uint32 block);
uint32 ui_skin_state_text(uint32 led);                                              //text colour for a state word on a slate key (red lifted to 4.5:1)                                              //the colour a chip's name takes for a block colour
void ui_skin_plot_clear(void);                                                      //replaces the stock clear of x 2..729, y 48..479: same pixel count
void ui_skin_plot_frame(void);
uint32 ui_skin_plot_cut_pixels(void);                                               //pixels the corner cuts take from the well
void ui_skin_dot(uint32 cx, uint32 cy, uint32 colour);                              //LED dot in a round recessed socket (13 px footprint)                                                      //per pass, after the plot: the inset bezel over the outer ring only

//A 16 x 12 one-bit icon (rows[12], bit 15 = the left column) drawn as runs of the horizontal-line primitive: event-drawn only
void ui_skin_icon(uint32 x, uint32 y, const uint16 *rows, uint32 colour);

//Chrome ground: black in the stock look, the slate ground in the skin (the stock code clears chips with BLACK_COLOR)
uint32 ui_skin_ground(void);

uint32 ui_skin_mix(uint32 a, uint32 b, uint32 t256);           //a at t = 0, b at t = 256
uint32 ui_skin_gloss_top(uint32 c);                            //c lifted 20 % towards white
uint32 ui_skin_gloss_bot(uint32 c);                            //c lowered 22 % towards black

//A rounded rectangle, radius <= 10, filled with a vertical gradient ctop -> cbot (equal: flat)
void ui_skin_rrect(uint32 x, uint32 y, uint32 w, uint32 h, uint32 r, uint32 ctop, uint32 cbot);

//1 px outline of a rounded rectangle: the top-left half in c_tl, the bottom-right half in c_br
void ui_skin_outline(uint32 x, uint32 y, uint32 w, uint32 h, uint32 r, uint32 c_tl, uint32 c_br);

//Raised: footprint w x h, depth d (1..3) px of shadow inside the footprint's bottom / right, 1 px highlight crescent at the top
//left, face gradient ft -> fb. under = colour the shadow fades into (the ground behind)
void ui_skin_raised(uint32 x, uint32 y, uint32 w, uint32 h, uint32 r, uint32 d, uint32 ft, uint32 fb, uint32 under);

//Inset (pressed, well): footprint w x h, dark 2 px rim top-left, light 1 px rim bottom-right, face gradient ft -> fb
void ui_skin_inset(uint32 x, uint32 y, uint32 w, uint32 h, uint32 r, uint32 ft, uint32 fb);

//Button: mode 0 raised, 1 pressed (inset), 2 on (inset, accent text). Returns the text colour to use. ft / fb 0: neutral face
uint32 ui_skin_btn(uint32 x, uint32 y, uint32 w, uint32 h, uint32 r, uint32 d, int mode, uint32 ft, uint32 fb);

//Chip (docs/ui-guidelines.md section 3): raised box, coloured block of width block_w over its left end. active: light inset
void ui_skin_chip(uint32 x, uint32 y, uint32 w, uint32 h, uint32 block_w, uint32 block, int active);

//Cached frames: a w x h frame is built once into a caller's array (colour key UI_SKIN_KEY marks the corners the frame does not
//cover) and copied per pass. The copy is one row loop with a compare per pixel.
#define UI_SKIN_KEY    0x0001
typedef struct
{
  uint16 *px;
  uint16  w, h;
  uint8   ready;
  uint8   epoch;                 //ui_skin_epoch it was built under: another style rebuilds it
  uint32  tag;                   //what it was built for: a changed tag rebuilds it
} ui_skin_cache;

void ui_skin_cache_raised(ui_skin_cache *c, uint16 *store, uint32 w, uint32 h, uint32 r, uint32 d, uint32 ft, uint32 fb,
                          uint32 under, int inset, uint32 tag);
void ui_skin_blit(const ui_skin_cache *c, uint32 x, uint32 y);

//The top bar (0..729 x 0..47) and the right bar (730..799) on the slate ground with their edges: the bars stand above the plot, so
//the top bar's lower edge is a lit lip over two dark rows that run into the black plot, the right bar's left edge a lit line
void ui_skin_bars(void);

//Ring gauge (static chrome, drawn once): inset groove track, accent arc of pct percent clockwise from the top with a 1 px glow; tick_pct 1..99 puts a white limit mark across the ring
void ui_skin_ring(uint32 cx, uint32 cy, uint32 r_out, uint32 thick, uint32 pct, uint32 colour, uint32 under, uint32 tick_pct);

#endif
