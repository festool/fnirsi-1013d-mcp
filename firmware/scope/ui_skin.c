//----------------------------------------------------------------------------------------------------------------------------------
// ui_skin.c - the "raised panels" skin (PROTOTYPE, host renders only). See ui_skin.h and docs/plans/ui-restyle-prototype.md.
//
// Cost model (reasoned, NOT measured; nothing here has run on the device): every shape is spans of display_draw_horz_line, so a
// shape costs its pixel area plus one call per row. A raised element = (d + 2) overlapping shapes, ~(d + 2) x area pixel writes
// (d = 1..3). No division per pixel; one fixed-point lerp per row for the gradient.
//----------------------------------------------------------------------------------------------------------------------------------

#include "types.h"
#include "display_lib.h"
#include "ui_skin.h"
#include "fnirsi_1013d_scope.h"

extern DISPLAYDATA displaydata;

uint8 ui_skin_on = UI_SKIN_DEFAULT;
uint8 ui_skin_epoch = 0;

int ui_skin_set(int neumorphic)
{
  uint8 want = neumorphic ? 2 : 0;

  if(ui_skin_on == want)
    return 0;

  ui_skin_on = want;
  ui_skin_epoch++;
  return 1;
}
uint8 ui_skin_chip_noled = 0;

uint32 ui_skin_ground(void)
{
  return (ui_skin_on == 2) ? SK2_GROUND : ui_skin_on ? SK_BG : BLACK_COLOR;
}

uint32 ui_skin_mix(uint32 a, uint32 b, uint32 t)
{
  uint32 r = (((a >> 16) & 255) * (256 - t) + ((b >> 16) & 255) * t) >> 8;
  uint32 g = (((a >> 8) & 255) * (256 - t) + ((b >> 8) & 255) * t) >> 8;
  uint32 l = ((a & 255) * (256 - t) + (b & 255) * t) >> 8;

  return (r << 16) | (g << 8) | l;
}

uint32 ui_skin_gloss_top(uint32 c) { return ui_skin_mix(c, 0x00FFFFFF, 50); }
uint32 ui_skin_gloss_bot(uint32 c) { return ui_skin_mix(c, 0x00000000, 56); }

//Corner insets of a rounded rectangle, radius 1..10: sk_ins[r][row] = the first pixel of the row inside the circle (pixel centres).
//Built once (about 400 small integer steps).
static uint8 sk_ins[11][10];
static uint8 sk_ins_ready;

static void sk_init(void)
{
  uint32 r, dy, x;
  int32  n, t;

  for(r = 1; r <= 10; r++)
    for(dy = 0; dy < r; dy++)
    {
      n = (int32)(2 * (r - dy) - 1);

      for(x = 0; x <= r; x++)
      {
        t = (int32)(2 * x + 1) - (int32)(2 * r);

        if(t * t + n * n <= (int32)(4 * r * r))
          break;
      }

      sk_ins[r][dy] = (uint8)x;
    }

  sk_ins_ready = 1;
}

static uint32 sk_rad(uint32 w, uint32 h, uint32 r)
{
  if(!sk_ins_ready)
    sk_init();

  if(r > 10)
    r = 10;
  if(r * 2 > w)
    r = w / 2;
  if(r * 2 > h)
    r = h / 2;

  return r;
}

static uint32 sk_inset(uint32 i, uint32 h, uint32 r)
{
  if(!r)
    return 0;
  if(i < r)
    return sk_ins[r][i];
  if(i >= h - r)
    return sk_ins[r][h - 1 - i];

  return 0;
}

void ui_skin_rrect(uint32 x, uint32 y, uint32 w, uint32 h, uint32 r, uint32 ct, uint32 cb)
{
  uint32 i, ins, last = 0xFFFFFFFF, c;

  if((w < 2) || (h < 1))
    return;

  r = sk_rad(w, h, r);

  for(i = 0; i < h; i++)
  {
    ins = sk_inset(i, h, r);
    c = ((ct == cb) || (h < 2)) ? ct : ui_skin_mix(ct, cb, (i * 256) / (h - 1));

    if(c != last)
    {
      display_set_fg_color(c);
      last = c;
    }

    display_draw_horz_line(y + i, x + ins, x + w - 1 - ins);
  }
}

