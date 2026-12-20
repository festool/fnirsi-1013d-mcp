# UI restyle prototype: raised "neumorphic" panels (host renders only)

Status: **prototype**. Branch `ui-restyle-proto` (from fw 0.4.18, 7854eb1). Nothing is installed, merged or benched. Every picture here is a
host render by the firmware's own drawing code (`menu.c`, `scope_functions.c`, `eye_view.c`, `ui_settings_ui.c`, `eye_setup.c`,
`eye_study_ui.c` with `display_lib.c` and the panel's fonts); the only synthetic parts are the scope trace in the plot area and the
numbers on the cards. **Nothing ran on the device**: all cost statements below are reasoning, not measurement.

The owner's brief: a dark slate theme with raised, three-dimensional panels ("panels with a sense of depth"), after an iPad dashboard photo:
soft cards, raised pill buttons, inset wells for readouts, one active tab, ring gauges, glowing accents.

## 1. Result in one paragraph

The chrome (top bar chips, right-hand button column, bottom cards, eye button row, quality badge, the Quality overlay, the full-screen pages) now
reads as raised keys and cards, and the numeric readouts sit in recessed wells. That works well where the panel is drawn on a slate ground
(top bar, right bar, pages, the eye's button tray, the overlay). It works only weakly on the Scope screen's bottom cards, because they stand on
the black plot and a shadow cannot be darker than black: there the depth comes from a lit edge and a gradient only. The plot area, the trace
colours and the eye heat map are untouched (checked pixel by pixel on the eye screen: 0 differences in the plot area outside the badge and the
button tray). The whole screen does not look like the photo (the plot is a large black field and the largest font is 24 px); it looks like the
stock screen with keys that have depth. See section 9 for what still looks wrong.

## 2. Palette (0x00RRGGBB; the panel is RGB565, so the real values are the nearest 5/6/5 bits)

| Role | Value | Where |
|---|---|---|
| Ground `SK_BG` | `171B21` | top bar, right bar, full-screen pages |
| Button face top / bottom `SK_FACE_T/B` | `465362` / `2B323C` | right-bar buttons, chips, tabs |
| Row card top / bottom | `353E4A` / `29303A` | page rows (Settings, Eye setup) |
| Card top / bottom | `313945` / `232A33` | dashboard cards |
| Navy face `SK_NAVY_T/B` | `4868A8` / `243A66` | Menu, Move, Back, page buttons, eye buttons (the stock dark blue family) |
| Highlight `SK_HI` | `8A98AB` | 1 px crescent, top-left of every raised face |
| Shadow `SK_SHADOW` | `020304` | darkest shadow band |
| Well top / bottom | `0C0F13` / `141920` | readout wells, tracks, reading well |
| Well rim dark / light | `050607` / `404B58` | top-left 2 px / bottom-right 1 px |
| Top bar lip | `2C353F`, `141A20`, `080B0E`, `020304` | rows 44..47: a lit lip falling into the plot's black |
| Right bar edge | `485463`, `2A323C` | columns 730, 731 |
| Overlay face top / bottom | `1E242B` / `14181D` | the Quality overlay (added to the 1/16 dimmed plot) |
| Text primary `SK_TXT` | `F2F5F8` | values, labels on buttons |
| Text label `SK_LABEL` | `AEB8C4` | small grey labels, criteria lines |
| Text dim `SK_DIM` | `8C96A2` | disabled, tertiary (not on button faces) |
| Cyan | `38D6F0` | information, measured quantities, the active tab |
| Green / amber / red | `3FD07A` / `FFB000` / `FF4040` | **grade and run state only**, as today (see section 6) |
| Purple / pink | `A974FF` / `FF62AE` | shown in the catalogue only; no function assigned |

## 3. Shapes, spacing, type

- **Radii** (corner table covers 1..10 px): 10 for the 44..50 px keys (right bar, eye buttons, page buttons), 8 for 35..38 px keys (Menu, sun, Move)
  and the overlay panel, 9 for rows and tabs, 4 for the channel / ACQ / trigger / generator chips and the stock-size cards, 6 for the RUN / STOP chip,
  9 for the quality badge (a full pill, 18 px high), 12 for dashboard cards (needs a table entry up to 12; the prototype's table stops at 10, so the
  dashboard uses 10 clamped, see `ui_skin_rrect`).
- **Depth** (px of shadow inside the footprint, bottom and right): keys 3, rows 3, cards 4, chips 2, Move / RUN chip 1 to 2.
- **Footprints**: every helper draws inside the rectangle the stock code used. The shadow is part of the footprint, so the drawn face is `d + 1` px
  smaller than the rectangle and **hit areas stay as they are** (none of `ui_eye.h`, `ui_settings.h`, `ui_meas.h`, `touch_pick.c` was changed).
- **Spacing**: the stock 4 / 6 / 12 px steps are kept; no layout moved. The one exception: Settings / Eye setup step rows draw their card 2 px
  further right (`cw = mx - x + 2`) so the value well fits; the steppers are drawn over the card's tail and keep their hit areas.
- **Type scale (real fonts, no scaling)**: 13 px `font_2` for units, labels, criteria lines and card text; 16 px `font_3` for key labels and values;
  24 px `font_5` for page titles and ring numerals. No bigger size exists; the photo's big numerals (about 50 px) are not reproducible without
  pixel doubling (not done). There is no Hangul and no anti-aliasing.

## 4. The recipes (all in `firmware/scope/ui_skin.c`)

Primitive: `ui_skin_rrect(x, y, w, h, r, ctop, cbot)`: a rounded rectangle as one `display_draw_horz_line` per row. The row's first pixel comes from
an integer corner table `sk_ins[r][row]` (built once, about 400 integer steps, no sin / cos as `display_fill_rounded_rect` uses); the colour is a
fixed-point lerp ctop -> cbot, **one per row** (not per pixel). No blur, no alpha blend, no float.

**Raised** (`ui_skin_raised(x, y, w, h, r, d, ft, fb, under)`), footprint w x h, `fw = w - d`, `fh = h - d`:
1. shadow: for k = d .. 1, a rounded rect `(x + k, y + k, fw, fh)` in `mix(SHADOW, under, k / (d + 2))`: the copy nearest the face is darkest, the
   outermost fades into the ground;
2. highlight: `(x, y, fw, fh)` filled `SK_HI` fading down to `mix(SK_HI, fb, 59 %)`;
3. face: `(x + 1, y + 1, fw - 1, fh - 1)` with the gradient `ft -> fb`. The highlight shows only as a 1 px crescent top-left, because the face's
   bottom-right corner coincides with the highlight's.
Cost: `d + 2` overlapping fills, about `(d + 2) x area` pixel writes (keys: 5 fills).

**Inset / pressed** (`ui_skin_inset`): a `SK_WELL_LT` rrect over the whole footprint, a `SK_WELL_DK` rrect one pixel smaller (shows as a 2 px dark
rim top-left; the light 1 px rim shows bottom-right), then the face `(x + 2, y + 2, w - 3, h - 3)` with a dark-to-slightly-lighter gradient. A
pressed key = the same footprint pushed in, label in the stock orange `ITEM_ACTIVE_COLOR`.

**Button** `ui_skin_btn(..., mode, ft, fb)`: mode 0 raised, 1 pressed, 2 on (inset, green text); returns the label colour. Tinted faces (RUN green,
STOP red) use `ui_skin_gloss_top/bot` (colour 20 % towards white at the top, 22 % towards black at the bottom).

**Chip** `ui_skin_chip` (ui-guidelines section 3, one construction for the bar chips and the cards): raised grey box, the channel-coloured block over
its left end, rounded on the outer corners, square on the join (no notch), glossy. A touched chip is a light inset (so the stock black text still
reads; see section 10).

**Cached frame** `ui_skin_cache_raised` + `ui_skin_blit`: the frame is built once into a caller array (colour key `0x0001` marks the corners it does
not cover) and copied per pass with one compare per pixel. Used for the measurement cards (118 x 22) and the eye buttons (84 x 44, three frames:
raised, on, pressed).

**Ring gauge** `ui_skin_ring(cx, cy, r_out, thick, pct, colour, under, tick_pct)`: one pass over the bounding box, integer only: distance by an
integer square root, angle by a first-quadrant atan polynomial (about 0.2 degree), 4-level anti-aliasing on both edges, a 1 px glow outside the
arc, a white tick at the limit. Static chrome only (drawn once per screen).

**Bars** (`ui_skin_bars`): the top bar's lower edge is a lit lip over three darkening rows that run into the plot's black; the right bar's left edge
is a lit line. Four to five one-pixel lines.

**Well-fill bars** in the overlay: recessed track (rim + dark face) and a glossy rounded fill in the grade colour; the white limit ticks stay.

## 5. Component catalogue

`components.png` shows them: raised / pressed / on / disabled keys, a pill tab bar with one active tab (inset, cyan label), chips (CH1 / CH2),
the readout well, a card, ring gauges at 0 / 25 / 50 / 75 / 100 %, and the text colours on the card face. `recipe_steps.png` builds one key up in five
steps (flat box with border, + shadow, + highlight, + gradient, pressed).

| Component | Function | Used for |
|---|---|---|
| Card | `ui_skin_raised` d 3..4 | page rows, dashboard cards, bottom measurement cards (cached) |
| Raised key / pill | `ui_skin_btn` mode 0 | right bar, Menu, Move, Back, page buttons, eye buttons |
| Pill tab | `ui_skin_raised` d 2 / `ui_skin_inset` | tab bar (dashboard mock only; no firmware screen has tabs today) |
| Inset well | `ui_skin_inset` | value readouts on pages, reading well on the Study page, bar tracks |
| Chip | `ui_skin_chip` | CH1, CH2, ACQ, trigger, generator, cards' name block |
| Ring gauge | `ui_skin_ring` | dashboard mock only |
| Value readout | well + `font_3` / `font_5` text | pages, dashboard |

## 6. Colour rules

- Green, amber, red keep their meaning from `docs/ui-guidelines.md` section 3 and today's code: **PASS / GOOD / RUN = green, WARN / needs attention = amber
  (`FFB000`, WAIT = orange), FAIL / BAD / STOP / destructive = red**. The grade constants in `eye_view.c` (`EV_Q_GOOD 40D060`, `EV_Q_WARN`, `EV_Q_BAD`) are
  unchanged and still colour the badge text, the bars and the overlay words. (`SK_GREEN 3FD07A` in the catalogue and the dashboard is a hair different
  from `EV_Q_GOOD`; a roll-out must use the firmware constants.)
- CH1 yellow and CH2 cyan stay the channel colours; the ACQ chip block stays green (orange in roll), the trigger block green.
- Cyan (`38D6F0`) means "information / a measured quantity / the active tab"; it is not a state. Light blue `70B8FF` (reflection reference) stays.
- Purple and pink have **no function** in this proposal. The photo uses five accents decoratively; this firmware gives colour a meaning
  ("colour carries state"), so they are not used on any firmware screen.
- A key never changes colour to show state except RUN / STOP (green / red, as since fw 0.2.68) and Quality while on (green face).

## 7. Cost, the per-pass rectangle and a static chrome layer

Coordinator constraint (checked in `scope_functions.c` and `eye_view.c`): a scope pass (about 30 / s) draws the plot area into `displaybuffertmp` and copies
**one rectangle, x 2..730, y 48..480 (728 x 432)** to the screen; the top bar (y < 48) and the right bar (x >= 730) are drawn on events only; the
bottom measurement cards and everything inside the rectangle are redrawn every pass. The eye screen does the same: `eye_view_display` clears and redraws
the whole rectangle every pass (map, text, badge, overlay, buttons), then copies it.

| Component | Where | When drawn | Cost (reasoned, not measured) | How kept cheap |
|---|---|---|---|---|
| Right-bar keys (8), top-bar chips, Menu, sun, Move, RUN chip, generator, Back / page buttons | outside the rectangle | on events (touch, state change) | key 51 x 50: 5 fills, about 11k pixel writes; 8 keys about 90k; the six chips about 100k | none needed |
| MCP chip (redrawn every 100 ms) | top bar | timer | stock: one fill; skin: a raised small chip, about 1.5k pixels | draw it with the cached-frame helper (not done in the prototype, the host render has no MCP chip) |
| Bottom measurement cards (6) | **inside**, every pass | per pass | stock: fill 118 x 22 + block, about 3.3k pixels a card (20k for six). Skin: cached frame blit with key compare 2.6k + two name-block gradient fills about 1.6k = 4.2k a card (25k for six): +25 % on the cards, +5k pixels, about 1.5 % of the pass's 315k-pixel clear and copy | frame cached in a 5.2 KB array, copied; only the block and the text are drawn |
| Eye button row (5 keys) | **inside**, every pass | per pass | stock: fill + outline 84 x 44, about 3.7k a key; skin: cached frame blit 3.7k a key: the same | three cached frames of 7.4 KB (raised, on, pressed); label drawn on top |
| Eye button tray | **inside**, every pass | per pass | two fills of 458 x 52: about 48k pixel writes, +15 % of the 315k-pixel clear. The largest added per-pass cost of the prototype | fold it into the clear: the existing row `memset` for rows 428..479 becomes a row fill with the tray colour for the tray's columns (same pixel count as today), or cache it (47 KB). Not done |
| Quality badge | **inside**, every pass | per pass | 3 fills (rim, lit rim, face) of about 230 x 20: about 12k pixels (stock about 4k) | cacheable per width; or two fills instead of three |
| Quality overlay (427 x 278) | **inside**, while open | per pass | the stock dim loop already touches 118.7k pixels (shift, mask). The skin adds one add per pixel (the face tint, one lerp per row) and a perimeter of about 5k pixels (two outlines 2 x 1.4k, two shadow strips about 2k) | no per-panel shadow rects, no blur; the face is the dimmed plot plus a constant; corners are left out of the loop with an 8-entry table |
| Overlay bars (4) | inside | per pass | about 3.5k pixels each (stock about 1.4k) | none needed |
| Ring gauges | dashboard mock only | once | (2 r + 4)^2 = 11.7k pixels at r 52, each with an integer sqrt and a polynomial: on the order of 1..2M cycles per gauge (reasoning only; ARM926 timing unknown here) | static chrome: draw once into a cache or directly when the page opens |

**Static chrome layer** (how to draw it once): the parts that do not change per pass and sit inside the rectangle are the eye tray and the empty card frames.
Draw them once into `displaybuffertmp`'s source (or a 458 x 52 and a 118 x 22 bitmap, 52 KB together) and `memcpy` rows instead of calling the shape
code; the per-pass work is then a row copy plus the changing text, which is what the cards and eye buttons already do here with their cached frames. For
the stock-style clear (`memset` of 728 x 432) the tray rows can be written from the cached tray bitmap at the same time.

**Memory** (static `.bss`, reasoned): card cache 5.2 KB, eye button caches 22 KB, corner table 121 B: about 28 KB. Not checked against the image's
`.bss` budget.

**Not measured**: every time in this section (host only, no device). Sizes: section 13.3 has the ARM build (`make gcc10`); the figures above were reasoned before it.

## 8. What the prototype changes in the code

New: `firmware/scope/ui_skin.c/.h` (about 410 lines). `ui_skin_on` (default `UI_SKIN_DEFAULT`, 0): **with it off every call site keeps its stock
path**, byte for byte. Hooks (all `if(ui_skin_on) ... else <old code>`): `menu.c` (`scope_chip`, the eight right-bar keys through one pattern, Menu, sun, Move,
RUN chip, generator box and state outline, battery clear, the clears of the bars and chips use `ui_skin_ground()`), `scope_functions.c` (`scope_draw_card`),
`eye_view.c` (badge, overlay panel and bars, buttons, tray), `ui_settings_ui.c` (`button`, `ui_page_row`, `ui_page_header`), `eye_setup.c` (note line ground),
`eye_study_ui.c` (reading well). Host renders: `host_tests/scope_shot.c`, `page_shot.c`, `dash_shot.c`, `skin_stubs.c` (`make skin-shots`; not in `all` / `test`).

Pictures (`docs/plans/ui-restyle-shots/`): `a_scope_normal.png` (+ `_stock`), `b_eye_quality_overlay.png` (+ `_stock`), `b_eye_plain.png`, `c_eye_setup.png`
(+ `_stock`), `d_settings_page.png` (+ `_stock`), `e_eye_study.png`, `compare_before_after.png`, `dashboard_quality_mock.png`, `components.png`,
`recipe_steps.png`, iteration pictures `iter1_*`, `iter2_*`, `iter3_*`, `iterations_topbar.png`. Reproduce: `make skin-shots` in `host_tests`, then
`scope_shot scope|eye|eyeov skin0|skin1` (the eye modes read the blob that `docs/plans/ui-restyle-shots/mkeye.py` writes), `page_shot settings|setup|study N`,
`dash_shot dash|catalog|recipe`.

## 9. Iterations of the main panel recipe, and what still looks wrong

1. **Iteration 1** (`iter1_scope_weak_contrast.png`, `iterations_topbar.png`): ground `1B2027`, face `343D48 -> 262D36`, highlight `667282`. Honest verdict
   when opened: "flat boxes with soft borders"; the face was barely lighter than the ground and the shadow could not be seen. The shape recipe was right, the
   contrast was not.
2. **Iteration 2**: ground `171B21`, face `465362 -> 2B323C`, highlight `8A98AB`, shadow `020304`, a flat face for the sun icon (the icon's own background had shown
   as a square). Keys now read as raised (see `a_scope_normal.png`). The Quality overlay stayed a black box with a thin edge
   (`iter2_overlay_dim_only.png`): dimmed to a sixteenth it has no surface for a bezel to belong to.
3. **Iteration 3**: the overlay's face is the dimmed plot plus a slate tint that darkens downwards, a rounded bezel (lit top-left, dark bottom-right, a softer second line
   inside), a 3 px drop shadow on the plot, glossy rounded bars (`iter3_overlay_lift_low_contrast.png`). It looked right but measured badly.
