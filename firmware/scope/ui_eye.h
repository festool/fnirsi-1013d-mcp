//----------------------------------------------------------------------------------------------------------------------------------
// ui_eye.h - the CAN FD eye's touch controls as data (branch canfd-ui, docs/plans/canfd-eye-design.md section 6): what
// starting, pausing, resetting and leaving the view does to the other views, the button row on the eye screen, the
// setup page's rows, their values, their - / + steps and taps. Pure C, no globals, host-buildable (host_tests/test_ui.c
// for geometry, texts and steps; host_tests/test_session.c for the touch and host paths meeting in one configuration).
//
// One configuration, two writers: a touch step builds an EYE_SET_CFG request (fields + mask) and hands it to
// pc_eye_cfg_apply (pc_cmds.c), the function the host's EYE_SET_CFG runs, so both are checked by eye_cfg_merge and
// written by pc_hal_eye_cfg_set; the last writer wins. Start / pause / reset / exit go through pc_hal_eye_ctrl, the
// function EYE_CTRL runs, whose effects on the other views are ui_eye_ctrl_plan's.
//----------------------------------------------------------------------------------------------------------------------------------

#ifndef UI_EYE_H
#define UI_EYE_H

#include "types.h"
#include "eye_core.h"
#include "ui_settings.h"

//----------------------------------------------------------------------------------------------------------------------------------
//What an EYE_CTRL action does (the host's and the touch's): the new state and what the glue does first. Start from off
//shows the view as a main-menu mode row would: the Frequency response view closes (its settings come back), the
//spectrum ends, roll goes off at time base 20; X-Y and the phosphor switch are kept (they come back on Exit). Start from
//paused resumes; from running or done it changes nothing (done: Reset first). Pause only from running. Reset clears map
//and counters in every state and keeps the state. Exit: off (the data stays readable).
typedef struct
{
  uint8 close_bode;           //the Frequency response view closes
  uint8 spectrum_off;         //the spectrum view ends
  uint8 roll_off;             //roll off (time base 20)
  uint8 clear;                //map and counters cleared
} ui_eye_plan;

uint8 ui_eye_ctrl_plan(uint8 action, uint8 state, int spectrum_on, int bode_on, int roll_on, ui_eye_plan *p);

//----------------------------------------------------------------------------------------------------------------------------------
//The eye screen's button row: five 84 x 44 buttons at the bottom right of the plot, 6 px apart, ending 4 px left of the
//right bar's edge of the trace area (x 726); the eye's numbers line moves above them (y UI_EYE_BTN_Y - 20)
#define UI_EYE_B_RUN          0     //"Pause" while running, "Resume" while paused, "Done" (grey, inert) after a test length
#define UI_EYE_B_RESET        1
#define UI_EYE_B_QUALITY      2     //fw 0.4.13: the signal quality overlay on / off (no EYE_CTRL action, the view's own state)
#define UI_EYE_B_SETUP        3
#define UI_EYE_B_EXIT         4
#define UI_EYE_BUTTONS        5

#define UI_EYE_BTN_W          84
#define UI_EYE_BTN_H          44
#define UI_EYE_BTN_GAP        6
#define UI_EYE_BTN_RIGHT      726
#define UI_EYE_BTN_Y          432
#define UI_EYE_BTN_X(i)       (UI_EYE_BTN_RIGHT - UI_EYE_BUTTONS * UI_EYE_BTN_W - (UI_EYE_BUTTONS - 1) * UI_EYE_BTN_GAP + \
                               (i) * (UI_EYE_BTN_W + UI_EYE_BTN_GAP))
#define UI_EYE_NUMBERS_Y      (UI_EYE_BTN_Y - 20)

int         ui_eye_btn_at(uint32 x, uint32 y);              //the button under a touch, -1 (hit area = the drawn box)
const char *ui_eye_btn_label(int button, uint8 state);
//The action a tap does (EYE_A_*), or EYE_A_STATUS for none (Done, or a button in the off state)
uint8       ui_eye_btn_action(int button, uint8 state);