void ui_skin_outline(uint32 x, uint32 y, uint32 w, uint32 h, uint32 r, uint32 ctl, uint32 cbr)
{
  uint32 i, ins, prev, a, b;

  if((w < 3) || (h < 3))
    return;

  r = sk_rad(w, h, r);

  for(i = 0; i < h; i++)
  {
    ins = sk_inset(i, h, r);

    if((i == 0) || (i == h - 1))
    {
      //Top edge: light; bottom edge: dark. The corners' end pixels belong to the sides.
      display_set_fg_color((i == 0) ? ctl : cbr);
      display_draw_horz_line(y + i, x + ins, x + w - 1 - ins);
      continue;
    }

    //Left side: from this row's inset up to the previous row's inset (a corner is a run, a straight side one pixel)
    prev = (i < r) ? sk_inset(i - 1, h, r) : (i >= h - r) ? sk_inset(i + 1, h, r) : ins;
    a = ins;
    b = (prev > ins) ? prev - 1 : ins;

    //Colour: the top-left half light, the bottom-right half dark, the left side lighter than the right
    display_set_fg_color((i < h / 2) ? ctl : cbr);
    display_draw_horz_line(y + i, x + a, x + b);

    //The right side's run is always the dark colour (a lit run on the top right would read as a glow)
    display_set_fg_color(cbr);
    display_draw_horz_line(y + i, x + w - 1 - b, x + w - 1 - a);
  }
}

void ui_skin_raised(uint32 x, uint32 y, uint32 w, uint32 h, uint32 r, uint32 d, uint32 ft, uint32 fb, uint32 under)
{
  uint32 k, c, fw, fh;

  if((w <= d + 3) || (h <= d + 3))
    return;

  fw = w - d;
  fh = h - d;

  if(ui_skin_on == 2)
    under = SK2_GROUND;

  //Shadow: d offset copies, the one nearest the face darkest, the outermost fading into the ground
  for(k = d; k >= 1; k--)
  {
    c = ui_skin_mix((ui_skin_on == 2) ? SK2_SHADOW : SK_SHADOW, under, (k * 256) / (d + 2));
    ui_skin_rrect(x + k, y + k, fw, fh, r, c, c);
  }

  //Highlight: the whole footprint of the face in the light colour, fading down; the face (1 px in) leaves a crescent top-left
  c = (ui_skin_on == 2) ? SK2_HI : SK_HI;
  ui_skin_rrect(x, y, fw, fh, r, c, ui_skin_mix(c, fb, 150));

  //Face
  ui_skin_rrect(x + 1, y + 1, fw - 1, fh - 1, r, ft, fb);
}

void ui_skin_inset(uint32 x, uint32 y, uint32 w, uint32 h, uint32 r, uint32 ft, uint32 fb)
{
  if((w < 6) || (h < 6))
    return;

  ui_skin_rrect(x, y, w, h, r, (ui_skin_on == 2) ? SK2_RIM_LT : SK_WELL_LT, (ui_skin_on == 2) ? SK2_RIM_LT : SK_WELL_LT);   //shows as the 1 px rim bottom-right
  ui_skin_rrect(x, y, w - 1, h - 1, r, (ui_skin_on == 2) ? SK2_RIM_DK : SK_WELL_DK, (ui_skin_on == 2) ? SK2_RIM_DK : SK_WELL_DK);   //shows as the 2 px rim top-left
  ui_skin_rrect(x + 2, y + 2, w - 3, h - 3, (r > 1) ? r - 1 : r, ft, fb);
}

uint32 ui_skin_btn(uint32 x, uint32 y, uint32 w, uint32 h, uint32 r, uint32 d, int mode, uint32 ft, uint32 fb)
{
  if(!ft || (ui_skin_on == 2))
  {
    ft = (ui_skin_on == 2) ? SK2_FACE_T : SK_FACE_T;       //v2: no tinted faces, the state is an LED
    fb = (ui_skin_on == 2) ? SK2_FACE_B : SK_FACE_B;
  }

  if(mode == 0)
  {
    ui_skin_raised(x, y, w, h, r, d, ft, fb, SK_BG);
    return SK_TXT;
  }

  //Pressed / on: the same footprint as the raised face, pushed in: darker face, darkest at the top
  ui_skin_inset(x, y, w - d, h - d, r, ui_skin_mix(fb, 0, 110), ui_skin_mix(ft, 0, 40));
  return (mode == 2) ? SK_GREEN : ITEM_ACTIVE_COLOR;
}