4. **Iteration 4** (contrast, final): the contrast table (section 10) showed red `FF4040` at 3.7:1 and dim grey at 4.1:1 on the iteration-3 face (`2A323C`); the face was
   darkened to `1E242B -> 14181D` (red 4.5:1) and the overlay's criteria lines moved from `909090` to `SK_LABEL`.

Still wrong, plainly:
- **The Scope screen is mostly a black plot.** Bottom cards on black have no visible shadow; they look only slightly raised. A slate tray behind the card row would fix
  it but sits inside the plot rectangle (rejected: "plot area stays as it is").
- **Gradient banding.** RGB565 has 6 bits of green; a 12-step gradient shows as 3..5 px bands at 3 x zoom (`iterations_topbar.png`). Acceptable at 1 x, visible on a large face. A
  two-step face or an ordered dither would hide it; not tried.
- **Big numerals** (photo) cannot be done with a 24 px largest font; the ring numerals are 24 px inside a 104 px ring.
- **Rings** have square caps and approximate anti-aliasing; the glow is weak. They are drawn only in the mock.
- **The overlay's text is still dense 13 px text** on a lighter panel; the bezel adds polish, not structure.
- **Touched states** are rendered only for the keys that were rewritten (see section 10); the chips' touched state is a light inset with the old black text, which has not
  been rendered or looked at.
