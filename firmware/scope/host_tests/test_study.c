// test_study.c - the Study pages of the CAN FD eye (fw 0.4.18; eye_study.c): the text as data checked against the panel's fonts and the
// content rules (ASCII only, a tag on every statement of fact, no 2016 tag on a value only the 1999 draft has, the unverified items
// marked), the page layout, the Prev / Next clamp and the touch targets. Linked with the device's font tables. Run natively.

#include <stdio.h>
#include <string.h>

#include "ui_fmt.h"
#include "ui_settings.h"
#include "eye_study.h"
#include "test_util.h"

extern FONTDATA font_2, font_3, font_5;

static int has(const char *s, const char *sub)
{
  return strstr(s, sub) != 0;
}

static int is_tag(const char *t)
{
  int i;

  if(!t)
    return 0;

  for(i = 0; i < EYE_STUDY_TAGS; i++)
    if(!strcmp(t, eye_study_tags[i]))
      return 1;

  return 0;
}

static int ascii_only(const char *s)
{
  for(; *s; s++)
    if(((unsigned char)*s < 0x20) || ((unsigned char)*s > 0x7E))
      return 0;

  return 1;
}

static int has_digit(const char *s)
{
  for(; *s; s++)
    if((*s >= '0') && (*s <= '9'))
      return 1;

  return 0;
}

//The first spec line of any page whose text contains `sub`, or 0
static const eye_study_line *find(const char *sub)
{
  int p, i;

  for(p = 0; p < EYE_STUDY_PAGES; p++)
    for(i = 0; i < eye_study_pages[p].n; i++)
      if(has(eye_study_pages[p].line[i].text, sub))
        return &eye_study_pages[p].line[i];

  return 0;
}

static void test_shape(void)
{
  int p, i, used[EYE_STUDY_TAGS] = { 0 }, k;

  T_EQ(EYE_STUDY_PAGES, 9);
  T_EQ(EYE_STUDY_TAGS, 7);

  for(p = 0; p < EYE_STUDY_PAGES; p++)
  {
    const eye_study_page *pg = &eye_study_pages[p];
    uint32                w;
    int                   heads = 0, specs = 0;

    T_TRUE(pg->title && pg->title[0] && ascii_only(pg->title));
    T_TRUE(pg->n >= 8);
    T_TRUE(pg->line[0].kind == ES_K_HEAD);                       //a page starts with a heading
    T_TRUE(pg->line[pg->n - 1].kind != ES_K_GAP);                //and does not end on a gap

    //The page fits the body area (header band above, legend and buttons below)
    if(eye_study_page_bottom(pg) > ES_BODY_BOTTOM)
      printf("page %d: bottom %d > %d\n", p + 1, eye_study_page_bottom(pg), ES_BODY_BOTTOM);
    T_TRUE(eye_study_page_bottom(pg) <= ES_BODY_BOTTOM);
    T_TRUE(eye_study_line_y(pg, 0) == ES_BODY_Y);
    T_TRUE(ES_BODY_Y >= UI_SET_HDR_H + 4);

    for(i = 0; i < pg->n; i++)
    {
      const eye_study_line *l = &pg->line[i];

      T_TRUE(l->text != 0);
      T_TRUE(ascii_only(l->text));
      T_TRUE(l->kind <= ES_K_GAP);

      switch(l->kind)
      {
        case ES_K_HEAD:
          heads++;
          T_TRUE(l->tag == 0);
          T_TRUE(l->text[0] != 0);
          T_TRUE(ui_text_width(&font_3, l->text) <= ES_W);
          break;

        case ES_K_SPEC:
          specs++;
          //A statement of fact carries one of the source tags, and the line plus the tag fits the panel
          T_TRUE(is_tag(l->tag));
          w = ui_text_width(&font_3, l->text) + ES_TAG_GAP + ui_text_width(&font_3, l->tag);
          if(w > ES_W)
            printf("page %d line %d: %u px > %d: %s\n", p + 1, i, (unsigned)w, ES_W, l->text);
          T_TRUE(w <= ES_W);
          T_TRUE(l->text[0] != ' ');

          for(k = 0; k < EYE_STUDY_TAGS; k++)
            if(!strcmp(l->tag, eye_study_tags[k]))
              used[k] = 1;
          break;

        case ES_K_TEXT:
          T_TRUE(!has_digit(l->text));                          //plain words never carry a number
          T_TRUE(ui_text_width(&font_3, l->text) <= ES_W);
          break;

        default:
          T_TRUE(l->text[0] == 0);
          T_TRUE(l->tag == 0);
          break;
      }
    }

    T_TRUE(heads >= 2);
    T_TRUE(specs >= 5);
  }

  //Every source class is used somewhere and named in the legend; the legend fits
  for(k = 0; k < EYE_STUDY_TAGS; k++)
  {
    T_TRUE(used[k]);
    T_TRUE(has(eye_study_legend[0], eye_study_tags[k]) || has(eye_study_legend[1], eye_study_tags[k]));
  }

  for(i = 0; i < 2; i++)
  {
    T_TRUE(ascii_only(eye_study_legend[i]));
    if(ui_text_width(&font_2, eye_study_legend[i]) > ES_W)
      printf("legend %d: %u px\n", i, (unsigned)ui_text_width(&font_2, eye_study_legend[i]));
    T_TRUE(ui_text_width(&font_2, eye_study_legend[i]) <= ES_W);
  }

  //The tags in the table are the same strings the legend explains, in the same brackets
  T_STR(eye_study_tags[0], "[2016]");
  T_STR(eye_study_tags[6], "[?]");
}

