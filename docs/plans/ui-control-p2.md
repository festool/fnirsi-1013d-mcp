# Protocol 1.34 (P2): GET_DISPLAY / SET_DISPLAY, GET_CARDS / SET_CARDS

Status: design for branch `ui-control-p2` (on top of `ui-control-p1`, protocol 1.33). Nothing here has run on a scope.
Covers gap items G6-G11 of the UI-control gap analysis (G1-G5 are 1.33, row 76). `docs/protocol.md` gets this as
**row 77**. Little-endian, like the rest of the protocol. Numbering (1.34, caps bit 29, 0x010A-0x010D) is provisional
in the sense of `pc_protocol.h` "parallel branches": another branch (P4, CAN FD) may claim the same numbers and the
merge settles them.

Design rules (agreed for P1, kept): semantic commands that reuse the touch paths (approach C; no touch injection is
needed for G6-G11), host requests run in the main loop between UI passes (`pc_poll(PC_CTX_MAIN)`), last writer wins,
no new persisted words: every field below is one the settings sector already holds (section 6).

## 1. Summary

| Item | Value |
|---|---|
| Protocol | 1.34 (`PC_PROTO_MINOR 34`; GET_INFO byte 1 = 34; `#VER` says `proto=1.34`) |
| Capability bit | **29 `UI_DISPLAY`** (`PC_CAP_UI_DISPLAY = 1u << 29`), set on every build, with bit 28 UI_CONTROL |
| New commands | **0x010A GET_DISPLAY**, **0x010B SET_DISPLAY** (64-byte DISPLAY body), **0x010C GET_CARDS**, **0x010D SET_CARDS** (32-byte CARDS body) |
| Dispatch flags | GET_* `F_MODAL` (memory reads; answered inside menus, allowed while logging); SET_* `0` (main loop, a menu closes by yield; **not** F_SCOPE: neither closes the Frequency response view) |
| Changed commands | none. GET_STATUS, GET_VIEW / SET_VIEW, SET_TRIGGER, SET_MEASURES are unchanged |
| settings_seq | unchanged semantics. It steps (through the existing fingerprint) only when a SET_DISPLAY field is one the fingerprint already holds: ALWAYS50 (`alwaystrigger50`), TRIG50 (the trigger level, unless Always 50 % is on), TRIG_POSITION (the pretrigger). Everything else (grid, trace style, brightness, UI Average, cursors, h_position, REF, MATH, cards) is display state, as the view of 1.33 |
| Persisted words | none added (section 6) |

Host gating: send the four commands only when GET_INFO caps has bit 29 (equivalently proto_minor >= 34). 1.32 / 1.33
firmware answers 0x010A..0x010D with E_UNKNOWN_CMD; nothing a 1.32 / 1.33 host sends changes meaning.

## 2. The DISPLAY body (64 bytes)