- The main menu column, the dropdowns (channel, ACQ, trigger, generator), the CTRL page, Bode and Spectrum chrome, dialogs and Diagnostics are **not** restyled.

## 10. Feasibility

**Contrast** (WCAG relative luminance, computed from the hex values; body text >= 4.5:1, large (24 px / 16 px bold) >= 3:1):

| Text | on ground `171B21` | on key face top / bottom `465362` / `2B323C` | on row card `353E4A` / `29303A` | on well `0C0F13` | on overlay face `1E242B` | stock card `444444` |
|---|---|---|---|---|---|---|
| Primary `F2F5F8` | 15.8 | 7.2 / 11.8 | 9.9 / 12.2 | 17.6 | 14.3 | 8.9 |
| Label `AEB8C4` | 8.6 | **3.9** / 6.4 | 5.4 / 6.6 | 9.6 | 7.8 | 4.8 |
| Dim `8C96A2` | 5.8 | **2.6** / 4.3 | **3.6** / 4.4 | 6.4 | 5.2 | 3.2 |
| Cyan `38D6F0` | 9.9 | 4.5 / 7.4 | 6.2 / 7.6 | 11.0 | - | 5.6 |
| Green `3FD07A` | 8.7 | **3.9** / 6.5 | 5.4 / 6.7 | 9.6 | - | 4.9 |
| Amber `FFB000` | 9.4 | 4.3 / 7.1 | 5.9 / 7.3 | 10.5 | - | 5.3 |
| Red `FF4040` | 5.0 | **2.3** / 3.7 | **3.1** / 3.8 | 5.5 | 4.5 | 2.8 |