//The content rules of the spec: what a source class may say. G overrides F where they differ; the 1999 values stay "1999"
static void test_content(void)
{
  const eye_study_line *l;
  int                   p, i;

  //No line mixes a 1999-only value into a [2016] line: 5 ns/m, the 95 / 120 / 140 ohm cable, the 100 / 120 / 130 ohm termination,
  //40 m and the 0.3 m stub exist only in the 1999 draft
  for(p = 0; p < EYE_STUDY_PAGES; p++)
    for(i = 0; i < eye_study_pages[p].n; i++)
    {
      const eye_study_line *x = &eye_study_pages[p].line[i];

      if(x->kind != ES_K_SPEC)
        continue;

      if(has(x->text, "ns/m") || has(x->text, "40 m") || has(x->text, "0.3 m") || has(x->text, "95 / 120 / 140") ||
         has(x->text, "100 / 120 / 130"))
        T_TRUE(strcmp(x->tag, "[2016]") != 0);

      //Keysight is vendor practice, never the standard
      if(has(x->text, "Keysight") && !has(x->text, "note 5992"))
        T_TRUE(!strcmp(x->tag, "[vendor]"));

      //Bench numbers are measured, never standard
      if(has(x->text, "2.38 V") || has(x->text, "2.97 V"))
        T_STR(x->tag, "[meas]");
    }

  //The unverified: 0.66 c, the mask's horizontal size, the data-phase sample point, the FD stub / length, the limits of the overlay, not-read documents
  l = find("0.66 c");
  T_TRUE(l && !strcmp(l->tag, "[?]"));
  l = find("0.15 UI");
  T_TRUE(l && !strcmp(l->tag, "[?]"));
  l = find("Data-phase sample point");
  T_TRUE(l && !strcmp(l->tag, "[?]"));
  l = find("stub or length limits");
  T_TRUE(l && !strcmp(l->tag, "[?]"));
  l = find("not from a standard");
  T_TRUE(l && !strcmp(l->tag, "[?]"));
  l = find("ISO 11898-2:2024, ISO 11898-1");
  T_TRUE(l && !strcmp(l->tag, "[?]"));

  //The values of ISO 11898-2:2016 the screen relies on, as the document's section G has them
  l = find("VDiff >= 0.9 V");     T_TRUE(l && !strcmp(l->tag, "[2016]"));
  l = find("VDiff <= 0.5 V");     T_TRUE(l && !strcmp(l->tag, "[2016]"));
  l = find("-0.5 / 0 / +0.05 V"); T_TRUE(l && !strcmp(l->tag, "[2016]"));            //a real value of Table 5, not a typo
  l = find("5.0 V max");          T_TRUE(l && !strcmp(l->tag, "[2016]"));            //arbitration, light load
  l = find("not by itself a violation"); T_TRUE(l && has(l->text, "3.0 V") && !strcmp(l->tag, "[2016]"));
  l = find("8 Mbit/s is not defined"); T_TRUE(l && !strcmp(l->tag, "[2016]"));
  l = find("435 .. 530 ns");      T_TRUE(l && !strcmp(l->tag, "[2016]"));
  l = find("155 .. 210 ns");      T_TRUE(l && !strcmp(l->tag, "[2016]"));
  l = find("500 mV to rising edge through 900 mV"); T_TRUE(l && !strcmp(l->tag, "[2016]"));
  l = find("no eye mask and no sample point"); T_TRUE(l && !strcmp(l->tag, "[2016]"));
  l = find("2.38 V");             T_TRUE(l && !strcmp(l->tag, "[meas]") && has(l->text, "2.97 V"));
  l = find("Specific line delay"); T_TRUE(l && !strcmp(l->tag, "[1999]") && has(l->text, "5 ns/m"));
  l = find("Bus length max 40 m"); T_TRUE(l && !strcmp(l->tag, "[1999]"));
  l = find("Receiver: recessive -3.0 .. +0.4 V"); T_TRUE(l && has(l->text, "+1.15 .. +8.0 V"));

  //The values that the 2016 edition does not have are not printed as 2016: nothing of 8 Mbit/s as a limit, no sample point value
  for(p = 0; p < EYE_STUDY_PAGES; p++)
    for(i = 0; i < eye_study_pages[p].n; i++)
    {
      const eye_study_line *x = &eye_study_pages[p].line[i];

      if((x->kind == ES_K_SPEC) && !strcmp(x->tag, "[2016]") && has(x->text, "8 Mbit/s"))
        T_TRUE(has(x->text, "not defined"));

      if((x->kind == ES_K_SPEC) && !strcmp(x->tag, "[2016]"))
        T_TRUE(!has(x->text, "sample point") || has(x->text, "no eye mask and no sample point"));
    }

  //The instrument's own metrics: graded and information only are on their own pages, each with its limits from the firmware
  T_TRUE(find("good >= +20 %, warn >= 0 %") != 0);
  T_TRUE(find("good >= 0.80 UI, warn >= 0.60 UI") != 0);
  T_TRUE(find("good >= 70 %, warn >= 50 %") != 0);
  T_TRUE(find("good <= 20 %, warn <= 35 %") != 0);
  T_TRUE(has(eye_study_pages[6].title, "graded"));
  T_TRUE(has(eye_study_pages[7].title, "information only"));
  l = find("ACK edges left out");  T_TRUE(l && has(l->text, "not graded"));
  l = find("Reflection: a step");  T_TRUE(l != 0);
  l = find("Rec width");           T_TRUE(l && has(l->text, "(info)"));
  l = find("Distance = step width"); T_TRUE(l && has(l->text, "not the bus length"));
}