void ui_skin_chip(uint32 x, uint32 y, uint32 w, uint32 h, uint32 block_w, uint32 block, int active)
{
  uint32 d = 2, fh = h - d - 1;

  if(ui_skin_on == 2)
  {
    //v2: a raised slate key; the label (name) stays on the raised face over a small LED bar in the source colour, the values sit
    //in a recessed value well carved into the key's right part. Touched: the key is pressed (light) and the well a mid grey
    //The top-bar keys are SK2_TOP_H high (y SK2_TOP_Y): the value text's second row needs the room
    uint32 wx = x + block_w + 1, ww = w - block_w - 4, y0 = y - (y - SK2_TOP_Y), h0 = SK2_TOP_H;

    display_set_fg_color(SK2_GROUND);
    display_fill_rect(x - 1, 1, w + 3, 43);

    if(active)
      ui_skin_inset(x, y0, w - d, h0 - d, 5, 0x00D6DCE3, 0x00B4BDC8);
    else
      ui_skin_raised(x, y0, w, h0, 5, d, SK2_FACE_T, SK2_FACE_B, SK2_GROUND);

    ui_skin_value_well(wx, y0 + 1, ww, h0 - 6, active);

    if(!ui_skin_chip_noled)
      ui_skin_led(x + 6, y + 22, block_w - 12, (block == BLACK_COLOR) ? 0x00606A76 : block);
    return;
  }

  if(active)
  {
    ui_skin_inset(x, y, w - d, h - d, 4, 0x00D6DCE3, 0x00B4BDC8);
    ui_skin_rrect(x + 2, y + 2, block_w - 1, fh - 2, 3, ui_skin_gloss_top(block), ui_skin_gloss_bot(block));
    return;
  }

  ui_skin_raised(x, y, w, h, 4, d, SK_FACE_T, SK_FACE_B, SK_BG);

  //The block over the left end of the face: rounded on its outer corners, square on the join, glossy
  ui_skin_rrect(x + 1, y + 1, block_w, fh, 4, ui_skin_gloss_top(block), ui_skin_gloss_bot(block));
  ui_skin_rrect(x + block_w - 4, y + 1, 5, fh, 0, ui_skin_mix(ui_skin_gloss_top(block), ui_skin_gloss_bot(block), 128), ui_skin_gloss_bot(block));
}

void ui_skin_bars(void)
{
  if(ui_skin_on == 2)
  {
    //v2: the bars are one slate ground. The plot keeps its stock rectangle (x 2..729, y 48..479); its inset bezel is drawn only in the margins the
    //stock screen leaves: rows 44..47 above it (the shadow the top bar casts into the well), columns 0..1 left of it and column 730 right of it
    display_set_fg_color(SK2_GROUND);
    display_fill_rect(0, 44, 730, 4);
    display_fill_rect(0, 48, 2, 432);
    display_set_fg_color(0x00232930);
    display_draw_horz_line(45, 4, 727);
    display_set_fg_color(SK2_RIM_DK);
    display_draw_horz_line(46, 3, 728);
    display_draw_horz_line(47, 2, 729);
    display_draw_vert_line(1, 50, 479);
    display_set_fg_color(0x00232930);
    display_draw_vert_line(0, 52, 479);
    display_set_fg_color(SK2_RIM_LT);
    display_draw_vert_line(730, 52, 479);
    return;
  }

  //Top bar: lip at 44, falling to the plot's black
  display_set_fg_color(0x002C353F);
  display_draw_horz_line(44, 0, 729);
  display_set_fg_color(0x00141A20);
  display_draw_horz_line(45, 0, 729);
  display_set_fg_color(0x00080B0E);
  display_draw_horz_line(46, 0, 729);
  display_set_fg_color(0x00020304);
  display_draw_horz_line(47, 0, 729);

  //Right bar: lit left edge
  display_set_fg_color(0x00485463);
  display_draw_vert_line(730, 0, 479);
  display_set_fg_color(0x002A323C);
  display_draw_vert_line(731, 0, 479);
}

//----------------------------------------------------------------------------------------------------------------------------------
//Cached frames