Findings: labels and dim text must not sit on a key face's lit top half (3.9 and 2.6); keep them on the ground, the wells and the cards' lower half, and keep key labels
primary white. Red text belongs on the ground or in a well (the overlay face was darkened for it). Stock `UI_CARD_DIM_COLOR 909090` on the stock card `444444` is 3.1:1, so the
skin's well and card faces are not worse than today. The firmware's small fonts are 13 px bitmap fonts with no anti-aliasing; 4.5:1 is a floor for them, not a goal.

**Touch targets**: unchanged. Every helper stays inside the stock rectangle; no hit-test table or constant was touched (`ui_eye.h`, `ui_settings.h`, `ui_meas.h`, `touch_pick.c` are
untouched in the diff). Eye buttons stay 84 x 44, page steppers 80 x 44, right-bar keys 51 x 50. The drawn face is 3 px smaller than the hit area on keys, so the visible key
is slightly smaller than what responds.

**Tests** (this branch, in the `rd-uiproto` container, `make OUT=... test`):
- C host suite with the skin **off** (default): passes, rc 0, nothing changed. With `-DUI_SKIN_DEFAULT=1` for the whole suite: also passes: none of the C tests links the chrome code. The
  Classic golden `0x3B7C80A1` (`test_eye.c` line 870) is unchanged (the eye map render is not touched; 0 plot-area pixel differences between skin 0 and skin 1 on the eye screen).
