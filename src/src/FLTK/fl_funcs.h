// FLTK GUI related functions
//
// Copyright 2007-2018 by Daniel Noethen.
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2, or (at your option)
// any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//

#ifndef FL_FUNCS_H
#define FL_FUNCS_H

#include <FL/fl_ask.H>

class Fl_Input_Choice;
class Fl_Window;
struct vorbis_enc;

#define GUI_LOOP()     Fl::run();
#define CHECK_EVENTS() Fl::check()

void fill_cfg_widgets(void);
void update_samplerates_list(void);
void update_codec_samplerates(void);
void update_channel_lists(void);
void print_info(const char *info, int info_type);

/* Prints the recording target as ONE clickable "Recording to: <path>" log
   line; on Windows the path is normalized to backslashes for display.
   A click on that line opens the file manager at the folder (not the file). */
void print_recording_path(const char *path);

/* Generic clickable path line "<label>: <path>" (blue underlined link). */
void print_info_path(const char *label, const char *path);

/* Startup log block with the config/log/recording-folder locations. */
void print_startup_paths(const char *cfg_path);
void write_log(const char *message, const char *path = NULL);
void print_lcd(const char *text, int len, int home, int clear);
void test_file_extension(void);
int expand_string(char **str);
void init_main_gui_and_audio(void);
void ask_user_set_msg(char *m);
void ask_user_set_hash(char *h);
void ask_user_reset(void);
void ask_user_ask(void);
int ask_user_get_answer(void);
int ask_user_get_has_clicked(void);
void activate_stream_ui_elements(void);
void deactivate_stream_ui_elements(void);
void sync_stream_ui_lock(void);
void stream_button_show_state(int state);
void activate_rec_ui_elements(void);
void deactivate_rec_ui_elements(void);
void lang_id_to_str(int lang_id, char **lang_str, int mapping_type);
int lang_str_to_id(char *lang_str);
int eval_record_path(int use_previous_index);
void read_eq_slider_values(void);
void init_backlog_gui(void);
void backlog_apply_3d_buttons(Fl_Widget *w);
void sync_backlog_gui(void);
void update_advanced_options_gui(void);
void update_wav_streaming_gui(void);
void sync_stream_protocol_container_widgets(void);
void window_outer_frame_offset(Fl_Window *win, int *dx, int *dy);
int get_bitrate_list_for_codec(int codec, int **bitrates);
void update_stream_bitrate_list(int codec);
void update_rec_bitrate_list(int codec);
int get_bitrate_index(int codec, int bitrate);
int parse_bitrate_text(const char *txt);
void set_bitrate_choice_value(Fl_Input_Choice *ch, int codec, int bitrate);
int stream_active_codec_idx(void);
int rec_active_codec_idx(void);
Fl_Input_Choice *stream_codec_bitrate_widget(int codec);
Fl_Input_Choice *rec_codec_bitrate_widget(int codec);
int bitrate_allowed_for_codec(int codec, int is_rec, int bitrate);
int bitrate_failsafe_for_codec(int codec, int is_rec, int requested);
int vorbis_bitrate_range(int is_rec, int *lo, int *hi);
void sync_stream_bitrate_display(int codec, int bitrate);
void sync_rec_bitrate_display(int codec, int bitrate);
void fill_vorbis_vbr_quality_choice(Fl_Input_Choice *ch);
void set_vorbis_vbr_quality_value(Fl_Input_Choice *ch, float quality);
void fill_mp3_vbr_quality_choice(Fl_Input_Choice *ch, int channel, int samplerate);
void set_mp3_vbr_quality_choice_value(Fl_Input_Choice *ch, float quality, int channel, int samplerate);
int mp3_vbr_quality_menu_item(int channel, int idx, float *quality);
int mp3_vbr_quality_index_for_text(const char *txt, int channel, int samplerate);
int mp3_vbr_quality_bitrate_for_index(int channel, int samplerate, int idx);
int mp3_vbr_quality_nearest_index(float quality);
void sync_mp3_cbr_bitrate_display(int is_rec, int bitrate);
void sync_vorbis_cbr_bitrate_display(int is_rec, int bitrate);
int resampler_rate_count(void);
int resampler_rate_at(int idx);
int resampler_index_for_rate(int freq);
int resampler_rate_count_dir(int is_rec);
int resampler_rate_at_dir(int idx, int is_rec);
int resampler_index_for_rate_dir(int freq, int is_rec);
int codec_supports_samplerate(int codec, int is_rec, int rate);
int resampler_rate_supported_dir(int is_rec, int rate);
int resampler_sanitize_dir(int is_rec, int announce);
int resampler_parse_text(const char *txt, int *freq_out);
void resampler_widget_set(Fl_Input_Choice *ch, int active, int freq);
void resampler_widget_set_dir(Fl_Input_Choice *ch, int active, int freq, int is_rec);
void fill_resampler_choice(Fl_Input_Choice *ch, int is_rec, int include_off);
void rebuild_resampler_choices(void);
int resampler_ensure_supported(int stream_codec, int rec_codec, int announce);
int codec_cfg_from_name(const char *codec);
void commit_vorbis_from_enc(const vorbis_enc *vorbis, int is_rec);
void sync_vorbis_widgets(int is_rec);
void flac_table_toggle(int rec);
int flac_table_is_visible(int rec);
void sync_mp3_vbr_quality_widgets(void);
void sync_mp3_channel_widgets(int channel);
void sync_filter_widgets(void);
void sync_wav_bitdepth_widgets(int is_rec, int reset_pcm);
int rec_wav_fmp4_supported(void);
void sync_stream_container_from_cfg(void);
int vorbis_mode_to_cfg(int menu_index);
int vorbis_mode_to_menu(int cfg_mode);
int codec_ui_to_cfg(int ui_index);
int codec_cfg_to_ui(int cfg_index);
int mp3_mode_ui_to_cfg(int menu_index);
int mp3_mode_cfg_to_ui(int cfg_mode);
void get_mp3_bitrate_bounds_for_sr(int sr, int *min_b, int *max_b);
void refresh_mp3_vbr_limits(void);
int mp3_effective_samplerate(int is_rec);
int normalize_mp3_bitrate_for_sr(int sr, int bitrate);
int get_codec_index(char *codec);
void sync_aac_stream_from_cfg(void);
int aac_stream_classic_fmp4_effective(void);
void sync_aac_rec_from_cfg(void);
void rebuild_stream_aac_bitrate_choices(void);
void rebuild_rec_aac_bitrate_choices(void);
void refresh_codec_bitrate_widgets(void);
void update_aac_gui_state(void);
void sync_codec_tabs_from_main(void);
int aac_profile_is_xhe(int profile);
int get_midi_ctrl_type(int midi_command);

/* Returns 1 when the process is running inside a Wayland session, 0 otherwise.
   Used to disable features (e.g. "stay always on top") that the Wayland
   compositor does not support for unprivileged clients. */
int is_wayland_session(void);

typedef const char *(*currentTrackFunction)(int);
extern currentTrackFunction getCurrentTrackFunctionFromId(int i);
int exec_midi_command(int command_id, int msg_type, int value);
void populate_midi_dev_list(void);

#endif