//----------------------------------------------------------------------------------------------------------------------------------
//The setup page: a full-screen page in the Settings screen's look (ui_settings.h: header with Back, 382 x 48 rows in two
//columns, - / + buttons 80 x 44 inside the step rows), its rows, the Defaults button, a note line for a refused step
#define UI_EYE_R_NOMINAL      0     //step: 125k, 250k, 500k, 1M
#define UI_EYE_R_DATA         1     //step: off (classic CAN), 1M, 2M, 4M, 5M, 8M (not below the nominal rate)
#define UI_EYE_R_PHASE        2     //tap: nominal / data (grey without a data phase)
#define UI_EYE_R_PROBE        3     //tap: CH1 - CH2, CH1 (CANH), CH2 (CANL); the levels follow the probe's defaults
#define UI_EYE_R_CLOCK        4     //tap: recovered / fixed
#define UI_EYE_R_THRESHOLD    5     //step: 50 mV, inside the display range
#define UI_EYE_R_SP           6     //step: 2.5 % of the UI (the phase shown), 10 .. 95 %
#define UI_EYE_R_MASK         7     //tap: off, rectangle, hexagon
#define UI_EYE_R_MARGIN       8     //step: 10 %, -50 .. +100 % (grey with the mask off)
#define UI_EYE_R_DISPLAY      9     //canfd-render, tap: Graded heat, Graded green, Graded teal, Classic (EYE_M_PERSIST)
#define UI_EYE_R_GUIDES       10    //canfd-render, tap: Graded decision guides On / Off (EYE_DISP_NOGUIDES, EYE_M_PERSIST)
#define UI_EYE_R_TRACE        11    //canfd-render, tap: Graded Dots / Glow (measured samples, glow 3 x 3) / Lines (drawn)
#define UI_EYE_R_AUTO         12    //canfd-render, tap: Auto setup On / Off at a start (EYE_FLAG_AUTO_OFF, EYE_M_PERSIST);
                                    //the right column under the info and note lines, level with the Defaults button
#define UI_EYE_ROWS           13

#define UI_EYE_DEFAULTS       UI_EYE_ROWS            //targets that are not rows (Back is UI_SET_BACK's rectangle)
#define UI_EYE_BACK           (UI_EYE_ROWS + 1)
#define UI_EYE_STUDY          (UI_EYE_ROWS + 2)      //fw 0.4.18: the Study button (the physical-layer pages, eye_study.h)

#define UI_EYE_K_STEP         0
#define UI_EYE_K_TAP          1

#define UI_EYE_GROUPS         2
#define UI_EYE_DEF_X          12
#define UI_EYE_DEF_Y          430
#define UI_EYE_DEF_W          240
#define UI_EYE_DEF_H          44
#define UI_EYE_STUDY_X        264    //fw 0.4.18: right of the Defaults button, in the gap before the Auto setup row (x 406)
#define UI_EYE_STUDY_Y        430
#define UI_EYE_STUDY_W        130
#define UI_EYE_STUDY_H        44
#define UI_EYE_NOTE_X         12
#define UI_EYE_NOTE_Y         410    //a refused step's reason (amber, 16 px), one line across the page
#define UI_EYE_NOTE_H         20     //its cleared band (stock): reaches y 430, 4 px into the Auto setup row (y 426): a known stock overlap
#define UI_EYE_NOTE_H_SKIN    16     //Neumorphic: the band the 16 px text needs, ends at y 426: no overlap
#define UI_EYE_INFO_Y         393    //right column under its rows: what a change clears (13 px, one line)
#define UI_EYE_INFO_DY        16
#define UI_EYE_INFO_LINES     1

typedef struct
{
  const char *label;
  uint8       kind;
  uint16      x, y;
} ui_eye_row;

typedef struct
{
  const char *title;
  uint16      x, y;
} ui_eye_group;

extern const ui_eye_row   ui_eye_rows[UI_EYE_ROWS];
extern const ui_eye_group ui_eye_groups[UI_EYE_GROUPS];
extern const char *const  ui_eye_title;                       //"CAN FD eye setup" (24 px, no subtitle)
extern const char *const  ui_eye_info[UI_EYE_INFO_LINES];
extern const char *const  ui_eye_defaults_label;              //"Eye defaults"
extern const char *const  ui_eye_study_label;                 //"Study"

//The - button's x of a step row (the + button follows after the gap; both at the row's y + 2), as ui_set_minus_x
uint32 ui_eye_minus_x(int row);

//The target under a touch: a row, UI_EYE_DEFAULTS, UI_EYE_BACK or -1; *part as ui_set_hit (UI_SET_P_*): a step row
//answers only on its - and + buttons
int ui_eye_hit(uint32 x, uint32 y, int *part);

//Tones as the Settings screen's (UI_SET_T_*): the value text of a row into buf (>= 24 bytes); UI_SET_T_NA = grey, inert
int ui_eye_value(int row, const eye_cfg *c, char *buf);

