//----------------------------------------------------------------------------------------------------------------------------------
// eye_view.h - CAN / CAN FD eye diagram and mask test view (protocol builds only; phase P4, caps bit 30 CANFD_EYE,
// no protocol minor of its own; docs/plans/canfd-eye-design.md).
//
// A display mode of its own (GET_STATUS display_mode 6): the trace area shows the cumulative eye of the captures the
// scope's RUN acquisition delivers, folded by eye_core.c, with the mask, the threshold and the live counters. Entered and
// left from the host (EYE_CTRL start / exit) and, since canfd-ui, by touch: the CTRL page's Display fold-out (the
// "CAN FD eye" choice), the button row on the eye screen (Pause / Resume, Reset, Setup, Exit) and the setup page
// (eye_setup.c); any main-menu mode row, SET_VIEW MODE and roll leave it.
//----------------------------------------------------------------------------------------------------------------------------------

#ifndef EYE_VIEW_H
#define EYE_VIEW_H

#include "eye_core.h"

//GET_STATUS byte 43 / GET_VIEW byte 8 display_mode value (read-only; design section 7)
#define EYE_DISPLAY_MODE   6

int        eye_view_active(void);          //1 while the view is shown (state running, paused or done)
eye_state *eye_view_engine(void);          //the engine's state (lazily initialised with the differential defaults)
void       eye_view_new_data(void);        //a capture (UI or host) refilled the trace buffers
int        eye_view_display(void);         //the UI pass: fold a new capture, draw the trace area; 0 when not shown
void       eye_view_exit(void);            //leave the view (the data stays readable until the next start or reset)
int        eye_view_touch(void);           //canfd-ui: a touch in the trace area while shown (1 = taken)
//fw 0.4.8: settings persistence (words 204..206 of the settings record; eye_core.h eye_persist_*). Before the engine is first
//used the restored configuration waits in a copy that its lazy initialisation takes; the power-off save packs the live one
void       eye_view_settings_restore(const uint16_t *w);   //boot: the words give the configuration (defaults for what is bad)
void       eye_view_settings_pack(uint16_t *w);            //the words of the configuration now (EYE_PERSIST_WORDS)
void       eye_view_settings_defaults(void);               //Restore default settings: the eye's configuration to the defaults
void       eye_setup_run(void);            //canfd-ui: the setup page (eye_setup.c), modal until Back

#endif
