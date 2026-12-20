//----------------------------------------------------------------------------------------------------------------------------------
// eye_study.h - the CAN FD eye's Study pages (fw 0.4.18): the physical-layer reference of a CAN / CAN FD signal (dominant and
// recessive, levels, thresholds, bit timing, cable, the eye mask, the quality overlay's metrics, the sources) as a paged text
// screen on the scope, so the eye can be read without leaving the instrument. Pure C, no globals, host-buildable
// (host_tests/test_study.c; eye_study_ui.c draws and runs it).
//
// The content is a table of const strings, ASCII only (the panel's fonts have no Hangul; the Korean mirror of the pages is
// docs/custom-features-ko.md). Every statement of fact is a spec line with a source tag at its right edge:
//   [2016]   ISO 11898-2:2016(E), read in the primary text (Tables 2, 3, 5, 6, 8, 9, 12, 13, 14, Figure 5, scope)
//   [1999]   ISO/CD 11898-2 of September 1999, a superseded committee draft (cable, termination, stub, length, noise immunity)
//   [2nd]    a secondary source: transceiver data sheets, application notes, Bosch papers (summaries, not the standard)
//   [vendor] instrument-vendor practice (Keysight)
//   [meas]   measured with this bench
//   [fw]     this firmware's own definition (the eye engine, the quality overlay, the labels)
//   [?]      unverified: no source, or our own choice
// The source of every fact is docs/plans/canfd-eye-render.md section 23 and the reference of 2026-12-20; nothing else is stated.
//----------------------------------------------------------------------------------------------------------------------------------

#ifndef EYE_STUDY_H
#define EYE_STUDY_H

#include "types.h"

#define EYE_STUDY_PAGES       9

//Line kinds
#define ES_K_HEAD             0     //a sub-heading (no tag)
#define ES_K_SPEC             1     //a statement of fact: always one line with a tag
#define ES_K_TEXT             2     //plain words, no number in them, no tag required
#define ES_K_GAP              3     //a small gap before a heading

typedef struct
{
  uint8       kind;
  const char *text;
  const char *tag;                  //"[2016]" .. "[?]" or 0
} eye_study_line;

typedef struct
{
  const char           *title;      //shown in the header after "n/N"
  uint8                 n;
  const eye_study_line *line;
} eye_study_page;

extern const eye_study_page eye_study_pages[EYE_STUDY_PAGES];

#define EYE_STUDY_TAGS        7
extern const char *const eye_study_tags[EYE_STUDY_TAGS];
extern const char *const eye_study_legend[2];                //two 13 px lines under the body, naming every tag

//Geometry (the 800 x 480 panel; the header band is the Settings screen's 52 px with Back at its right)
#define ES_X                  12
#define ES_RIGHT              788    //the right edge of the text and of a tag
#define ES_W                  (ES_RIGHT - ES_X)
#define ES_TAG_GAP            12     //the least gap between a line's text and its tag
#define ES_BODY_Y             58
#define ES_BODY_BOTTOM        400
#define ES_H_HEAD             22
#define ES_H_LINE             20
#define ES_H_GAP              4
#define ES_LEGEND_Y           402
#define ES_LEGEND_DY          14
#define ES_BTN_Y              430
#define ES_BTN_W              150
#define ES_BTN_H              44

//Buttons and targets of a touch
#define ES_B_PREV             0
#define ES_B_NEXT             1
#define ES_B_CLOSE            2
#define ES_B_BACK             3      //the header's Back button, the same as Close
#define ES_BUTTONS            3
#define ES_BTN_X(b)           ((b) == ES_B_PREV ? 12 : (b) == ES_B_NEXT ? 172 : 638)

int         eye_study_line_h(int kind);                                //the height one line takes
int         eye_study_line_y(const eye_study_page *p, int i);          //the y of line i, from ES_BODY_Y
int         eye_study_page_bottom(const eye_study_page *p);            //the y below the last line (must be <= ES_BODY_BOTTOM)
int         eye_study_nav(int page, int dir);                          //dir -1 / +1: the page after a Prev / Next, clamped at both ends
int         eye_study_hit(uint32 x, uint32 y);                         //ES_B_*, or -1 (a touch between targets)
const char *eye_study_btn_label(int b);                                //"Prev" / "Next" / "Close"
int         eye_study_btn_live(int b, int page);                       //0 for Prev on the first page and Next on the last (drawn grey, inert)
char       *eye_study_header(char *buf, int page);                     //"3/9  Receiver thresholds and bus bias" (buf >= 64 bytes)
uint32      eye_study_tag_colour(const char *tag);                     //RGB of a tag (0x00RRGGBB)
uint32      eye_study_kind_colour(int kind);

//On the device (eye_study_ui.c, also drawn by the host renderer host_tests/study_shot.c)
void        eye_study_draw(int page, int pressed);                     //the whole page; pressed = a button drawn pressed, or -1
void        eye_study_run(void);                                       //modal until Close / Back / a host request; the page last shown comes back

#endif