static void test_nav(void)
{
  int p;

  //Clamped, not wrapped
  T_EQ(eye_study_nav(0, -1), 0);
  T_EQ(eye_study_nav(0, 1), 1);
  T_EQ(eye_study_nav(EYE_STUDY_PAGES - 1, 1), EYE_STUDY_PAGES - 1);
  T_EQ(eye_study_nav(EYE_STUDY_PAGES - 1, -1), EYE_STUDY_PAGES - 2);
  T_EQ(eye_study_nav(3, 0), 3);

  //Walking forward and back visits every page once and stops at the ends
  p = 0;
  for(int i = 0; i < 3 * EYE_STUDY_PAGES; i++)
    p = eye_study_nav(p, 1);
  T_EQ(p, EYE_STUDY_PAGES - 1);
  for(int i = 0; i < 3 * EYE_STUDY_PAGES; i++)
    p = eye_study_nav(p, -1);
  T_EQ(p, 0);

  //The grey ends
  T_FALSE(eye_study_btn_live(ES_B_PREV, 0));
  T_TRUE(eye_study_btn_live(ES_B_PREV, 1));
  T_TRUE(eye_study_btn_live(ES_B_NEXT, EYE_STUDY_PAGES - 2));
  T_FALSE(eye_study_btn_live(ES_B_NEXT, EYE_STUDY_PAGES - 1));
  for(p = 0; p < EYE_STUDY_PAGES; p++)
    T_TRUE(eye_study_btn_live(ES_B_CLOSE, p));
}