- Python screen tests that read `eye_shot` pixels (`mcp/tests/test_canfd_eye_mask_mode.py`, `test_canfd_eye_quality.py`, `test_canfd_eye_recwidth.py`). On this Mac 32 of the 101 tests in
  those three files already fail with the skin off, **before my change**, because the host's scipy is built for numpy < 2.3 and numpy 2.5.3 is installed (`ImportError: numpy.core.multiarray
  failed to import`); they are not related to the skin. With the skin forced on (a `cc` wrapper adding `-DUI_SKIN_DEFAULT=1`) these **5 additional** tests fail, all in
  `test_canfd_eye_mask_mode.py`: `test_vertical_scale_pixels_match_the_screen[-1000-3000-0]`, `[-1100-3500-0]`, `[0-4000-1]`, `[500-3500-2]` and
  `test_scale_does_not_touch_overlay_badge_buttons_or_mask_label`. Reason: they exempt the button row only from x 280 (`ok[280:] |= y >= 380`) and the skin's tray starts at x 268
  (columns 272..279 differ at the tick rows), which is chrome. **Unverifiable here**: the three `test_screen_*` tests in `test_canfd_eye_quality.py` (badge green pixel count in
  `470..728 x 83..102`, "overlay dims to a sixteenth" in `700..724 x 110..370`, the five button cells and "nothing but the badge changes in that corner"); they fail on the broken
  environment with the skin off too. Reading them: the badge test would change (rim and face colours differ), the dim test would fail (the face tint lifts the dimmed pixels above a third of the
  plot behind them), and the button-cell test would see changed cells. So **about 8 existing pixel expectations change**, all in the eye screen chrome; the plot expectations do not.
  The only file I edited for them is the build list in `test_canfd_eye_quality.py` (adds `ui_skin.c` to the `eye_shot` sources, needed because `eye_view.c` now calls it even with the skin off).
- Build files edited: `firmware/scope/Makefile` (`ui_skin.c` in `SRCS`), `host_tests/Makefile` (`ui_skin.c` in `eye_shot` / `study_shot`; the `skin-shots` target). The ARM build was **not** run.

**Files for a full roll-out** (call sites of `display_fill_rounded_rect` / `display_draw_rounded_rect`): `menu.c` 297 (about 30 are done: the bar chips and keys; the rest are the fold-out menus, the
channel / ACQ / trigger / generator dropdowns, REF and MATH menus, brightness, RTC, calibration, file views), `bode_view.c` 14, `ctrl_page.c` 9, `ui_dlg.c` 5, `pc_hal_scope.c` 3 (the MCP chip),
`statemachine.c` 2, plus the drawers that use `display_fill_rect` boxes: `ui_diag_view.c` (Diagnostics), `ui_menu.c` / `ui_meas.c` (menu rows, measures menu cells), `trig_ui.c` (trigger menu),
`bode_ui.c`, `spectrum.c`, `cal_wiz_ui.c`, `slider_ov_draw.c`. About 12 files.

**Readability**: the fonts have 13 / 16 / 24 px only, no Hangul, no anti-aliasing: the photo's small grey Korean labels cannot be matched; use `SK_LABEL` (7.8..8.6:1 on the ground) never `SK_DIM` on a lit
face. The gradient bands (section 9) and the 3 px smaller drawn key are the two things a user might notice first.

**Staged plan**
1. *Stage 1, chrome only (low risk)*: the skin file, a switch, the top bar, right bar, chips, keys, page rows and buttons, fold-out backgrounds; everything outside the 728 x 432 rectangle, so
   event-drawn only. Cost per event is a few tens of thousands of pixel writes. Risks: the touched states (stock text colours are chosen per mode), `.bss` for no caches yet, the touch
   pixel footprint, the Settings page restore path, and the 297 call sites each needing a decision. Update `ok[280:]` in the mask-mode test to the tray's x.
2. *Stage 2, eye screen (medium)*: tray, cached button frames, badge, overlay bezel and tint. Inside the per-pass rectangle: needs the tray folded into the row clear and the badge made cheap
   (two fills or cached); measure the pass time on the device first. Risks: the five pixel tests above, `.bss` +22 KB, tearing (no vsync: a longer pass tears more).
3. *Stage 3, cards and gauges (medium to high)*: the cached card frames, ring gauges and the dashboard layout for the Quality overlay, the pill tab bar if tabs are ever wanted. Risks: ring gauges
   cost about a millisecond or more each and must be static chrome; tabs are a new interaction (the guidelines say pages are reached by visible buttons, never a swipe: tabs are visible buttons, but a
   new navigation concept); the gauge fill is a derived number (value over twice the good limit): the mock's scale must be agreed before it is shown to a user; `ui-guidelines.md` section 3
   "Look: the makeover reorganises; it does not restyle" has to be changed by the maintainer first.
4. Always: a bench look on the real panel (RGB565 banding, glare, contrast under room light), which the host render cannot tell.

## 11. Unverified

- Anything on the device: pass time, tearing, `.bss`, how the gradients and the 3 px shadows look on the real LCD (gamma, viewing angle).
- The ARM build of `ui_skin.c` and the edited files (warnings, `-std`, mixed declarations in `menu.c`: the prototype declares `uint32 sk_tc` after statements).
- The touched states of chips and keys in the skin (only the idle state is rendered; the pressed key and the inset recipe are shown in `components.png` and `recipe_steps.png`).
- The three `test_screen_*` tests of `test_canfd_eye_quality.py` (environment).
- The Quality overlay as a ring-gauge dashboard is a mock, not a screen: no code path draws it; the values are the 2 Mb/s bench example's.
- Screens not rendered: main menu, dropdowns, CTRL page, Bode, Spectrum, dialogs, Diagnostics, calibration.

## 12. Skin v2 (Normal scope screen only, `ui_skin_on = 2`, `scope_shot ... skin2`)

Result: `ui-restyle-shots/a_scope_normal_v2.png`. Slate ground #2D333C for the bars and the plot margins; no colour fills on keys (the state is an
LED bar plus text colour; STOP/RUN text lifted to #FF7070/#50E090). Top-bar chips are a raised key (label + LED on the face) with a recessed value
well carved in (CH1/CH2/ACQ/T/50%/Move); top-bar keys are 41 px high (y 3..43) so the second value row fits. The plot is an inset well (#101316) with a
bezel and rounded corners; the bottom cards are cached inset frames with an LED bar. Per-pass cost: the plot clear writes the same 728 x 432
pixels as stock, the bezel/margins add about 9 k px of perimeter, the cards stay one cached 118 x 22 blit each. Event-drawn: the bars, the left
strip (x 0..1), the chips. Skin 0 and skin 1 renders are pixel-identical to before. Weak: the slider track's white window box and the black
track are unchanged (slider_ov_draw.c is shared with a host test that links no skin); right-column keys have text only, no LED, because they carry no state;
ACQ with a second label line draws no LED bar (no room).


### 12.1 v3 changes (`ui-restyle-shots/a_scope_normal_v3.png`)
Bottom cards are now raised cards (LED socket + name on the face) with the value as its own recessed cell. Indicators (channel LEDs, RUN/STOP) sit in a
small recessed socket with a glow, label and LED centred as a pair in the key (the RUN chip is a 26 px key). Right-column labels break at word
boundaries and are centred (T / CURSOR, V / CURSOR, SAVE / PIC, AUTO / SET; MEASURES is shown as MEAS because the word does not fit the 51 px key
in either font). The slider track and window box take slate colours through `sov_track_color` / `sov_window_color` (defaults unchanged; test_slider_ov passes).

### 12.2 v4 (`ui-restyle-shots/a_scope_normal_v4.png`)
Plot rectangle stock x 2, y 48, 728 x 432 (314 496 px); v4 the same rectangle, the only plot pixels given up are the four r 5 corner cuts (20 px, 0.006 %). The inset
bezel is drawn only in margins the stock screen leaves: rows 44..47 above the plot, columns 0..1 left, column 730 right (all event-drawn by `ui_skin_bars`); there is
no margin below the plot, so it has no bottom rim. The bottom measurements are muse-style pill chips in the stock 118 x 22 card footprint: a raised pill (cached
frame), a round LED socket in the channel colour, the label, and the value in its own recessed well. MEASURES is shown as MEAS- / URES (no smaller font exists:
the 13 px font gives 60 px for the word, the key face is about 47 px).

## 13. Runtime switch: Settings > Interface > "UI style" (Stock / Neumorphic)

Branch `ui-restyle-proto`; nothing pushed, installed or merged. Default is **Stock**; the user choice is only 0 (stock) or 2 (v4 skin + icons). Level 1 (the first
prototype) stays reachable only through `UI_SKIN_DEFAULT` / the host tools.

### 13.1 What it does
- Row "UI style" (tap toggles, value text Stock / Neumorphic) in a new group "Interface" on the Settings page (`ui_settings.c` rows / groups, `ui_settings_ui.c`). BACK and
  RESTORE move from 10 / 11 to 11 / 12 in the row table; the page layout did not move (the left column had room).
- `ui_skin_set(n)` sets `ui_skin_on` (2 or 0) and bumps `ui_skin_epoch`; every cached frame (`ui_skin_cache`: cards, eye buttons) carries the epoch it was built under and
  rebuilds on its next use when it differs, so no frame survives a switch in either direction.
- The page redraws at once in the new style. On leaving Settings with a changed style the screen behind it is rebuilt: both 800 x 480 buffers (`displaybuffertmp`,
  `maindisplaybuffer`) are cleared in full to the new ground (the loop writes the last row and column too: `display_fill_rect(0, 0, 800, 480)` stops at 799 x 479 because
  `display_set_dimensions` stores width - 1 / height - 1, so the stock screens never write them, and the old style's pixels would stay there), then
  `scope_setup_main_screen()` + `scope_display_trace_data()` draw the chrome and whichever view is on (scope, X-Y, spectrum, eye, Bode). "Restore default settings" resets the style to the default
  and takes the same path. The RTC clear and the MCP chip clear use `ui_skin_ground()` (black in Stock).
- Right column in Neumorphic (pickle's final mock): small vector icons (CTRL sliders, SAVE WAVE waveform, T CURSOR / V CURSOR cursor lines, MEAS ruler ticks, SAVE PIC camera) drawn
  with the existing horizontal-line primitive on each key, per-group tone differences (acquisition / cursors / files), an LED socket per group (STOP red, AUTO SET blue), label under the
  icon. Event-drawn outside the 728 x 432 copy rectangle; hit areas unchanged.
- Verified on the host through the real path (`scope_shot toggle`, `toggleeye`: the real `ui_settings_run()` driven by scripted touches): Stock -> Neumorphic -> Stock for the
  scope screen and the eye screen; whole 800 x 480 screen after the round trip is **identical, 0 pixels** to the stock render before it. Settings, eye setup and Study pages rendered in both styles (`page_shot ... skin0 | skin2`).
  Renders: `ui-restyle-shots/settings_uistyle_stock.png`, `settings_uistyle_neumorphic.png`, `scope_toggle_stock.png`, `scope_toggle_neumorphic.png`.

### 13.2 Persistence (a risk, stated plainly)
The style is saved in the settings record (sector 709, 256 little-endian words, words 0-1 checksum, words 2-3 version 0x0100 / 0x0015) in **word 108**, a spare word inside the
reserved block 80..119 (`firmware/README.md`: spare words 108..119 are the place for new UI values). Value `0x5A00 | style` (marker 0x5A00, bit 0 = Neumorphic). Layout and version are unchanged;
the checksum covers it as it does every word.
- Older images: do not read word 108. They load the record into the 256-word work buffer and write their own fields back into it (`scope_load_configuration_data` / `scope_save_config_data`), so an unknown word is carried through and the style survives a round trip through an old image. If the old image rejects the record (checksum / limits) it loads defaults and the next save writes a record with word 108 at whatever the work buffer holds (the read data, or 0): the new image then boots Stock. Not harmful. (From the code only; not run with an old image.)
- Newer image on an older record: word 108 is 0 (or anything without the marker) -> Stock. A word with another marker is ignored, never taken as a style.
- `settings_check.c` does not list word 108 (it checks listed fields only), so a record with the word at any value passes (`test_settings.c: test_style_word`).
- Residual risks: (1) the word is only written by the power-off save, as every setting; a crash before it loses the choice. (2) Another feature picking word 108 later would collide: it is documented
  here and in the code (`UI_STYLE_WORD`). (3) Not exercised on a card: the host test covers the codec and the checker, not the SD write.
If either of these is not acceptable, the fallback is to persist nothing: remove the save / restore lines (3 lines in `scope_functions.c`, `pc_hal_scope.c`) and the scope boots Stock.

### 13.3 Size (ARM, `make gcc10`, GCC 10.3.1, same `PC_FW_BUILD` / `SOURCE_DATE_EPOCH` for both)
| | stock `7854eb1` | this branch | delta |
|---|---|---|---|
| `.text` | 799,784 B | 839,352 B | **+39,568 B** |
| `.data` | 126,492 B | 126,668 B | +176 B |
| `.bss` (ELF section) | 8,391,088 B | 8,413,432 B | **+22,344 B** |
| image `.bin` | 970,240 B | 1,010,176 B | +39,936 B |
By object: `ui_skin.o` 31.6 KB text, `menu.o` +3.6 KB, `scope_functions.o` +4.3 KB (rest: settings, eye_view). Static data added (symbols, `nm -S`): eye button caches 22,176 B (3 x 84 x 44 x 2), card cache
5,192 B, icons / tables about 0.4 KB: 27.5 KB by symbol, the ELF `.bss` section grows by 22.3 KB (the rest is layout / alignment of the linked image; not investigated). Two build
facts: the code and the caches are in the image **also with Stock selected** (a build option to drop them was not made), and the image limit of the loader was not checked (`+39.9 KB`, 4 %).

### 13.4 Per-pass cost and memory
- **Stock: zero added drawing.** Every v2 branch is `if(ui_skin_on == 2)` around the stock call; the scope pass, the eye pass and the cards run the stock code; one compare per drawn item (a few
  per pass), no cache read. Stock renders are pixel-identical to the previous prototype stage on scope, eye, eye setup and Study (`cmp`), the Classic eye golden `0x3B7C80A1` is unchanged.
- **Neumorphic**, per pass (reasoned from section 7, not measured): plot clear the same 728 x 432 as stock; the 6 pill chips are 6 cached blits (118 x 22) + the value text in its well (+25 % pixels over stock cards,
  about +5k px); the bezel and margins are event-drawn (bars, strip). The right column icons and the top bar are drawn on events only.
- Memory: section 13.3.

### 13.5 Must be checked on the device (no hardware was available)
1. **Tearing / frame rate**: the scope pass writes `displaybuffertmp` and copies once; Neumorphic adds about 5k pixel writes in the rectangle. Compare the frame rate by eye and with the existing pass counter, Stock vs Neumorphic, at 1 ms/div and with eye / spectrum on.
2. **Touch hit areas vs drawn keys**: hit tables are untouched; the drawn face is 3 px smaller than the hit rectangle on keys and the top-bar keys are 41 px high (y 3..43) inside a hit band that is unchanged. Touch the face edges, the pill chips, the right keys and the Settings row with a finger.
3. **Brightness / legibility on the real LCD**: the slate ground (#2D333C) and the 13 px bitmap fonts with no anti-aliasing at 4.5:1 and below; STOP / RUN, channel colours and the value wells at the panel's own gamma and at the screen-brightness extremes.
4. **Pages that do not redraw on a switch**: Diagnostics and the mismatch page, calibration, file views, dropdown menus, the CTRL page: they draw their own screens from scratch on entry (so they pick the style up on the next opening) but they are not restyled and were not checked in both states; a switch happens only inside Settings, so they are not open at that moment.
5. **Persistence** (13.2) on a real card: switch, power off, power on; and an old image reading the record afterwards.
6. **Switching with the eye view / spectrum on**: host-checked for the eye; spectrum and Bode go through the same `scope_display_trace_data` call but were not run in the toggle harness.

## 14. v5 (device feedback on 0.4.20): CTRL page, eye buttons, eye setup page, dialogs, value colours

Neumorphic style only; Stock and skin level 1 are pixel-identical to before (`cmp` of 11 renders at skin 0 and skin 1: scope, eye, eye + Quality, the CTRL page on scope and eye, the Display fold-out, Settings,
eye setup, Study, the two confirm dialogs). Renders in `ui-restyle-shots/`: `eye_view_v5_neumorphic.png` / `_stock.png` (+ `eye_view_v5_quality_*`), `eye_setup_v5_*`, `eye_defaults_dialog_v5*`, `ctrl_fold_v5_*`, `a_scope_chips_v5.png`.

**CTRL page** (`ctrl_page.c`, `menu.c`; the keys that appear after CTRL, in the scope and in the eye view): raised slate keys, a 16 x 12 icon (`ui_skin_icon`: line runs, event-drawn),
label, value in a recessed well (Display, Eye setup / Trace style / Analyse), Grid with a green LED bar (on) or a dark one (off), V+ / V- keys around a channel well (name in the channel colour,
grey when off; one grouped card since v6, section 14.3), 50 % TRIG like AUTO SET. The Display fold-out: raised bezel panel, rows as keys, the chosen row pushed in with a lit dot, values in wells. Same rectangles and hit areas; all outside the 728 x 432 copy rectangle.

**Eye view bottom buttons** (`eye_view.c`): slate raised keys, icon over label (pause / play, reset, quality bars, sliders, cross), Quality latched in with a green LED while the overlay shows, a pressed key pushed in with the orange
label, an inert key grey. Still three cached frames of 84 x 44 (one set shared with skin level 1: +0 B). Per pass: the same 5 frame copies as before + 5 icons (about 12 line runs each, about 100 pixels) + one LED dot; the tray is two fills as before.

**Eye setup page** (`eye_setup.c`, `ui_settings_ui.c`): group accent colours: Bus sky `#5CC8F0`, Eye and mask amber `#FFB040`, Display / Guides / Trace violet `#C08CFF`, Auto setup mint `#70E0A0`; each row has an accent bar, the value text
takes the accent while it is "on", the group titles a lit accent dot, the steppers slate keys with the accent glyph, Eye defaults amber and Study violet labels, Back slate. **Overlaps** (checked in `test_ui.c: test_eye_page_overlap`, all page
rectangles pairwise): the stock page has **one**: the note band (cleared 20 px, y 410..429) reaches 4 px into the Auto setup row (y 426), so each step redraws over that row's top edge; Neumorphic clears 16 px (y 410..425),
and the v4 stepper card no longer runs 2 px under the "-" button (it stops 4 px before). 0 intersections in Neumorphic. Hit areas are unchanged. (Stock keeps its overlap: Stock must stay pixel-identical.)