void ui_skin_cache_raised(ui_skin_cache *c, uint16 *store, uint32 w, uint32 h, uint32 r, uint32 d, uint32 ft, uint32 fb,
                          uint32 under, int inset, uint32 tag)
{
  DISPLAYDATA save = displaydata;
  uint32      i;

  if(c->ready && (c->tag == tag) && (c->epoch == ui_skin_epoch))
    return;

  for(i = 0; i < w * h; i++)
    store[i] = UI_SKIN_KEY;

  display_set_screen_buffer(store);
  display_set_dimensions(w, h);

  //The corners outside the shape stay keyed: the shape is drawn on a keyed ground, the shadow fades into `under`
  if(inset)
    ui_skin_inset(0, 0, w, h, r, ft, fb);
  else
    ui_skin_raised(0, 0, w, h, r, d, ft, fb, under);

  displaydata = save;
  c->px = store;
  c->w = (uint16)w;
  c->h = (uint16)h;
  c->tag = tag;
  c->epoch = ui_skin_epoch;
  c->ready = 1;
}

void ui_skin_blit(const ui_skin_cache *c, uint32 x, uint32 y)
{
  uint32        row, col;
  uint16       *dst;
  const uint16 *src = c->px;

  for(row = 0; row < c->h; row++)
  {
    dst = displaydata.screenbuffer + (y + row) * displaydata.pixelsperline + x;

    for(col = 0; col < c->w; col++, src++, dst++)
      if(*src != UI_SKIN_KEY)
        *dst = *src;
  }
}

//----------------------------------------------------------------------------------------------------------------------------------
//Ring gauge. Static chrome (drawn once per screen, not per pass): one pass over the bounding box, integer only. The angle of a
//pixel is a first-quadrant atan polynomial in 1/1024 turns (error about 0.2 degree).

static uint32 sk_isqrt(uint32 v)
{
  uint32 r = 0, b = 1u << 30;

  while(b > v)
    b >>= 2;
  while(b)
  {
    if(v >= r + b)
    {
      v -= r + b;
      r = (r >> 1) + b;
    }
    else
      r >>= 1;
    b >>= 2;
  }

  return r;
}

//atan of p/q in 1/1024 turns, 0 <= p <= q
static uint32 sk_atan(uint32 p, uint32 q)
{
  uint32 t;

  if(!q)
    return 0;

  t = (p * 256) / q;
  return ((128 * t) >> 8) + ((45 * t * (256 - t)) >> 16);
}

//Angle of (X, Y) counterclockwise from +X, 0..1023
static uint32 sk_phi(int32 X, int32 Y)
{
  uint32 ax = (uint32)(X < 0 ? -X : X), ay = (uint32)(Y < 0 ? -Y : Y), a;

  a = (ay <= ax) ? sk_atan(ay, ax) : 256 - sk_atan(ax, ay);

  if((X >= 0) && (Y >= 0))
    return a;
  if((X < 0) && (Y >= 0))
    return 512 - a;
  if((X < 0) && (Y < 0))
    return 512 + a;

  return (1024 - a) & 1023;
}

