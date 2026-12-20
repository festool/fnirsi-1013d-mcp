//----------------------------------------------------------------------------------------------------------------------------------
// eye_study.c - the Study pages of the CAN FD eye (fw 0.4.18; eye_study.h). The text is data; the functions are the page
// geometry, the Prev / Next rule and the touch targets, all host-tested (host_tests/test_study.c).
//
// Rules the text follows (checked by the host test): ASCII only; one line per statement, tagged at its right edge; the line plus its
// tag inside the panel; a page fits the body area; plain TEXT lines carry no number. The facts are the ones of the reference of
// 2026-12-20 (sections A, D, F, G) and the instrument's own documentation (docs/plans/canfd-eye-render.md); G overrides the earlier
// sections where they differ. No number is added that is in neither.
//----------------------------------------------------------------------------------------------------------------------------------

#include "eye_study.h"
#include "ui_settings.h"

#define T16   "[2016]"
#define T99   "[1999]"
#define T2N   "[2nd]"
#define TVE   "[vendor]"
#define TME   "[meas]"
#define TFW   "[fw]"
#define TUN   "[?]"

#define H(t)     { ES_K_HEAD, t, 0 }
#define S(t, g)  { ES_K_SPEC, t, g }
#define G        { ES_K_GAP, "", 0 }

const char *const eye_study_tags[EYE_STUDY_TAGS] = { T16, T99, T2N, TVE, TME, TFW, TUN };

const char *const eye_study_legend[2] =
{
  "[2016] ISO 11898-2:2016 text   [1999] ISO/CD 1999 draft, superseded   [2nd] secondary source (data sheets, notes)",
  "[vendor] instrument-vendor practice   [meas] measured on this bench   [fw] this firmware   [?] unverified",
};

//----------------------------------------------------------------------------------------------------------------------------------
//1  Dominant, recessive and VDiff

static const eye_study_line pg_levels[] =
{
  H("Logic states and the differential voltage"),
  S("VDiff = VCAN_H - VCAN_L, the voltage between the two wires", T16),
  S("Dominant = logic 0: the transmitter drives a differential voltage", T16),
  S("Recessive = logic 1: the transmitter drives no differential voltage", T16),
  S("Dominant and recessive sent together: the bus value is dominant", T2N),
  G,
  H("Receiver decision (Table 8, bias active, common mode -12 .. +12 V)"),
  S("VDiff >= 0.9 V is read as dominant (range +0.9 .. +8.0 V)", T16),
  S("VDiff <= 0.5 V is read as recessive (range -3.0 .. +0.5 V)", T16),
  S("0.5 .. 0.9 V is in neither range: the uncertain band", T16),
  S("TI, NXP and Infineon data sheets give the same 0.5 / 0.9 V", T2N),
  G,
  H("Transmitter, nominal (Tables 2 and 5)"),
  S("Dominant VDiff 1.5 / 2.0 / 3.0 V (min / nom / max), load 50 .. 65 ohm", T16),
  S("Recessive VDiff -0.5 / 0 / +0.05 V as printed; CANH, CANL 2.5 V nom", T16),
  G,
  H("On the eye screen"),
  S("Mask keep-out 0.50 - 0.90 V = the receiver's uncertain band", TFW),
};

//2  Transmitter output levels and loads

static const eye_study_line pg_tx[] =
{
  H("Dominant output of one node (Table 2)"),
  S("CANH 2.75 / 3.5 / 4.5 V, CANL 0.5 / 1.5 / 2.25 V (min / nom / max), 50 .. 65 ohm", T16),
  S("VDiff on a normal bus load: 1.5 / 2.0 / 3.0 V (50 .. 65 ohm)", T16),
  S("During arbitration (RL 2240 ohm): VDiff 1.5 V min, 5.0 V max", T16),
  S("2240 ohm emulates up to 32 nodes sending dominant at once", T16),
  S("So VDiff above 3.0 V is not by itself a violation under a light load", T16),
  S("Optional extended load 45 .. 70 ohm: VDiff 1.4 / 2.0 / 3.3 V", T16),
  S("Data sheet maxima differ: 3.0 V (TI, NXP), 2.5 V (Infineon)", T2N),
  G,
  H("Recessive output and symmetry (Tables 5 and 3)"),
  S("CANH, CANL 2.0 / 2.5 / 3.0 V each; VDiff -0.5 / 0 / +0.05 V as printed", T16),
  S("Driver symmetry (VCAN_H + VCAN_L) / VCC = 0.9 .. 1.1", T16),
  G,
  H("This bench"),
  S("Dominant VDiff 2.38 V with both terminations, 2.97 V with one removed", TME),
  S("Table 2 has no row for one termination removed", T16),
  S("The overlay's 1.5 .. 3.0 V dominant text is a label only, never graded", TFW),
};