**Dialogs** (`ui_confirm`: Eye defaults, the rate-change preset, Restore default settings, delete): raised slate bezel round an inset face, title in amber (destructive) or mint, a rule under it, text in the primary colour; Cancel a slate key,
the action key clear red (`#C0502F` to `#842A1C`) or green (`#278858` to `#186040`) with white text (4.7:1 to 9:1 on the red, 4.3:1 to 7.5:1 on the green). Study and the Settings pages take the slate keys (Back, Prev / Next / Close).

**Top bar** (`menu.c`): Move chip: the speed word is warm red-orange `#FF7F66` for fast and cool blue `#78C8FF` for slow (the word itself still tells them apart; the colour makes it a glance). Value colours by kind (rule below).

### 14.1 Value colour rule (extend this table to other screens; `SK2_V_*` in `ui_skin.h`)
A kind of value keeps one colour on every screen, on a value well (contrast on the well `#1C2026..#232830`); channel identity colours stay for LEDs, names and the trigger source.
| Kind | Colour | Contrast | Where |
|---|---|---|---|
| coupling + probe (DC 1X) | sky `#8FB8F0` | 7.3 to 9.4 | CH1 / CH2 chips |
| volts / div (vertical scale) | peach `#FFB070` | 8.3 to 10.7 | CH1 / CH2 chips |
| sample rate | mint `#70E0A0` | 9.1 to 11.8 | ACQ chip, line 1 |
| time / div (horizontal scale) | lilac `#C9A8FF` | 7.4 to 9.6 | ACQ chip, line 2 (orange stays when the trace is interpolated) |
| trigger mode (Auto / Normal / Single) | pink `#F0A0C8` | 7.5 to 9.7 | T chip |
| trigger edge symbol | coral `#FF8F7A` | 6.7 to 8.7 | T chip |
| trigger source | the channel colour (identity) | 13 to 15 | T chip |
| level / duty percent | teal `#7FE0D8` | 9.6 to 12.4 | 50 % chip |
| frequency | orange `#FFA040` | 7.3 to 9.5 | 50 % / 1.0kHz chip |
| Move fast / slow | red-orange `#FF7F66` / blue `#78C8FF` | 6.0 / 8.1 | Move chip |
A touched chip keeps black text on the light well (unchanged). For a new screen: pick the kind from this table before inventing a colour; a new kind takes a hue not used here.