//A - / + (dir -1 / +1) or a tap (dir +1) on a row: the EYE_SET_CFG request that does it (*req a copy of cur with the
//changed fields, *mask the EYE_M_* bits). Returns 0 when there is nothing to do (an end of a ladder, an inert row).
//Coupled fields go with it: a rate change that leaves no data phase shows the nominal phase (PHASE masked); a probe
//change takes that probe's default levels, display range and mask centre / height (LEVELS, RANGE, MASK masked).
int ui_eye_step(const eye_cfg *cur, int row, int dir, eye_cfg *req, uint32_t *mask);

//The Defaults button: every field to the defaults of the current probe mode, the rates in force kept and the settings that
//depend on them at their preset (EYE_M_DEFAULTS, as the host's defaults=true)
void ui_eye_defaults_req(const eye_cfg *cur, eye_cfg *req, uint32_t *mask);

//Its confirmation (the Settings screen's dialog, ui_confirm): the setup is lost and the eye cleared
extern const ui_dlg_text ui_eye_dlg_defaults;

//canfd-render rate presets (eye_core.h eye_preset_*): a rate row's step is first shown as a dialog of what the new rates bring.
//ui_eye_preset_dialog fills *d from a step's request (ui_eye_step's *req / *mask) and returns 1 when the step changes any
//setting that depends on the rates (the result of eye_cfg_merge compared with cur), else 0 (apply it without asking).
//The dialog's lines: the rates and sample points / tolerance, the mask, and what stays because it was set by hand.
typedef struct
{
  char        title[32];
  char        line[3][80];
  ui_dlg_text text;               //title / lines point into this struct; cancel "Cancel", action "Apply"
} ui_eye_pre;

int ui_eye_preset_dialog(const eye_cfg *cur, const eye_cfg *req, uint32_t mask, ui_eye_pre *d);

//The settings of the rows that differ from the preset of the rates in force, as a text for the legend: "SP data, tolerance"
//(into buf >= 80 bytes; "" when none). EYE_PRE_* of them is eye_preset_hand's.
char *ui_eye_hand_names(char *p, uint8 hand);

//Why a step was refused (eye_cfg_merge's offset of the first bad field), one line for the note
const char *ui_eye_refusal(int bad);

//Rates as the rows show them: "500 kb/s", "2 Mb/s", "83.333 kb/s", "Off (CAN)" for a data rate of 0
char *ui_eye_fmt_bps(char *p, uint32 bps);

//canfd-render auto setup: the eye screen's one line about it (CFG byte 63, EYE_AUTO_*; why = the engine's rate_why,
//EYE_RATE_WHY_*, for the data rate's failure) into buf (>= 96 bytes, the text stays within 88 characters).
//Returns UI_EYE_AT_NONE (nothing to show), UI_EYE_AT_INFO (grey: what was set, measuring) or UI_EYE_AT_WARN (amber:
//no signal, the mask does not fit the levels, the data rate could not be read)
#define UI_EYE_AT_NONE        0
#define UI_EYE_AT_INFO        1
#define UI_EYE_AT_WARN        2
#define UI_EYE_AT_MAX         88     //the line's room: 728 px of 8 px glyphs
int ui_eye_auto_text(const eye_cfg *c, uint8 why, char *buf);

//The CTRL page's analysis slot while the eye shows: "Eye" / "setup" with the shown phase's rate ("500k", "2M")
char *ui_eye_ctrl_value(char *p, const eye_cfg *c);

//canfd-render: what the slot shows, as a number: the shown phase's rate (the right bar is redrawn when it changes; before,
//only a view change redrew it, so a host's rate change left "2M" standing)
uint32 ui_eye_ctrl_key(const eye_cfg *c);

//canfd-render: the decision-criteria guides drawn under the eye (docs/plans/canfd-eye-render.md): the configured
//levels (dominant / recessive side of the band, threshold), the mask's vertical extent with its margin, the sample point
//of the phase shown. The label into buf (>= 32 bytes): "Dom 0.90V", "Th 0.70V", "Rec 0.50V", "Mask 0.50-0.90V ISO" (fw 0.4.16: the mode
//after the extent: ISO, hand, REL, REL hand), "SP 75%"; *v the level in mV (SP: per mille of the UI; MASK: the low end, *v2 the high end). Single-ended CH2 (CANL)
//is dominant low: Dom is then the band's low side. Configured values, not a standard's.
#define UI_EYE_G_DOM          0
#define UI_EYE_G_TH           1
#define UI_EYE_G_REC          2
#define UI_EYE_G_MASK         3
#define UI_EYE_G_SP           4
#define UI_EYE_GUIDES         5
int ui_eye_guide(int which, const eye_cfg *c, int32 *v, int32 *v2, char *buf);