//3  Receiver thresholds and bus bias

static const eye_study_line pg_rx[] =
{
  H("Static receiver input, bias active (Table 8)"),
  S("Recessive VDiff -3.0 .. +0.5 V, dominant VDiff +0.9 .. +8.0 V", T16),
  S("Condition: -12 V <= VCAN_L, VCAN_H <= +12 V (the common mode range)", T16),
  S("0.5 .. 0.9 V is in neither range: no state is assigned there", T16),
  S("+8.0 V can occur with several dominant nodes and a ground shift", T16),
  S("A negative VDiff can occur with common mode chokes or open stubs", T16),
  G,
  H("Bias inactive, low-power mode (Tables 6 and 9)"),
  S("Receiver: recessive -3.0 .. +0.4 V, dominant +1.15 .. +8.0 V", T16),
  S("Output: CANH, CANL -0.1 .. +0.1 V, VDiff -0.2 .. +0.2 V", T16),
  S("Normal biasing: bias active in normal mode, inactive in low-power mode", T16),
  G,
  H("Margins"),
  S("Draft: the thresholds give 0.3 V (dominant) and 0.5 V (recessive) noise immunity", T99),
  S("Receiver hysteresis differs by vendor in the data sheets: no common value", T2N),
  G,
  H("On the eye screen"),
  S("Mask: the 0.50 - 0.90 V band at the sample point; a sample inside is a hit", TFW),
};

//4  Bit timing for the CAN FD data phase

static const eye_study_line pg_timing[] =
{
  H("Rates and phases"),
  S("ISO 11898-2:2016 tables cover up to 1, 2 and 5 Mbit/s (Figure 5 key, Tables 13, 14)", T16),
  S("8 Mbit/s is not defined in ISO 11898-2:2016 (no table, no value)", T16),
  S("The nominal (arbitration) rate is limited to 1 Mbit/s", T2N),
  S("The data rate runs from BRS to the CRC delimiter; the ACK slot is at the nominal rate", T2N),
  S("The nominal sample point is typically near 75 %", T2N),
  S("Data-phase sample point: no single value in the sources read", TUN),
  G,
  H("Transmitted recessive bit width tBit(Bus), Figure 5"),
  S("Measured on VDiff: falling edge through 500 mV to rising edge through 900 mV", T16),
  S("Above 1 up to 2 Mbit/s (Table 13): tBit(Bus) 435 .. 530 ns, TXD bit 500 ns", T16),
  S("Above 2 up to 5 Mbit/s (Table 14): tBit(Bus) 155 .. 210 ns, TXD bit 200 ns", T16),
  S("Received tBit(RXD) 400 .. 550 ns (2M), 120 .. 220 ns (5M)", T16),
  S("Rx symmetry dtRec = tBit(RXD) - tBit(Bus): -65 .. +40 ns (2M), -45 .. +15 ns (5M)", T16),
  S("tBit limits are not defined up to 1 Mbit/s; loop delay TXD to RXD 255 ns max", T16),
  S("The limits are for RL 60 ohm, C2 100 pF and TXD edges under 10 ns", T16),
  S("On a real bus the measured width is a reference value only", TFW),
};

//5  Cable, termination, stub and length

static const eye_study_line pg_cable[] =
{
  H("Not in ISO 11898-2:2016"),
  S("Scope: the physical media dependent sublayer is not covered; no cable values", T16),
  G,
  H("ISO/CD 11898-2, September 1999 draft: superseded values"),
  S("Cable impedance 95 / 120 / 140 ohm (min / nom / max)", T99),
  S("Specific line delay 5 ns/m (nominal)", T99),
  S("Termination resistor 100 / 120 / 130 ohm", T99),
  S("Bus length max 40 m, stub max 0.3 m (1 Mbit/s), node spacing 0.1 .. 40 m", T99),
  G,
  H("Practice"),
  S("120 ohm at each end of the bus; the two in parallel give about 60 ohm", T2N),
  S("Without termination reflections stack in steps; a step is about 10 ns for a 1 m cable (round trip)", T2N),
  S("Velocity factor 0.66 c would give 5.05 ns/m: our assumption, in no document", TUN),
  S("FD data-phase stub or length limits per rate: none found", TUN),
  G,
  H("This bench and the estimate"),
  S("Dominant VDiff 2.38 V with both terminations, 2.97 V with one removed", TME),
  S("Reflection estimate = step width / 10 ns per metre (round trip), not the bus length", TFW),
};

//6  The eye diagram and its mask