### 14.2 Size, cost, risks
- ARM (`make gcc10`, same ids): over the 0.4.20 image `.text` +6,400 B, `.data` +288 B, `.bss` +8 B, image +6,656 B. (An earlier try that kept a second set of eye-button frames for skin level 1 cost +22 KB `.bss`; it shares one set now.)
  The ARM link caught a `strcmp` (the firmware links no C library): replaced by a local compare.
- Per pass: Stock zero added work. Neumorphic: the eye view adds about 100 icon pixels and one LED dot to the button redraw; the CTRL page, the fold-out and the setup page are event-drawn.
- Weak: the reset icon is a rough 16 x 12 loop; the value well widths assume font_2 values of 44 px or less (checked in `test_ctrl_skin_texts`); the setup page group "Display" has no title of its own (no free line) and is marked by its violet bars only;
  the fold-out's slide switch (Phosphor) keeps the stock green switch; Diagnostics, calibration, the file views, the Bode page's own right column and the main-menu dropdowns are still not restyled.
  Nothing here ran on the scope.

### 14.3 v6 (owner decision and feedback on the v5 renders)
Renders in `ui-restyle-shots/`: `eye_view_v6_*.png` (default look, guides on for comparison, V+ / V- pressed, Quality overlay pages 1 and 2), `scope_v6_*.png`, `scope_v6_trigger_chips.png`, `scope_v6_steppers.png`.
`scope_shot` got the arguments `trigmode= trigedge= trigtype= trigch= trigtouch ov2 press=ch1up|ch1down|ch2up|ch2down` for these. Stock and skin level 1: `cmp` of the same 11 renders as for v5 is identical except
the eye setup page and the two dialogs, where the Guides row now says "Off" (85 pixels: the value text; that is the default change below, not the style).