//fw 0.4.16: the vertical voltage scale of the plot (Graded render; the probe's own volts: differential, CH1 or CH2). Ticks at multiples
//of a step chosen from 100 / 200 / 500 mV, 1 / 2 / 5 / 10 / 20 V as the first one that gives at most 10 divisions over the display
//range; *first the lowest tick inside the range, *step the spacing; the return value is the tick count. ui_eye_vtick_label: "0", "0.5V",
//"1V", "-0.5V" (buf >= 12 bytes). ui_eye_scale_text: "diff 0.5 V/div" (the spacing of the ticks, not the vertical scale of the CH1 / CH2
//channels; buf >= 24 bytes). The labels are drawn at the plot's left edge above their tick, left out where they would meet the text lines.
#define UI_EYE_VT_MAX         24
int   ui_eye_vticks(const eye_cfg *c, int32 *first_mv, int32 *step_mv);
char *ui_eye_vtick_label(char *buf, int32 mv);
void  ui_eye_scale_text(const eye_cfg *c, char *buf);

//The right margin's label stack (text tops, 14 px lines): Dom / Th / Rec each just above its line (below it at the
//top), closer ones pushed down in screen order; the mask label (mask on) one line under the lowest, or one line
//above the highest when that would reach y_bot (the SP / UI labels' top). Inputs the lines' y; out[3] the mask's.
#define UI_EYE_LABEL_H        14
void ui_eye_label_ys(const uint32 line_y[3], int mask, uint32 y_top, uint32 y_bot, uint32 out[4]);

//----------------------------------------------------------------------------------------------------------------------------------
//fw 0.4.13, signal quality (docs/plans/canfd-eye-render.md section 18): the badge and the detail overlay as data. The texts keep
//within UI_EYE_Q_MAX characters and the overlay's width in font_2 (checked by host_tests/test_ui.c); eye_view.c only draws them.
//The badge sits in the top right corner on the third text line (clear of the note, the warning and the legend), right aligned;
//the overlay is a panel over the plot above the numbers line, clear of the button row. Tones are grades: EYE_Q_GOOD green,
//EYE_Q_WARN amber, EYE_Q_BAD red, EYE_Q_NONE grey.
#define UI_EYE_Q_MAX          88
#define UI_EYE_Q_BADGE_RIGHT  727     //the badge's right edge
#define UI_EYE_Q_BADGE_Y      83      //its top (the text 2 px lower); 18 px high
#define UI_EYE_Q_BADGE_H      18
#define UI_EYE_Q_X            300     //the overlay panel
#define UI_EYE_Q_Y            104
#define UI_EYE_Q_W            427
#define UI_EYE_Q_H            278     //ends at y 381, above the sample point labels (y 390) and the numbers line
#define UI_EYE_Q_LINE         16
#define UI_EYE_Q_TITLE_H      (UI_EYE_Q_LINE + 3)           //the title line and the gap to the first metric (fw 0.4.17: 3, was 4)
#define UI_EYE_Q_ROW_H        (2 * UI_EYE_Q_LINE - 2)       //a metric: the value line and its criteria line (fw 0.4.17: 30, was 32)
#define UI_EYE_Q_TAIL_LINES   8                             //levels, dominant range, waveforms, ACK edges, recessive bit width (fw 0.4.17), Rec>Dom, Dom>Rec, note
#define UI_EYE_Q_VAL_X       92       //a metric line: the value starts here (from the panel's left edge), the bar after it, then the grade word
#define UI_EYE_Q_BAR_X       222
#define UI_EYE_Q_BAR_W       140
#define UI_EYE_Q_WORD_X      370
#define UI_EYE_Q_VAL_W       (UI_EYE_Q_BAR_X - UI_EYE_Q_VAL_X - 6)     //the room for a value

//The badge text into buf (>= 96 bytes): "GOOD - Margin +35%", "Prov. WARN - Width 0.62 UI", "Quality --"; returns the tone (the grade).
//fw 0.4.14: with the validity gate shut (eye_quality.gate) "COLLECTING 4/10", "COLLECTING - Auto setup", "COLLECTING - re-measured",
//"N/A - rate mismatch", "N/A - no data phase", "N/A - clipped", always the neutral tone (EYE_Q_NONE)
int ui_eye_q_badge(const eye_quality *q, char *buf);