static const eye_study_line pg_eye[] =
{
  H("What the picture is"),
  S("Bits are folded onto one bit time (UI); the clock is recovered or fixed (Setup > Clock)", TFW),
  S("Differential probe (CH1 - CH2): dominant is the upper level, recessive is near 0 V", T16),
  G,
  H("Is the mask standardised?"),
  S("The ISO 11898-2:2016 text has no eye mask and no sample point (searched)", T16),
  S("Keysight: ISO 11898-2 gives no CAN FD mask shape or boundaries (iCC 2020)", TVE),
  S("Keysight masks: a 6-point polygon, top and bottom at the receive limits 0.5 / 0.9 V", TVE),
  S("So the mask is instrument practice, not a standard template", TVE),
  S("'ISO' in a mask label names the source of 0.5 / 0.9 V, not a compliance claim", TFW),
  S("Mask width +-0.15 UI, corner 0.05 UI, at the sample point: our choice, no source", TUN),
  G,
  H("Mask modes (Setup > Mask row)"),
  S("ISO Fixed (default): fixed window 0.50 - 0.90 V, nothing moves it; PASS / FAIL", TFW),
  S("Auto-Track (REL): the window follows the measured threshold, default 0.40 - 1.00 V", TFW),
  S("Auto-Track shows REF PASS / REF FAIL and a neutral badge, no grade colours", TFW),
  S("Margin: how far the mask can grow before a sample touches it (0 % = on the edge)", TFW),
};

//7  The quality overlay: graded metrics

static const eye_study_line pg_graded[] =
{
  H("Four graded metrics (Quality button); the badge shows the worst"),
  S("Mask margin: smallest mask scale with every sample inside; good >= +20 %, warn >= 0 %", TFW),
  S("Eye width: open part of the UI at the sample point; good >= 0.80 UI, warn >= 0.60 UI", TFW),
  S("The good limit of the eye width is 0.75 UI at 8 Mbit/s and above", TFW),
  S("Eye height: share of the swing; good >= 70 %, warn >= 50 %", TFW),
  S("TIE pk-pk: spread of edge times against the fitted clock, % of UI; good <= 20 %, warn <= 35 %", TFW),
  G,
  H("How the grade is made"),
  S("Grade = worst of the four; the deciding metric is marked with >", TFW),
  S("Provisional below 100 tested waveforms; COLLECTING below 10", TFW),
  S("N/A when the rate does not fit, there is no data phase or the samples are clipped", TFW),
  S("A limit changed by hand shows (hand); hysteresis keeps the badge from flickering", TFW),
  G,
  H("Status of the limits"),
  S("Recommended values just below buses known to work, not from a standard", TUN),
  S("Height and the levels need Auto setup (or a correct display range)", TFW),
  S("In Auto-Track the overlay is a reference: REF, no grade words", TFW),
};

//8  The quality overlay: information only

static const eye_study_line pg_info[] =
{
  H("Never in the grade, the margin or the verdict"),
  S("Dominant 1.5 .. 3.0 V: a label only (Table 2's normal-load output)", TFW),
  S("ACK edges left out: the ACK start edge is off the data grid; filtered, counted, not graded", TFW),
  S("Reflection: a step after an isolated edge; light blue = a step, grey = clean", TFW),
  S("Distance = step width / 10 ns per metre; not the bus length; shown up to 2 Mbit/s only", TFW),
  S("Rec width: tBit(Bus) of Figure 5, marked (info); OK / OUT compares Table 13 / 14", TFW),
  S("Its limits belong to the transceiver test circuit; on a bus it is a reference", TFW),
  S("Left out of the grade by design: bit rate deviation, overshoot, rise time, bathtub, BER", TFW),
  G,
  H("Other lines of the overlay"),
  S("Dom / Rec / swing: the bus levels of Auto setup and the level watch", TFW),
  S("Waveforms N, mask failed M: how many folded waveforms touched the mask", TFW),
};

//9  Sources

static const eye_study_line pg_sources[] =
{
  H("Read in the primary text"),
  S("ISO 11898-2:2016(E), 2nd ed. 2016-12-15: Tables 2, 3, 5, 6, 8, 9, 12-14, Figure 5", T16),
  S("ISO/CD 11898-2, September 1999 draft (superseded): Tables 4, 9, 10, 11", T99),
  G,
  H("Secondary: summaries of other documents, not the standard"),
  S("Data sheets: TI TCAN1044A-Q1 and TCAN1042-Q1, NXP TJA1044, Infineon TLE9350BXSJ", T2N),
  S("TI notes SLLA270 and SLOA101, Bosch CAN 2.0 (1991), Hartwich (Bosch) iCC 2013", T2N),
  S("Hancock (Keysight) iCC 2020 and Keysight note 5991-0484 (classic CAN masks)", TVE),
  G,
  H("Not read"),
  S("ISO 11898-2:2024, ISO 11898-1, CiA 601-x, Keysight CAN FD note 5992-0437", TUN),
  G,
  H("This text"),
  S("Compiled 2026-12-20 for firmware 0.4.18; where the sources differ, ISO 11898-2:2016 leads", TFW),
};