GET_DISPLAY's response, SET_DISPLAY's request and SET_DISPLAY's response. RW = settable (with its mask bit), RO = read
only (ignored in requests), A = an action (the field is the action's argument; reads 0).

| Off | Type | Field | RW | Mask bit | Values (the touch path) |
|---|---|---|---|---|---|
| 0 | u32 | mask | - | - | request: the fields to apply. response: the mask bits this firmware accepts (1.34: `0x0007FFFF`) |
| 4 | u32 | effects | - | - | request: 0. SET_DISPLAY response: section 4. GET_DISPLAY: 0 |
| 8 | u8 | grid | RW | 0 GRID | 0 off, 1 on (`scopesettings.gridenable`; CTRL page Grid, Scope / Spectrum / Frequency response alike) |
| 9 | u8 | trace_style | RW | 1 TRACE | 0 Linear, 1 Dots, 2 Bars (`scopesettings.ACQ_trace`; CTRL page Trace style) |
| 10 | u8 | grid_brightness | RW | 2 GRID_BRIGHT | 0..100 % (`gridbrightness`; Settings fold-out slider / Settings screen) |
| 11 | u8 | screen_brightness | RW | 3 SCREEN_BRIGHT | 0..100 % (`screenbrightness` through `scope_set_brightness(v, 1)`: backlight and the top bar's sun) |
| 12 | u8 | ui_average | RW | 4 AVERAGE | 0 off, 1 on (`scopesettings.average_mode`; ACQ menu Average box) |
| 13 | u8 | average_state | RO | - | as GET_STATUS 46: 0 not applied, 1 software, 2 hardware |
| 14 | u8 | average_log2n | RO | - | as GET_STATUS 47 |
| 15 | u8 | always50 | RW | 5 ALWAYS50 | 0 / 1 (`alwaystrigger50`; trigger menu "Always 50 %") |
| - | - | - | A | 6 TRIG50 | the CTRL page's 50 % TRIG button: the trigger level to the middle of the trigger channel's signal (`scope_do_50_percent_trigger_setup`) |
| 16 | u8 | trig_position | RW | 7 TRIG_POSITION | write 0 / 1 / 2 = the trigger menu's 25 % / 50 % / 75 % buttons: `settriggerpoint` = samplecount / 4, / 2, samplecount - 1000. read: the preset the pretrigger equals now, 0xFF none |
| 17 | u8 | tcursor | RW | 8 TCURSOR | 0 / 1 (`timecursorsenable`; right bar T CURSOR in the Scope view) |
| 18 | u8 | vcursor | RW | 9 VCURSOR | 0 / 1 (`voltcursorsenable`; V CURSOR) |
| 19 | u8 | cursor_lock | RW | 10 CURSOR_LOCK | 0 move freely, 1 move together (`lockcursors`; Settings screen "Cursors") |
| 20 | u16 | t1 | RW | 11 TCURSOR_POS | time cursor 1, screen x px, t1 >= 3 |
| 22 | u16 | t2 | RW | 11 TCURSOR_POS | time cursor 2, t1 < t2 <= 726 (the drag's limits) |
| 24 | u16 | v1 | RW | 12 VCURSOR_POS | volt cursor 1, screen y px, v1 >= 49 |
| 26 | u16 | v2 | RW | 12 VCURSOR_POS | volt cursor 2, v1 < v2 <= 449 |
| 28 | i32 | h_position | RW | 13 HPOS | `triggerhorizontalposition`, the record window's position (the plot drag sideways / the record slider), clamped as the slider clamps it (`acq_view_clamp_pos`) |
| 32 | u8 | ref_clear | A | 14 REF_CLEAR | bit 0 REF1..4 (CH1 menu's CLEAR ALL), bit 1 REF5..8 (CH2's): buffers to mid-scale, positions reset, off |
| 33 | u8 | ref_copy | A | 15 REF_COPY | bit n = copy into REF n+1 from its channel (REF1..4 from CH1, REF5..8 from CH2; `copy_ch_to_ref`), which turns it on |
| 34 | u8 | ref_on | RW | 16 REF_ENABLE | bit n = REF n+1 shown (`scopesettings.ref1..ref8`) |
| 35 | u8 | math_mode | RW | 17 MATH_MODE | 0 off, 1 A+B, 2 A-B, 3 A*B, 4 A/B (`mathmode`) |
| 36 | u8 | math_a | RW | 18 MATH_SOURCES | 0 CH1, 1 CH2, 2 REF1, 3 REF2 (`channelA`) |
| 37 | u8 | math_b | RW | 18 MATH_SOURCES | as math_a (`channelB`) |
| 38 | u8 | state | RO | - | bit 0 RUN, bit 1 roll, bit 2 X-Y, bit 3 Sample Peak applied, bit 4 Frequency response open, bit 5 a Spectrum view shows, bit 6 trace style available (not X-Y, not Peak), bit 7 Average available (not roll, not Peak) |
| 39 | u8 | ch_enabled | RO | - | bit 0 CH1 on, bit 1 CH2 on |
| 40 | u16 | pretrigger | RO | - | `fpgasettings.settriggerpoint` |
| 42 | u16 | samplecount | RO | - | `scopesettings.samplecount` (what the presets divide) |
| 44 | u8 | trigger_source | RO | - | 0 CH1, 1 CH2, 2 EXT |
| 45 | u8 | trigger_mode | RO | - | 0 auto, 1 normal, 2 single (the protocol's order, as GET_TRIGGER byte 3) |
| 46 | 18 B | reserved | - | - | 0 / ignored |

Defaults (`scope_reset_config_data`, scope_functions.c:6497-6568, before the saved words override them): grid 1,
trace 0 (Linear), grid brightness 25 %, screen brightness 20 %, Average 0, Always 50 % 0, cursors off at t 183 / 547
and v 167 / 328, lock 1 (move together), REF all off, MATH off with A = CH1, B = CH2, pretrigger 1500 of 3000.

## 3. SET_DISPLAY (0x010B)

Request: exactly 64 bytes (E_BAD_LEN detail 0 otherwise). Mask 0 is a read. Fields are applied in **ascending bit
order**, each through the path a touch takes; nothing that only draws a menu (the menus are closed when a host
request runs) is called.

| Bit | Name | Apply (touch path) | Redraw |
|---|---|---|---|
| 0 | GRID | `gridenable` = grid | CTRL page when shown; plot next pass |
| 1 | TRACE | `ACQ_trace` = trace_style | as GRID |
| 2 | GRID_BRIGHT | `gridbrightness` | plot next pass ("no direct update", as the slider) |
| 3 | SCREEN_BRIGHT | `scope_set_brightness(v, 1)` | sun icon |
| 4 | AVERAGE | `average_mode` = ui_average | ACQ chip (`scope_acqusition_settings(0)`) |
| 5 | ALWAYS50 | `alwaystrigger50` | none (the menu's slide button is not on screen) |
| 6 | TRIG50 | `scope_do_50_percent_trigger_setup()` (CTRL page 50 % TRIG; trigger channel unchanged) | trigger chip |
| 7 | TRIG_POSITION | `settriggerpoint` = the preset (trigger menu Position buttons; effect at the next arm) | trigger chip |
| 8-12 | cursors | the right bar's T / V CURSOR toggles, the Settings row, the drags' end values; in roll `scope_preset_values()` as the toggles do | plot next pass |
| 13 | HPOS | `triggerhorizontalposition` = h_position, then `acq_view_clamp_pos()` (the drag's short-mode clamp) | plot next pass |
| 14 | REF_CLEAR | the REF menu's CLEAR ALL per group | plot next pass |
| 15 | REF_COPY | the REF menu's CH -> REFn | plot next pass |
| 16 | REF_ENABLE | the REF menu's REFn toggles | plot next pass |
| 17 | MATH_MODE | the MATH menu's operation rows | plot next pass |
| 18 | MATH_SOURCES | the MATH menu's A / B rows (`channelA`, `channelB`) | plot next pass |

### 3.1 Errors (checked before anything is applied: a refused request changes nothing)

Argument errors first, in field-offset order (the detail is the field's byte offset), then state errors.

| Status | Detail | When |
|---|---|---|
| E_BAD_LEN | 0 | request length != 64 |
| E_BAD_ARG | 0 | mask has a bit outside `0x0007FFFF` |
| E_BAD_ARG | 4 | effects not 0 |
| E_BAD_ARG | 8 | GRID > 1 |
| E_BAD_ARG | 9 | TRACE > 2 |
| E_BAD_ARG | 10 / 11 | brightness > 100 |
| E_BAD_ARG | 12 | AVERAGE > 1 |
| E_BAD_ARG | 15 | ALWAYS50 > 1 |
| E_BAD_ARG | 16 | TRIG_POSITION > 2 |
| E_BAD_ARG | 17 / 18 / 19 | TCURSOR / VCURSOR / CURSOR_LOCK > 1 |
| E_BAD_ARG | 20 | TCURSOR_POS: t1 < 3, t2 > 726 or t1 >= t2 |
| E_BAD_ARG | 24 | VCURSOR_POS: v1 < 49, v2 > 449 or v1 >= v2 |
| E_BAD_ARG | 32 | REF_CLEAR above bit 1 |
| E_BAD_ARG | 35 | MATH_MODE > 4 |
| E_BAD_ARG | 36 / 37 | math_a / math_b > 3 |
| E_STATE | 0 | a host single is armed or triggered and the request has TRIG50 or TRIG_POSITION ("host capture pending") |
| E_STATE | 1 | the Frequency response view is open and the request has TRIG50, TRIG_POSITION or HPOS (the view gives the trigger and time base it took back when it closes, so the write would be lost): "Frequency response open: close it first" (SET_VIEW mode 0) |
| E_STATE | 2 | TRACE while trace style is greyed (X-Y, or Sample Peak applied) |
| E_STATE | 3 | AVERAGE while the Average box is greyed (roll, or Sample Peak applied) |
| E_STATE | 4 | TRIG50 where the button does nothing: not running (the CTRL page's rule), a Spectrum view shows (the button is the Scope view's), trigger source EXT, or roll with trigger mode Auto (the channel menu's rule) |
| E_STATE | 5 | HPOS in roll or X-Y (the record slider and the sideways drag are not there) |
| E_STATE | 6 | REF_COPY from a channel that is off (a slot of an off channel would hold a stale trace) |
| E_STATE | 7 | TRIG_POSITION 75 % with samplecount <= 1000 (the touch path's samplecount - 1000 would wrap) |
| E_STATE | 9 | logging (generic) |
| E_UNSUPPORTED | 0 | cap bit 29 clear (never on 1.34 firmware) |
| E_UNSUPPORTED | 1 | FPGA bitstream mismatch (generic) |
| E_BUSY | 2..5 | generic: a menu that does not yield, calibration, file save, USB drive |

Response: OK + the DISPLAY body afterwards with `effects`.

## 4. effects (SET_DISPLAY response bytes 4..7)

| Bit | Name | Meaning |
|---|---|---|
| 0 | LEVEL_CHANGED | TRIG50 moved the trigger level (settings_seq steps unless Always 50 % is on) |
| 1 | PRETRIGGER_CHANGED | TRIG_POSITION changed the pretrigger (settings_seq steps) |
| 2 | HPOS_CLAMPED | h_position was clamped (read the response's h_position) |
| 3 | AVERAGE_NOT_APPLIED | after the request ui_average is 1 but average_state is 0 (e.g. trigger mode Single, the waveform viewer) |
| 4-31 | reserved | 0 |

## 5. GET_CARDS / SET_CARDS (32 bytes): the Spectrum and Frequency response cards (G9), the Scope's sources

The Scope view's lists stay GET_MEASURES / SET_MEASURES (1.32); the expanded flag (word 218, one state of all three
views) stays SET_MEASURES flags bit 2 and is mirrored read-only here.

| Off | Type | Field | Mask bit | Values |
|---|---|---|---|---|
| 0 | u8 | mask | - | request: which lists to take. response: the bits accepted (`0x1F`) |
| 1 | u8 | spec_ch_items | - | 4 (Peak, Level, THD, Noise); a request must say 4 |
| 2 | u8 | spec_view_items | - | 5 (RBW, Span, Center, Time, Capture); a request must say 5 |
| 3 | u8 | bode_items | - | 10 (Level, -3dB, BW, Peak, Q, Ph45, Ph90, Ph180, Sweep, Thru); a request must say 10 |
| 4 | 4 x u8 | spec_ch1 | 0 SPEC_CH1 | ranks, 0 off or 1..4 the place in the block |
| 8 | 4 x u8 | spec_ch2 | 1 SPEC_CH2 | ranks 0..4 |
| 12 | 5 x u8 | spec_view | 2 SPEC_VIEW | ranks 0..5 |
| 17 | 10 x u8 | bode | 3 BODE | ranks 0..10 |
| 27 | u8 | scope_source1 | 4 SOURCES | the Scope's CH1 block measures 0 CH1, 1..4 REF1..4 (`source1_measures`) |
| 28 | u8 | scope_source2 | 4 SOURCES | 0 CH2, 1..4 REF5..8 (`source2_measures`) |
| 29 | u8 | expanded | - | RO: `scope_measures_expanded` |
| 30 | 2 B | reserved | - | 0 / ignored |

SET_CARDS renumbers each taken list 1..k in rank order, ties by item index (`ui_ms_normalise`, as SET_MEASURES), and
answers the body afterwards. With the Frequency response view open its cards are redrawn at once
(`bode_view_cards_refresh`, as the MEASURES menu does); the spectrum's row follows at its next draw. Errors:
E_BAD_LEN 0 (not 32 bytes); E_BAD_ARG 0 (mask above bit 4), 1 / 2 / 3 (item count), the byte of a rank above its
list's length (4..26), 27 / 28 (source > 4); nothing is set then. No E_STATE: the lists are kept whatever the view.

## 6. Persistence (why no word is added)

Every writable field already has a home in sector 709, saved at power-off like a touch change: gridenable (word 211
bit 0), ACQ_trace (OTHER+9), screen / grid brightness (OTHER+3 / +4), average_mode (OTHER+8), alwaystrigger50
(OTHER+5), settriggerpoint (FPGA+9), cursors (CURSOR+0..6), triggerhorizontalposition (TRIGGER block), ref1..ref8
(OTHER+12..19), mathmode / channelA / channelB (OTHER+25..27), spectrum cards (221-223, 217), Frequency response
cards (213-215), source1/2_measures (MEASUREMENT block). REF trace data is RAM as before (the SD files are G12, P3).

## 7. Interaction rules

- Last writer wins; touch changes show in GET_DISPLAY / GET_CARDS (poll them; there is no sequence counter).
- Drag-owned values (cursor positions, h_position) are overwritten by a drag that is in progress when the request
  runs (the drag works from its touch-down snapshot). The host verifies by the response / a later read and retries.
- A waveform / picture viewer is closed by the generic yield before SET_DISPLAY runs (its settings come back on exit,
  so a write made inside it would be lost otherwise).
- Not in 1.34 (documented gaps): REF save / load to SD and screenshot / waveform files (G12, P3); the Frequency
  response view's own trace style and cursors (bode_view, BODE_CTRL's area); trace vertical positions (SET_CHANNEL's
  offset); the plot's tap zoom (= SET_TIMEBASE / SET_CHANNEL steps, already there).

## 8. MCP side

`protocol.py`: `Cmd.GET_DISPLAY .. SET_CARDS`, `Caps.UI_DISPLAY = 1 << 29`, `PROTO_MINOR = 34`, `DISPLAY_MINOR = 34`,
`Display` (64) and `Cards` (32) payloads, `DisplayMask`, `DisplayEffects`, `DISPLAY_ST_*`, `DISPLAY_ERRORS`,
`REQUEST_SIZES`, `CMD_CAP`, the GETs in `LOG_ALLOWED`. Client `Scope.has_display`, `get_display`, `set_display`,
`get_cards`, `set_cards`. Tools (tier 1, reads audited as 0): `scope_display` (grid, trace style, brightness, UI
Average, Always 50 %, 50 % level, trigger position presets), `scope_cursors` (time / volt cursors, lock, h_position),
`scope_ref_math` (REF show / copy / clear, MATH), `scope_cards` (Spectrum and Frequency response cards, Scope
sources). Simulator: the same state, checks and effects. Vectors: `host_req_get_display`, `host_req_set_display_grid`,
`host_resp_display_1_34` (boot body), `host_resp_set_display_e_state_trig50`, `host_req_get_cards`,
`host_resp_cards_1_34`; the firmware's session test reads the boot bodies from `docs/protocol-vectors.json` and
compares them with its own responses.
