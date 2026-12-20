// skin_stubs.c - no-op stand-ins for what the firmware's screens call but a host render never needs (UI restyle prototype).
// Each returns 0; the few that must return something else are defined below the list.
#include <stdint.h>
#include <string.h>
extern uint32_t maindisplaybuffer[];
long acal_centres(void) { return 0; }
long acal_live_reset(void) { return 0; }
long acal_pack(void) { return 0; }
long acal_unpack(void) { return 0; }
long acal_xz_pack(void) { return 0; }
long acal_xz_unpack(void) { return 0; }
long bode_ctrl_draw(void) { return 0; }
long bode_ctrl_touch(void) { return 0; }
long bode_view_active(void) { return 0; }
long bode_view_ms_ranks(void) { return 0; }
long dayDown(void) { return 0; }
long dayUp(void) { return 0; }
long decodethumbnailfilename(void) { return 0; }
long display_MATHx_data(void) { return 0; }
long display_REFx_data(void) { return 0; }
long eye_setup_run(void) { return 0; }
long f_close(void) { return 0; }
long f_mkdir(void) { return 0; }
long f_open(void) { return 0; }
long f_read(void) { return 0; }
long f_stat(void) { return 0; }
long f_unlink(void) { return 0; }
long f_write(void) { return 0; }
long fpga_do_conversion(void) { return 0; }
long fpga_done_conversion(void) { return 0; }
long fpga_on_off_generator(void) { return 0; }
long fpga_prepare_for_transfer(void) { return 0; }
long fpga_read_sample_data(void) { return 0; }
long fpga_set_channel_coupling(void) { return 0; }
long fpga_set_channel_enable(void) { return 0; }
long fpga_set_channel_offset(void) { return 0; }
long fpga_set_channel_voltperdiv(void) { return 0; }
long fpga_set_sample_rate(void) { return 0; }
long fpga_set_time_base(void) { return 0; }
long fpga_set_translated_brightness(void) { return 0; }
long fpga_set_trigger_channel(void) { return 0; }
long fpga_set_trigger_edge(void) { return 0; }
long fpga_set_trigger_level(void) { return 0; }
long fpga_set_trigger_mode(void) { return 0; }
long get_fattime(void) { return 0; }
long handle_view_mode_touch(void) { return 0; }
long hourDown(void) { return 0; }
long hourUp(void) { return 0; }
long match_volt_per_div_settings(void) { return 0; }
long minuteDown(void) { return 0; }
long minuteUp(void) { return 0; }
long modnameClearRTC(void) { return 0; }
long modnametoRTC(void) { return 0; }
long monthDown(void) { return 0; }
long monthUp(void) { return 0; }
long mounted_to_PC(void) { return 0; }
long pb_draw(void) { return 0; }
long pb_start(void) { return 0; }
long pc_channel_eye_lut(void) { return 0; }
long pc_eye_ctrl(void) { return 0; }
long pc_glue_autoset_running(void) { return 0; }
long pc_glue_bode_available(void) { return 0; }
long pc_glue_bode_pass(void) { return 0; }
long pc_glue_bode_setting_word(void) { return 0; }
long pc_glue_cal_loaded(void) { return 0; }
long pc_glue_cal_save(void) { return 0; }
long pc_glue_decim_setting_word(void) { return 0; }
long pc_glue_decim_spec_setting_word(void) { return 0; }
long pc_glue_eye_setting_words(void) { return 0; }
long pc_glue_host_busy(void) { return 0; }
long pc_glue_peak_record(void) { return 0; }
long pc_glue_phosphor_draw(void) { return 0; }
long pc_glue_phosphor_on(void) { return 0; }
long pc_glue_phosphor_setting_word(void) { return 0; }
long pc_glue_phosphor_xy(void) { return 0; }
long pc_glue_poll_busy(void) { return 0; }
long pc_glue_roll_label(void) { return 0; }
long pc_glue_sample_peak(void) { return 0; }
long pc_glue_scope_pass(void) { return 0; }
long pc_glue_scope_warning(void) { return 0; }
long pc_glue_settings_defaults(void) { return 0; }
long pc_glue_settings_saved(void) { return 0; }
long pc_glue_settings_store(void) { return 0; }
__attribute__((weak)) long pc_glue_spectrum_display(void) { return 0; }
long pc_glue_spectrum_setting_word(void) { return 0; }
long pc_glue_sys_menu_height(void) { return 0; }
long pc_glue_topbar_drawn(void) { return 0; }
long pc_glue_trig_params(void) { return 0; }
long pc_glue_trig_rate_check(void) { return 0; }
long pc_glue_ui_arm_allowed(void) { return 0; }
long pc_glue_ui_capture(void) { return 0; }
long pc_glue_ui_capture_addr(void) { return 0; }
long pc_glue_ui_decim_arm(void) { return 0; }
long pc_glue_ui_has(void) { return 0; }
long pc_glue_ui_hold(void) { return 0; }
long pc_glue_ui_mask(void) { return 0; }
long pc_glue_ui_read_start(void) { return 0; }
long pc_glue_ui_setting_word(void) { return 0; }
long pc_glue_ui_yield(void) { return 0; }
long pc_glue_view_opening(void) { return 0; }
long pc_hal_decim_current(void) { return 0; }
long pc_hal_divider_now(void) { return 0; }
long pc_hal_eye_cfg_get(void) { return 0; }
long pc_hal_trigger_read(void) { return 0; }
long pc_hal_trigger_write(void) { return 0; }
long phosphor_available(void) { return 0; }
long phosphor_param_step(void) { return 0; }
long phosphor_param_text(void) { return 0; }
long phosphor_set_switch(void) { return 0; }
long phosphor_switch(void) { return 0; }
long phosphor_wfm_text(void) { return 0; }
long readnameRTC(void) { return 0; }
long roll_view_reset(void) { return 0; }
long scope_load_ALLREF_file(void) { return 0; }
long scope_pointer_top(void) { return 0; }
long scope_trace_clamp(void) { return 0; }
long sd_card_read(void) { return 0; }
long sd_card_write(void) { return 0; }
long sincv_at(void) { return 0; }
long spectrum_hist_can_choose(void) { return 0; }
long spectrum_hist_channel(void) { return 0; }
long spectrum_mode(void) { return 0; }
long spectrum_param_step(void) { return 0; }
long spectrum_param_text(void) { return 0; }
long spectrum_set_hist_channel(void) { return 0; }
long spectrum_set_view(void) { return 0; }
long spectrum_view(void) { return 0; }
long srec_check(void) { return 0; }
long timer0_delay(void) { return 0; }
long touch_cards_top(void) { return 0; }
long touch_tap_zone(void) { return 0; }
__attribute__((weak)) long tp_i2c_read_status(void) { return 0; }
__attribute__((weak)) long tp_i2c_wait_for_touch_release(void) { return 0; }
long usb_CDC_in_ep_callback(void) { return 0; }
long usb_device_disable(void) { return 0; }
long usb_device_enable(void) { return 0; }
long usb_device_init(void) { return 0; }
long usb_send_uint(void) { return 0; }
long yearDown(void) { return 0; }
long yearUp(void) { return 0; }
uint16_t *ui_diag_scope_buffer(void) { return (uint16_t *)maindisplaybuffer; }
uint8_t *spectrum_cards(void) { static uint8_t c[64]; return c; }
int bode_view_gen_tone(uint32_t *hz) { (void)hz; return 0; }
char numbuffer[32];
uint32_t numbuffer_len;
char *my_strcat(char *d, const char *s) { strcat(d, s); return d; }
char *my_strcpy(char *d, const char *s) { strcpy(d, s); return d; }
uint32_t my_strlen(const char *s) { return (uint32_t)strlen(s); }
void my_uint_to_str(char *d, uint32_t v) { char t[12]; int n = 0, i; if(!v) t[n++] = '0'; while(v) { t[n++] = (char)('0' + v % 10); v /= 10; } for(i = 0; i < n; i++) d[i] = t[n - 1 - i]; d[n] = 0; }