void ui_skin_ring(uint32 cx, uint32 cy, uint32 r_out, uint32 thick, uint32 pct, uint32 colour, uint32 under, uint32 tick_pct)
{
  int32   dx, dy;
  uint32  r_in = r_out - thick, d4, cov, gl, theta, sweep = (pct * 1024) / 100, c, track = SK_WELL_B, tick = (tick_pct * 1024) / 100;
  uint16 *row;

  for(dy = -(int32)(r_out + 2); dy <= (int32)(r_out + 2); dy++)
  {
    row = displaydata.screenbuffer + (cy + dy) * displaydata.pixelsperline;

    for(dx = -(int32)(r_out + 2); dx <= (int32)(r_out + 2); dx++)
    {
      d4 = sk_isqrt((uint32)(dx * dx + dy * dy) * 16);          //distance in quarter pixels

      if((d4 > (r_out + 2) * 4) || (d4 + 8 < r_in * 4))
        continue;

      //Coverage of the ring body, 0..4 (anti-aliased edges), and the glow band just outside the arc
      cov = 4;
      if(d4 + 2 > r_out * 4 + 4)
        cov = 0;
      else if(d4 + 2 > r_out * 4)
        cov = (r_out * 4 + 4 + 2 - d4) / 2;
      if(d4 + 2 < r_in * 4 + 4)
      {
        if(d4 + 2 < r_in * 4)
          cov = 0;
        else
          cov = (cov * (d4 + 2 - r_in * 4)) / 4;
      }
      if(cov > 4)
        cov = 4;

      theta = (256 + 1024 - sk_phi(dx, -dy)) & 1023;
      gl = 0;

      if(theta < sweep)
      {
        if((d4 > r_out * 4) && (d4 <= (r_out + 2) * 4))
          gl = 5 - ((d4 - r_out * 4) * 5) / 8;       //glow: up to 40 % at the edge fading over 2 px
        else if((d4 < r_in * 4) && (d4 + 8 >= r_in * 4))
          gl = 3;
      }

      if(!cov && !gl)
        continue;

      if(cov)
      {
        c = (theta < sweep) ? colour : track;

        if(theta < sweep)
          c = ui_skin_mix(ui_skin_gloss_top(colour), colour, (d4 > r_in * 4 + thick * 2) ? 256 : 0);
        if(tick_pct && (theta + 5 >= tick) && (theta <= tick + 5) && (d4 + 4 > r_in * 4) && (d4 < r_out * 4 + 4))
          c = 0x00F2F5F8;
        c = ui_skin_mix(under, c, cov * 64 - (cov == 4 ? 1 : 0));
      }
      else
        c = ui_skin_mix(under, colour, gl * 20);

      display_set_fg_color(c);
      row[cx + dx] = displaydata.fg_color;
    }
  }
}

//----------------------------------------------------------------------------------------------------------------------------------
//Skin v2

//An indicator: a small recessed socket (dark rim top-left, light rim bottom-right, deep floor) with a lit LED in it: a soft glow on the
//face around the socket, the lamp as a gradient bar and a 1 px specular line along its top
void ui_skin_led(uint32 x, uint32 y, uint32 w, uint32 colour)
{
  uint32 glow = ui_skin_mix(SK2_FACE_B, colour, 46);

  ui_skin_rrect(x - 4, y - 4, w + 8, 11, 5, glow, glow);
  ui_skin_inset(x - 2, y - 2, w + 4, 7, 3, 0x0004060A, 0x000A0D12);
  ui_skin_rrect(x, y, w, 3, 1, ui_skin_mix(colour, 0x00FFFFFF, 70), ui_skin_mix(colour, 0, 60));
  display_set_fg_color(ui_skin_mix(colour, 0x00FFFFFF, 150));
  display_draw_horz_line(y, x + 1, x + w - 2);
}

//A slim 3 px lamp with no socket or glow: the RUN/STOP key is only 18 px high (it sits under the MCP chip), so the full socketed lamp does not fit
void ui_skin_led_slim(uint32 x, uint32 y, uint32 w, uint32 colour)
{
  ui_skin_rrect(x, y, w, 3, 1, ui_skin_mix(colour, 0x00FFFFFF, 70), ui_skin_mix(colour, 0, 60));
  display_set_fg_color(ui_skin_mix(colour, 0x00FFFFFF, 150));
  display_draw_horz_line(y, x + 1, x + w - 2);
}

void ui_skin_led_v(uint32 x, uint32 y, uint32 h, uint32 colour)
{
  uint32 glow = ui_skin_mix(SK2_FACE_B, colour, 46);

  ui_skin_rrect(x - 4, y - 4, 11, h + 8, 5, glow, glow);
  ui_skin_inset(x - 2, y - 2, 7, h + 4, 3, 0x0004060A, 0x000A0D12);
  ui_skin_rrect(x, y, 3, h, 1, ui_skin_mix(colour, 0x00FFFFFF, 70), ui_skin_mix(colour, 0, 60));
  display_set_fg_color(ui_skin_mix(colour, 0x00FFFFFF, 150));
  display_draw_vert_line(x, y + 1, y + h - 2);
}

uint32 ui_skin_state_text(uint32 led)
{
  return (led == RED_COLOR) ? SK2_STOP_TXT : (led == GREEN_COLOR) ? SK2_RUN_TXT : led;
}

uint32 ui_skin_led_text(uint32 block)
{
  return (block == BLACK_COLOR) ? 0x00AEB8C4 : block;
}