#define PAGE(title, arr)  { title, (uint8)(sizeof(arr) / sizeof((arr)[0])), arr }

const eye_study_page eye_study_pages[EYE_STUDY_PAGES] =
{
  PAGE("Dominant, recessive and the differential voltage", pg_levels),
  PAGE("Transmitter output levels and loads",              pg_tx),
  PAGE("Receiver thresholds and bus bias",                 pg_rx),
  PAGE("Bit timing in the CAN FD data phase",              pg_timing),
  PAGE("Cable, termination, stub and length",              pg_cable),
  PAGE("The eye diagram and its mask",                     pg_eye),
  PAGE("Quality overlay: graded metrics",                  pg_graded),
  PAGE("Quality overlay: information only",                pg_info),
  PAGE("Sources and what was not read",                    pg_sources),
};

//----------------------------------------------------------------------------------------------------------------------------------

int eye_study_line_h(int kind)
{
  return (kind == ES_K_HEAD) ? ES_H_HEAD : (kind == ES_K_GAP) ? ES_H_GAP : ES_H_LINE;
}

int eye_study_line_y(const eye_study_page *p, int i)
{
  int y = ES_BODY_Y, k;

  for(k = 0; k < i; k++)
    y += eye_study_line_h(p->line[k].kind);

  return y;
}

int eye_study_page_bottom(const eye_study_page *p)
{
  return eye_study_line_y(p, p->n);
}

//Clamped, not wrapped: Prev on the first page and Next on the last stay where they are (their buttons are drawn grey)
int eye_study_nav(int page, int dir)
{
  page += (dir < 0) ? -1 : (dir > 0) ? 1 : 0;

  if(page < 0)
    page = 0;

  if(page > EYE_STUDY_PAGES - 1)
    page = EYE_STUDY_PAGES - 1;

  return page;
}

static int inside(uint32 x, uint32 y, uint32 x0, uint32 y0, uint32 w, uint32 h)
{
  return (x >= x0) && (x < x0 + w) && (y >= y0) && (y < y0 + h);
}

int eye_study_hit(uint32 x, uint32 y)
{
  int b;

  if(inside(x, y, UI_SET_BACK_X, UI_SET_BACK_Y, UI_SET_BACK_W, UI_SET_BACK_H))     //ui_page_back_hit's rectangle
    return ES_B_BACK;

  for(b = 0; b < ES_BUTTONS; b++)
    if(inside(x, y, ES_BTN_X(b), ES_BTN_Y, ES_BTN_W, ES_BTN_H))
      return b;

  return -1;
}

const char *eye_study_btn_label(int b)
{
  return (b == ES_B_PREV) ? "Prev" : (b == ES_B_NEXT) ? "Next" : "Close";
}

int eye_study_btn_live(int b, int page)
{
  if(b == ES_B_PREV)
    return page > 0;

  if(b == ES_B_NEXT)
    return page < EYE_STUDY_PAGES - 1;

  return 1;
}

char *eye_study_header(char *buf, int page)
{
  const char *t = eye_study_pages[page].title;
  char       *p = buf;

  *p++ = (char)('1' + page);
  *p++ = '/';
  *p++ = (char)('0' + EYE_STUDY_PAGES);
  *p++ = ' ';
  *p++ = ' ';

  while(*t)
    *p++ = *t++;

  *p = 0;
  return buf;
}

uint32 eye_study_tag_colour(const char *tag)
{
  if(!tag)
    return 0x009A9A9A;

  switch(tag[1])
  {
    case '2': return (tag[2] == '0') ? 0x0040D060 : 0x00B0B0B0;     //[2016] green, [2nd] light grey
    case '1': return 0x00FFB000;                                    //[1999] amber
    case 'v': return 0x00FF80C0;                                    //[vendor] pink
    case 'm': return 0x0040E0E0;                                    //[meas] cyan
    case 'f': return 0x0080B0FF;                                    //[fw] light blue
    default:  return 0x00FF6060;                                    //[?] red
  }
}

uint32 eye_study_kind_colour(int kind)
{
  return (kind == ES_K_HEAD) ? 0x00FFE890 : (kind == ES_K_TEXT) ? 0x00C0C0C0 : 0x00FFFFFF;
}