static int in_rect(uint32 x, uint32 y, uint32 x0, uint32 y0, uint32 w, uint32 h)
{
  return (x >= x0) && (x < x0 + w) && (y >= y0) && (y < y0 + h);
}

static void test_touch(void)
{
  uint32 x, y;
  int    b, want, p;
  char   h[64];

  //Every pixel: a button's own rectangle, Back's, or nothing
  for(y = 0; y < 480; y++)
    for(x = 0; x < 800; x++)
    {
      want = -1;

      if(in_rect(x, y, UI_SET_BACK_X, UI_SET_BACK_Y, UI_SET_BACK_W, UI_SET_BACK_H))
        want = ES_B_BACK;
      else
        for(b = 0; b < ES_BUTTONS; b++)
          if(in_rect(x, y, ES_BTN_X(b), ES_BTN_Y, ES_BTN_W, ES_BTN_H))
            want = b;

      T_EQ(eye_study_hit(x, y), want);
    }

  //The buttons are on the panel, apart from each other, 44 px high, below the legend; the page number fits between Next and Close
  for(b = 0; b < ES_BUTTONS; b++)
  {
    T_TRUE(ES_BTN_X(b) + ES_BTN_W <= 800);
    T_TRUE(ES_BTN_Y + ES_BTN_H <= 480);
    T_TRUE(ui_text_width(&font_3, eye_study_btn_label(b)) + 16 <= ES_BTN_W);
    T_TRUE(ascii_only(eye_study_btn_label(b)));
  }
  T_TRUE(ES_BTN_H >= 44);
  T_TRUE(ES_BTN_X(ES_B_PREV) + ES_BTN_W + 6 <= ES_BTN_X(ES_B_NEXT));
  T_TRUE(ES_BTN_X(ES_B_NEXT) + ES_BTN_W + 6 <= ES_BTN_X(ES_B_CLOSE));
  T_TRUE(ES_BTN_X(ES_B_NEXT) + ES_BTN_W + ui_text_width(&font_5, "9 / 9") + 20 <= (uint32)ES_BTN_X(ES_B_CLOSE));
  T_TRUE(ES_LEGEND_Y + 2 * ES_LEGEND_DY <= ES_BTN_Y);
  T_TRUE(ES_BODY_BOTTOM <= ES_LEGEND_Y);
  T_TRUE(ES_BTN_Y >= 400);

  //The header: "Study" in the 24 px font ends before the subtitle's x 130; the subtitle (13 px) ends before Back
  T_TRUE(12 + ui_text_width(&font_5, "Study") + 8 <= 130);
  for(p = 0; p < EYE_STUDY_PAGES; p++)
  {
    eye_study_header(h, p);
    T_TRUE(ascii_only(h));
    T_TRUE(h[0] == '1' + p);
    T_TRUE(strlen(h) < 64);
    if(130 + ui_text_width(&font_2, h) + 8 > UI_SET_BACK_X)
      printf("header %d: %u px\n", p + 1, (unsigned)ui_text_width(&font_2, h));
    T_TRUE(130 + ui_text_width(&font_2, h) + 8 <= UI_SET_BACK_X);
  }
  T_STR(eye_study_header(h, 2), "3/9  Receiver thresholds and bus bias");

  //Heights and colours
  T_EQ(eye_study_line_h(ES_K_HEAD), ES_H_HEAD);
  T_EQ(eye_study_line_h(ES_K_SPEC), ES_H_LINE);
  T_EQ(eye_study_line_h(ES_K_TEXT), ES_H_LINE);
  T_EQ(eye_study_line_h(ES_K_GAP), ES_H_GAP);
  for(b = 0; b < EYE_STUDY_TAGS; b++)
    for(p = b + 1; p < EYE_STUDY_TAGS; p++)
      T_TRUE(eye_study_tag_colour(eye_study_tags[b]) != eye_study_tag_colour(eye_study_tags[p]));     //every class has its own colour
  T_TRUE(eye_study_tag_colour(eye_study_tags[0]) != eye_study_kind_colour(ES_K_HEAD));
}

int main(void)
{
  test_shape();
  test_content();
  test_nav();
  test_touch();
  return t_report("test_study");
}