1. **Eye guides are off by default** (all styles; a behaviour default, not a look). `eye_cfg_defaults` sets `display = EYE_DISP_NOGUIDES` (CFG byte 62 bit 5), so a fresh configuration and Eye defaults both give Guides "Off";
   Setup > Guides turns them on again (the toggle is unchanged). The flag has always covered all the Graded guides, so the Dom / Th / Rec lines and labels, the Mask label **and** the sample point bracket (0 UI / SP / 1 UI) go with it.
   Saved settings: the SD record (sector 709, eye word 205, marker 0xD) stores the display byte, and `eye_persist_restore` starts from the defaults and overwrites `display` only when that marker exists. A scope that has already saved
   its eye settings keeps what it saved (Guides On stays On until Eye defaults or the Guides key); one that never saved any, or whose word is invalid, gets the new default (Off). No migration, no format change.
   The MCP `EyeConfig.defaults()` (simulator, `eye_set_cfg` merges, the protocol vectors built from it) carries the same byte (0x20); the dataclass field default stays 0 (a frame without byte 62 reads as "guides on", unchanged).
2. **Trigger chip edge glyph** (`menu.c`, Neumorphic only). The 14 x 14 glyph field sat at x + 65, y + 19 and was filled with a grey slot first: it overshot the value well's right rim by 2 px and touched its bottom rim.
   Now the glyph's ink (13 x 12 px: Edge rise / fall, Pulse, Nth) is drawn at x + 60, y + 18 with no slot, so it sits 3 px inside the well on the right and 2 px above the bottom rim; the source text (CH1 / CH2 / EXT) moves 2 px left
   so the gap to the glyph stays 2 px; the glyph is black while the chip is touched (the well is light then). Checked in 7 renders: rising, falling, Pulse, Nth, all three modes, all three sources, touched.
   The 50 % / 1.0kHz chip (generator) was measured too (`scope_shot gduty= gfreq=`): 50 % and 1.0kHz sit inside the well, but the duty text ended 1 px from the right rim and "100%" went 4 px past it; the duty
   text now starts 4 px further left in Neumorphic. Known limit: an 8-character frequency ("100.0kHz" to "999.9kHz", "10.00MHz") is about 54 px wide in font_2 and the well is 50 px inside, so those touch both rims
   (Stock fits them in the 62 px key). 1.0kHz .. 99.9kHz and 1.00MHz .. 9.99MHz fit. Fixing that needs a wider key or another text format, so it is left as it is.
3. **V+ / CH / V- is one grouped card** (`ctrl_page.c cp_stepper`, Neumorphic only; scope and eye views share it). One raised card (51 x 82), "V+" on its upper part, the recessed channel well in the middle (as before), "V-" on its lower part.
   Hit areas are unchanged (`ui_ctrl.c`: V+ runs to the middle of the well, V- from there; `test_ui.c` pins them). So **tapping the CH well does step V/div today**: the upper half of the well is V+, the lower half V-; there is no
   separate "channel name" action, and none was added. Pressed: only that half is pushed in (a darker pad over the V+ or V- part of the card, orange label), the other half and the well stay raised.
4. **Quality overlay frame** (`eye_view.c ev_draw_q_panel`, Neumorphic only). The original intent was a raised bevel: a lit outline top-left, a dark outline bottom-right, a softer second ring, and a near-black drop shadow, so the panel
   looks lifted off the plot. Over the dimmed (one sixteenth) near-black plot the dark outline (`#060809`) and the shadow (`#020304`) cannot be seen, so only the lit top and left sides read and the frame looks broken.
   Now the outer ring is light slate on all four sides (`#98A8BC` lit top-left, `#667789` bottom-right), the inner ring a softer slate on all four (`#465263`, `#38424F`), and the shadow is dropped (black on black). Both pages use the
   same function, so both are fixed. Skin level 1 keeps the old bevel (not asked, and it must stay as it was).
- Size (ARM, `make gcc10`, same ids, v6 against the v5 commit): `.text` +624 B, `.data` 0, `.bss` 0, image +512 B.
- Weak: with guides off by default a first-time eye view no longer shows the sample point bracket; if that should stay, the SP bracket needs its own flag (the CFG byte has no free bit: 7 of 8 are used, bit 7 is rejected by `eye_cfg_check`).
  The pressed pad of V+ / V- is one 6 px rounded rectangle, so its inner corners are rounder than the card's. Nothing here ran on the scope.