//Plot well: exactly the stock plot rectangle, x 2..729, y 48..479 (728 x 432): no plot pixel is given up to the frame except the four corner
//cuts (radius 5). The bezel lives in the margins the stock screen leaves (ui_skin_bars).
#define PW_X   2
#define PW_Y   48
#define PW_W   728
#define PW_H   432
#define PW_R   5

void ui_skin_plot_clear(void)
{
  //One fill, the same pixels as the stock clear
  display_set_fg_color(SK2_PLOT);
  display_fill_rect(PW_X, PW_Y, PW_W, PW_H);
}

//Pixels the corner cuts take from the well (the whole pixel loss of the frame)
uint32 ui_skin_plot_cut_pixels(void)
{
  uint32 i, n = 0, r = sk_rad(PW_W, PW_H, PW_R);

  for(i = 0; i < r; i++)
    n += 4 * sk_ins[r][i];

  return n;
}

void ui_skin_plot_frame(void)
{
  uint32 i, ins, r = sk_rad(PW_W, PW_H, PW_R);

  display_set_fg_color(SK2_GROUND);
  for(i = 0; i < r; i++)
  {
    ins = sk_ins[r][i];
    if(ins)
    {
      display_draw_horz_line(PW_Y + i, PW_X, PW_X + ins - 1);
      display_draw_horz_line(PW_Y + i, PW_X + PW_W - ins, PW_X + PW_W - 1);
      display_draw_horz_line(PW_Y + PW_H - 1 - i, PW_X, PW_X + ins - 1);
      display_draw_horz_line(PW_Y + PW_H - 1 - i, PW_X + PW_W - ins, PW_X + PW_W - 1);
    }
  }
}

//An LED dot in a round recessed socket, centred on cx, cy (the pill chips' indicator): a glow on the face, a 9 px socket, a 5 px lamp
void ui_skin_icon(uint32 x, uint32 y, const uint16 *rows, uint32 colour)
{
  uint32 r, c, c0;

  display_set_fg_color(colour);

  for(r = 0; r < 12; r++)
  {
    for(c = 0; c < 16; c++)
    {
      if(!(rows[r] & (0x8000 >> c)))
        continue;

      for(c0 = c; (c < 16) && (rows[r] & (0x8000 >> c)); c++);

      display_draw_horz_line(y + r, x + c0, x + c - 1);
    }
  }
}

void ui_skin_dot(uint32 cx, uint32 cy, uint32 colour)
{
  uint32 glow = ui_skin_mix(SK2_FACE_B, colour, 40);

  ui_skin_rrect(cx - 6, cy - 6, 13, 13, 6, glow, glow);
  ui_skin_inset(cx - 4, cy - 4, 9, 9, 4, 0x0004060A, 0x000A0D12);
  ui_skin_rrect(cx - 2, cy - 2, 5, 5, 2, ui_skin_mix(colour, 0x00FFFFFF, 70), ui_skin_mix(colour, 0, 60));
  display_set_fg_color(ui_skin_mix(colour, 0x00FFFFFF, 170));
  display_draw_horz_line(cy - 2, cx - 1, cx);
}

//A key that shows a value (not a chip): the recessed value well inside a raised key, drawn after the key
void ui_skin_value_well(uint32 x, uint32 y, uint32 w, uint32 h, int active)
{
  if(active)
    ui_skin_inset(x, y, w, h, 4, 0x008E98A4, 0x00A6B0BB);
  else
    ui_skin_inset(x, y, w, h, 4, SK2_WELL_T, SK2_WELL_B);
}

//A right-column key with a faint group tint (v2): raised, or pushed in (ui_skin_btn's pressed look). Returns the label colour
uint32 ui_skin_key(uint32 x, uint32 y, uint32 w, uint32 h, uint32 r, uint32 d, int mode, uint32 tint)
{
  if(mode)
    return ui_skin_btn(x, y, w, h, r, d, mode, 0, 0);

  ui_skin_raised(x, y, w, h, r, d, ui_skin_mix(SK2_FACE_T, tint, 26), ui_skin_mix(SK2_FACE_B, tint, 26), SK2_GROUND);
  return (tint == 0x00FF6060) ? SK2_STOP_TXT : (tint == 0x0050E090) ? SK2_RUN_TXT : SK_TXT;
}