//One metric of the overlay: name, value, the criteria in force, the bar (fill and the two limits as per mille of its length), the
//tone (the metric's grade), 1 when it decides the grade
typedef struct
{
  char   name[16];
  char   value[40];
  char   crit[64];
  uint8  tone;
  uint8  deciding;
  int16  fill_pm, warn_pm, good_pm;      //fill_pm < 0: nothing to show
} ui_eye_qrow;

void ui_eye_q_row(int metric, const eye_quality *q, ui_eye_qrow *o);

//The overlay's other lines (buf >= 96 bytes), each returns a tone (EYE_Q_* for a grade colour, EYE_Q_NONE for grey)
int ui_eye_q_title(const eye_quality *q, char *buf);      //"Signal quality" and "provisional: 37 of 100 waveforms"
int ui_eye_q_levels(const eye_quality *q, char *buf);     //"Levels  Dom 2.37 V  Rec 0.06 V  swing 2.31 V"
int ui_eye_q_range(const eye_quality *q, char *buf);      //the dominant level against 1.5 .. 3.0 V (a label, never a grade): WARN outside
int ui_eye_q_count(const eye_quality *q, char *buf);      //"Waveforms 292, mask failed 0 (0.0 %)"
int ui_eye_q_excluded(const eye_quality *q, char *buf);   //fw 0.4.14: "ACK edges left out: 12 edges, 3 hits (not graded)", or the filter off (WARN)
int ui_eye_q_recw(const eye_quality *q, char *buf, char *mark);   //fw 0.4.17: the ISO 11898-2 recessive bit width, INFORMATION ONLY: "Rec width 489 ns (info)  ISO 435-530 ns  n=985  " + mark
int ui_eye_q_refl(const eye_refl *r, int k, char *buf);   //k 0 Rec > Dom, 1 Dom > Rec: WARN with a reflection step, GOOD clean, NONE none yet
int ui_eye_q_refl_note(const eye_refl *r, char *buf);     //"est. reflection distance ~6.0 m (5 ns/m, round trip), not the bus length"; NONE when none

//fw 0.4.19, overlay page 2 "Install check" (information only, never graded; plan section 24). The Quality button cycles off -> page 1 -> page 2 -> off;
//the page number "1/2" / "2/2" is drawn right aligned in the panel's title line (UI_EYE_Q_TAG_W is kept free there). Lines as page 1: buf >= 96 bytes,
//UI_EYE_Q_MAX characters, the panel's width in font_2 (host_tests/test_ui.c); a tone for the colour, a mark drawn after the text.
#define UI_EYE_Q_TAG_W        30
#define UI_EYE_Q2_LINES       13                            //title, Dom, Rec, common mode, ISO, accuracy, Rec width, events, worst capture, hints head, 4 hints (fw 0.4.19)
void ui_eye_q_page_tag(int page, char *buf);                //"1/2", "2/2"
int  ui_eye_q2_title(const eye_quality *q, char *buf);
int  ui_eye_q2_line(const eye_quality *q, int state, char *buf, char *mark);   //state 1 dominant, 0 recessive: "Dom  H 3.962 V (3.91-4.02)  L 1.612 V (1.56-1.67)  " + "in range" / "OUT H"
int  ui_eye_q2_cm(const eye_quality *q, char *buf);         //"Common mode  Dom 2.787 V  Rec 2.745 V  spread 90 / 80 mV"
int  ui_eye_q2_iso(char *buf);                              //the ISO 11898-2:2016 ranges
int  ui_eye_q2_accuracy(char *buf);                         //the absolute accuracy limit
int  ui_eye_q2_recw(const eye_quality *q, char *buf);       //"Rec width: n=985, single bits not reached: 0"
int  ui_eye_q2_events(const eye_quality *q, int k, char *buf);   //k 0 "Events 3, first t=12.3 s, last t=95.1 s", k 1 the kept worst capture ("" without one)
int  ui_eye_q2_hint_head(const eye_quality *q, char *buf);
int  ui_eye_q2_hints(const eye_quality *q, const eye_refl *r, char lines[EYE_HINT_MAX][96]);   //the hints with their source tags; returns how many

//The overlay panel's rectangle, for the touch (a tap inside it closes it)
int ui_eye_q_inside(uint32 x, uint32 y);

#endif
