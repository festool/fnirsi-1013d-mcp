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
