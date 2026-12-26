// FLTK callback functions for butt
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
#include <sys/types.h>
#include <sys/stat.h>
#include <math.h>
#include <ctype.h>

#include <errno.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>
#include <pthread.h>

#ifdef WIN32
#define usleep(us) Sleep(us / 1000)
#include <windows.h>
#include "tray_agent.h"
#else
#include <sys/wait.h>
#endif

#include <FL/fl_ask.H>
#include <FL/Fl_Color_Chooser.H>
#include <FL/Fl_Browser.H>

#include <samplerate.h>

#include "gettext.h"
#include "config.h"

#include "FL/Fl_My_Native_File_Chooser.H"
// #include <FL/Fl_Native_File_Chooser.H>
// #define Fl_My_Native_File_Chooser Fl_Native_File_Chooser

#include "cfg.h"
#include "butt.h"
#include "port_audio.h"
#include "port_midi.h"
#include "timer.h"
#include "shoutcast.h"
#include "icecast.h"
#include "webrtc.h"
#include "lame_encode.h"
#include "opus_encode.h"
#include "fl_callbacks.h"
#include "strfuncs.h"
#include "flgui.h"
#include "util.h"
#include "fl_timer_funcs.h"
#include "fl_funcs.h"
#include "update.h"
#include "command.h"
#include "url.h"
#include "atom.h"
#include "wav_mux.h"

/* Throttle repeated log messages (protocol changes, channel mode). */
static time_t g_proto_msg_last = 0;
static void print_protocol_changed_throttled(void)
{
    time_t now = time(NULL);
    if (now - g_proto_msg_last >= 10) {
        g_proto_msg_last = now;
        const char *msg = _("Streaming protocols changed - please restart stream");
        print_info(msg, 0);
    }
}

static time_t g_channel_msg_window = 0;
static int g_channel_msg_count = 0;
static void print_channel_mode_throttled(int channel)
{
    time_t now = time(NULL);
    if (now - g_channel_msg_window >= 10) {
        g_channel_msg_window = now;
        g_channel_msg_count = 0;
    }
    if (g_channel_msg_count < 2) {
        const char *msg = (channel == 1) ? _("Channels set to: mono") : _("Channels set to: stereo");
        print_info(msg, 0);
        g_channel_msg_count++;
    }
}

/* Place a secondary window inside the visible work area; also guard against
   accidentally collapsed sizes caused by DPI/multi-monitor restore. */
static void place_window_on_screen(Fl_Window *w, int pref_x, int pref_y, int min_w, int min_h, int default_h)
{
    if (w == NULL) return;
    if (w->w() < min_w || w->h() < min_h) {
        w->size(w->w() < min_w ? min_w : w->w(), default_h);
    }
    int sx = 0, sy = 0, sw = 0, sh = 0;
    int scr = Fl::screen_num(pref_x, pref_y);
    if (scr < 0) scr = 0;
    Fl::screen_work_area(sx, sy, sw, sh, scr);
    if (sw <= 0 || sh <= 0) {
        Fl::screen_xywh(sx, sy, sw, sh, scr);
    }
    int x = pref_x, y = pref_y;
    if (x + w->w() > sx + sw) x = sx + sw - w->w();
    if (y + w->h() > sy + sh) y = sy + sh - w->h();
    if (x < sx) x = sx;
    if (y < sy) y = sy;
    w->position(x, y);
}
#ifdef WITH_RADIOCO
#include "radioco.h"
#include "oauth.h"
#endif

flgui *fl_g;
int display_info = STREAM_TIME;

pthread_t pt_connect_detached;

ATOM_NEW_INT(is_updating_song, 0);

int ask_user = 0;
void *connect_thread(void *data)
{
    int ret;
    int (*xc_connect)() = NULL;

    if (cfg.srv[cfg.selected_srv]->type == ICECAST) {
        xc_connect = &ic_connect;
    }
#ifdef HAVE_LIBDATACHANNEL
    else if (cfg.srv[cfg.selected_srv]->type == WEBRTC) {
        xc_connect = &webrtc_connect;
    }
#endif
    else { //(cfg.srv[cfg.selected_srv]->type == SHOUTCAST)
        xc_connect = &sc_connect;
    }

    // try to connect as long as xc_connect returns non-zero and try_to_connect == 1
    while (((ret = xc_connect()) != IC_OK) && (try_to_connect == 1)) { // xc_connect returns 0 when connected
        // Stop connecting in case of a fatal error
        if (ret == IC_ABORT) {
            try_to_connect = 0;
            break;
        }
        if (ret == IC_ASK) {
            ask_user = 1;
            while (ask_user_get_has_clicked() != 1) {
                usleep(100 * 1000); // 100 ms
            }

            if (ask_user_get_answer() == IC_ABORT) {
                try_to_connect = 0;
                ask_user_reset();
                break;
            }
            ask_user_reset();
        }

        usleep(100 * 1000); // 100ms
    }

    // Reset display
    if (recording == 0 && try_to_connect == 0) {
        // Make sure this code runs on main thread (async)
        Fl::awake([](void *) -> void {
            fl_g->lcd->clear();
            fl_g->lcd->print((const uchar *)_("idle"), strlen(_("idle")));
            if (cfg.gui.option04) fl_g->sponsor_logo->hide();
            else fl_g->sponsor_logo->show();
            fl_g->sponsor_logo->redraw();
        });
    }
    else {
        try_to_connect = 0;
    }

    // Detach thread (free ressources) because no one will call pthread_join() on it
    pthread_detach(pthread_self());

    return NULL;
}

// Print "Connecting..." on the LCD as long as we are trying to connect
void print_connecting_timeout(void *)
{
    static int dummy = 0;

    if (try_to_connect == 1) {
        if (dummy == 0) {
            print_lcd(_("connecting"), strlen(_("connecting")), 0, 1);
            dummy++;
        }
        else if (dummy <= 3) {
            print_lcd(".", 1, 0, 0);
            dummy++;
        }
        else if (dummy > 3) {
            dummy = 0;
        }
        else {
            dummy++;
        }

        Fl::repeat_timeout(0.25, &print_connecting_timeout);
    }
    else {
        dummy = 0;
    }
}

void show_vu_tabs(void)
{
    fl_g->vu_tabs->show();
    fl_g->label_volume->hide();
}
void hide_vu_tabs(void)
{
    fl_g->vu_tabs->hide();
    fl_g->label_volume->show();
}

static int g_stream_blink_timer_active = 0;

static void stream_button_blink_timer(void *)
{
    if (fl_g == NULL || fl_g->button_connect == NULL) {
        g_stream_blink_timer_active = 0;
        return;
    }
    Fl_Stream_Toggle_Button *b = (Fl_Stream_Toggle_Button *)fl_g->button_connect;
    if (b->stream_state() != Fl_Stream_Toggle_Button::STREAM_BTN_RECONNECT) {
        g_stream_blink_timer_active = 0;
        return;
    }
    b->stream_blink_tick();
    Fl::repeat_timeout(1.0, stream_button_blink_timer);
}

static void set_stream_button_state(int state)
{
    if (fl_g == NULL || fl_g->button_connect == NULL) {
        return;
    }
    Fl_Stream_Toggle_Button *b = (Fl_Stream_Toggle_Button *)fl_g->button_connect;
    b->set_stream_state(state);
    if (state == Fl_Stream_Toggle_Button::STREAM_BTN_RECONNECT) {
        if (!g_stream_blink_timer_active) {
            g_stream_blink_timer_active = 1;
            Fl::add_timeout(1.0, stream_button_blink_timer);
        }
    }
}

void stream_button_show_state(int state)
{
    set_stream_button_state(state);
}

void button_stream_toggle_cb(void)
{
    if (stream_ui_locked()) {
        button_disconnect_cb(true);
    }
    else {
        button_connect_cb();
    }
}

void button_connect_cb(void)
{
    char text_buf[256];
    int codec_samplerate = 0;

    if (connected || try_to_connect) {
        goto not_connected;
    }
    if (reconnect_pending) {
        /* A pending delayed reconnect is now starting immediately. */
        Fl::remove_timeout(&reconnect_timer);
        reconnect_pending = 0;
    }

    if (cfg.main.num_of_srv < 1) {
        print_info(_("Error: No server entry found.\nPlease add a server in the settings-window."), 1);
        goto not_connected;
    }

    if (!strcmp(cfg.audio.codec, "wav") && !cfg.wav_codec_stream.enable_experimental_streaming) {
        print_info(_("Error: WAV streaming is disabled"), 1);
        goto not_connected;
    }

    if (cfg.srv[cfg.selected_srv]->type == SHOUTCAST) {
        if ((!strcmp(cfg.audio.codec, "ogg")) || (!strcmp(cfg.audio.codec, "opus"))) {
            snprintf(text_buf, sizeof(text_buf), _("Warning: %s is not supported by every Shoutcast version"), cfg.audio.codec);
            print_info(text_buf, 1);
        }
        if (!strcmp(cfg.audio.codec, "flac")) {
            print_info(_("Error: FLAC is not supported by ShoutCast"), 1);
            goto not_connected;
        }
        if (!strcmp(cfg.audio.codec, "wav")) {
            print_info(_("Error: WAV live streaming is only supported by Icecast"), 1);
            goto not_connected;
        }
    }

    if (cfg.srv[cfg.selected_srv]->type == RADIOCO) {
        if ((strcmp(cfg.audio.codec, "mp3")) && (strcmp(cfg.audio.codec, "aac"))) {
            snprintf(text_buf, sizeof(text_buf), _("Error: Radio.co supports only mp3 and aac"));
            print_info(text_buf, 1);
            goto not_connected;
        }
    }

    if (cfg.srv[cfg.selected_srv]->type == WEBRTC) {
        if (strcmp(cfg.audio.codec, "opus")) {
            snprintf(text_buf, sizeof(text_buf), _("Error: WebRTC only supports opus"));
            print_info(text_buf, 1);
            return;
        }
    }

    if (cfg.srv[cfg.selected_srv]->type == WEBRTC) {
        snprintf(text_buf, sizeof(text_buf), _("Connecting to %s via %s ..."), cfg.srv[cfg.selected_srv]->webrtc_whip, cfg.srv[cfg.selected_srv]->webrtc_ice);
    }
    else if (cfg.srv[cfg.selected_srv]->type == ICECAST) {
        snprintf(text_buf, sizeof(text_buf), _("Connecting to %s:%u ..."), cfg.srv[cfg.selected_srv]->addr, cfg.srv[cfg.selected_srv]->port);
    }
    else {
        snprintf(text_buf, sizeof(text_buf), _("Connecting to %s:%u (%u) ..."), cfg.srv[cfg.selected_srv]->addr, cfg.srv[cfg.selected_srv]->port + 1,
                 cfg.srv[cfg.selected_srv]->port);
    }

    print_info(text_buf, 0);

    // Clear libsamplerate state
    snd_reset_samplerate_conv(SND_STREAM);

    try_to_connect = 1;
    set_stream_button_state(Fl_Stream_Toggle_Button::STREAM_BTN_RECONNECT);
    if (pthread_create(&pt_connect_detached, NULL, connect_thread, NULL) != 0) {
        print_info("Fatal error: Could not launch connect thread. Please restart BUTT", 1);
        try_to_connect = 0;
        goto not_connected;
    }
    Fl::add_timeout(0, &print_connecting_timeout);
    sync_stream_ui_lock();

    while (try_to_connect) {
        if (ask_user == 1) {
            ask_user_ask();
            ask_user = 0;
        }

        usleep(10000); // 10 ms
        Fl::wait(0);   // update gui and parse user events
    }

    if (!connected) {
        goto not_connected;
    }
    reconnect_pending = 0;

    /* Pick the live container (classic Ogg vs fMP4/CMAF vs WebM) from the
       configured streaming protocols before header/encoder setup. */
    sync_stream_container_from_cfg();

    // we have to make sure that the first audio data
    // the server sees are the ogg headers
    if (!strcmp(cfg.audio.codec, "ogg")) {
        vorbis_stream.header_written = 0;
        vorbis_enc_write_header(&vorbis_stream);
        codec_samplerate = vorbis_enc_get_samplerate(&vorbis_stream);
    }

    if (!strcmp(cfg.audio.codec, "opus")) {
        opus_enc_write_header(&opus_stream);
        codec_samplerate = opus_enc_get_samplerate(&opus_stream);
    }

    // Reset the internal flac frame counter to zero to
    // make sure that the header is sent to the server upon next connect
    if (!strcmp(cfg.audio.codec, "flac")) {
        flac_enc_reinit(&flac_stream);
        codec_samplerate = flac_enc_get_samplerate(&flac_stream);
    }

    if (!strcmp(cfg.audio.codec, "mp3")) {
        codec_samplerate = lame_enc_get_samplerate(&lame_stream);
    }

    if (!strcmp(cfg.audio.codec, "wav")) {
        codec_samplerate = snd_get_stream_samplerate();
    }

#ifdef HAVE_LIBFDK_AAC
    if (!strcmp(cfg.audio.codec, "aac")) {
        /* A new PUT/SOURCE connection (manual restart or automatic reconnect)
           needs its own fMP4 init segment (ftyp+moov) at the start of the
           body. The AAC encoder builds it only once at init, so queue a fresh
           one before the streaming thread starts sending fragments again. */
        if (aac_enc_stream_begin(&aac_stream) != 0) {
            print_info("AAC: fMP4 init segment could not be rebuilt, reinitializing encoder", 1);
            sync_aac_stream_from_cfg();
            aac_enc_reinit(&aac_stream);
        }
        codec_samplerate = aac_enc_get_samplerate(&aac_stream);
    }
#endif

    char bitrate_str[32];
    if (strcmp(cfg.audio.codec, "flac") == 0) {
        snprintf(bitrate_str, sizeof(bitrate_str), "-");
    }
    else if (strcmp(cfg.audio.codec, "wav") == 0) {
        int wav_bits = cfg.wav_codec_stream.float32 ? 32 : cfg.wav_codec_stream.bit_depth;
        long long wav_kbps = ((long long)codec_samplerate * cfg.audio.channel * wav_bits + 500) / 1000;
        snprintf(bitrate_str, sizeof(bitrate_str), "%lldkbps (PCM)", wav_kbps);
    }
    else {
        snprintf(bitrate_str, sizeof(bitrate_str), "%dkbps", cfg.audio.bitrate);
    }

    char server_type[32];
    switch (cfg.srv[cfg.selected_srv]->type) {
    case ICECAST:
        snprintf(server_type, sizeof(server_type), "Icecast");
        break;
    case SHOUTCAST:
        snprintf(server_type, sizeof(server_type), "Shoutcast");
        break;
    case RADIOCO:
        snprintf(server_type, sizeof(server_type), "Radio.co");
        break;
    case WEBRTC:
        snprintf(server_type, sizeof(server_type), "WebRTC");
        break;
    default:
        snprintf(server_type, sizeof(server_type), "Unknown");
        break;
    }

    char samplerate_text[32];
    if (cfg.audio.samplerate == codec_samplerate) {
        snprintf(samplerate_text, sizeof(samplerate_text), "%dHz", cfg.audio.samplerate);
    }
    else {
        snprintf(samplerate_text, sizeof(samplerate_text), "%dHz -> %dHz", cfg.audio.samplerate, codec_samplerate);
    }

    print_info(_("Connection established"), 0);
    snprintf(text_buf, sizeof(text_buf),
             "Settings:\n"
             "Type:\t\t%s\n"
             "Codec:\t\t%s\n"
             "Bitrate:\t%s\n"
             "Samplerate:\t%s\n",
             server_type, cfg.audio.codec, bitrate_str, samplerate_text);

    if (cfg.srv[cfg.selected_srv]->type == ICECAST) {
        snprintf(text_buf + strlen(text_buf), sizeof(text_buf) - strlen(text_buf),
                 "Mountpoint:\t%s\n"
                 "User:\t\t%s\n"
                 "SSL/TLS:\t%s\n",
                 cfg.srv[cfg.selected_srv]->mount, cfg.srv[cfg.selected_srv]->usr, cfg.srv[cfg.selected_srv]->tls == 0 ? _("no") : _("yes"));
    }
    snprintf(text_buf + strlen(text_buf), sizeof(text_buf) - strlen(text_buf), _("Device 1:\t%s\n"), cfg.audio.dev_name);
    snprintf(text_buf + strlen(text_buf), sizeof(text_buf) - strlen(text_buf), _("Device 2:\t%s\n"), cfg.audio.dev2_name);
    print_info(text_buf, 0);

    static int called_from_connect_cb = 1;
    if (!cfg.main.song_update && !cfg.main.app_update) {
        Fl::add_timeout(cfg.main.song_delay, &update_song, &called_from_connect_cb);
    }

    deactivate_stream_ui_elements();

    pa_new_frames = 0;

    // Just in case the record routine started a check_time timeout
    // already
    static int reset = 1;
    Fl::remove_timeout(&display_info_timer);
    Fl::add_timeout(0.1, &display_info_timer, &reset);

    Fl::remove_timeout(&is_connected_timer);
    Fl::add_timeout(0.5, &is_connected_timer);

    if (cfg.main.song_update_url_active) {
        Fl::remove_timeout(&song_url_timer);
        Fl::add_timeout(cfg.main.song_update_url_interval, &song_url_timer);
    }

    if (cfg.gui.show_listeners) {
        Fl::remove_timeout(&request_listener_count_timer);
        Fl::add_timeout(0.5, &request_listener_count_timer, &reset);
    }

    if (cfg.main.song_update) {
        Fl::remove_timeout(&songfile_timer);
        Fl::add_timeout(0.5, &songfile_timer, &reset);
    }

    if (cfg.main.app_update) {
        current_track_app = getCurrentTrackFunctionFromId(cfg.main.app_update_service);
        Fl::remove_timeout(&app_timer);
        Fl::add_timeout(0.5, &app_timer, &reset);
    }

    reset_stream_silence_detection_timer();

    snd_start_streaming_thread();

    if (cfg.rec.start_rec && !recording) {
        button_record_cb(false);
    }

    if (strlen(cfg.gui.window_title) == 0) {
        snprintf(text_buf, sizeof(text_buf), _("Connected to: %s"), cfg.srv[cfg.selected_srv]->name);
        fl_g->window_main->label(text_buf);
    }

    set_stream_button_state(Fl_Stream_Toggle_Button::STREAM_BTN_ACTIVE);

    display_info = cfg.gui.default_stream_info;

#ifdef WIN32
    if (tray_agent_is_running(NULL) == 1) {
        tray_agent_send_cmd(TA_CONNECT_STATE);
    }
#endif

    return;

not_connected:
    if (!connected && !try_to_connect) {
        reconnect_pending = 0;
        set_stream_button_state(Fl_Stream_Toggle_Button::STREAM_BTN_OFF);
    }
    sync_stream_ui_lock();
    reset_stream_signal_detection_timer();
    return;
}

void button_cfg_cb(void)
{
    help_secret_click_reset();
    if (fl_g->window_cfg->shown()) {
        fl_g->window_cfg->hide();
        Fl::remove_timeout(&cfg_win_pos_timer);
    }
    else {
        int px = fl_g->window_main->x() + fl_g->window_main->w();
        int py = fl_g->window_main->y();
        int wsx = 0, wsy = 0, wsw = 0, wsh = 0;
        Fl::screen_work_area(wsx, wsy, wsw, wsh, Fl::screen_num(fl_g->window_main->x(), fl_g->window_main->y()));
        if (wsw > 0 && px + 430 > wsx + wsw) {
            px = fl_g->window_main->x() - 430;
        }
        place_window_on_screen(fl_g->window_cfg, px, py, 430, 520, 680);
        fl_g->window_cfg->show();
        fill_cfg_widgets();

        if (cfg.gui.attach) {
            Fl::add_timeout(0.1, &cfg_win_pos_timer);
        }
    }
}

void button_mixer_cb(void)
{
    if (fl_g->window_mixer->shown()) {
        fl_g->window_mixer->hide();
    }
    else {
        int px = fl_g->window_main->x() - fl_g->window_mixer->w();
        if (px < 0) px = fl_g->window_main->x() + fl_g->window_main->w();
        place_window_on_screen(fl_g->window_mixer, px, fl_g->window_main->y(), 430, 400, 450);
        fl_g->window_mixer->show();
    }
}

static void open_advanced_dialog(Fl_Window *owner)
{
    if (fl_g == NULL || fl_g->window_advanced == NULL)
        return;
    Fl_Window *base = (owner != NULL && owner->shown()) ? owner : fl_g->window_mixer;
    if (base == NULL)
        base = fl_g->window_main;
    int px = base->x() + (base->w() - fl_g->window_advanced->w()) / 2;
    int py = base->y() + (base->h() - fl_g->window_advanced->h()) / 2;
    place_window_on_screen(fl_g->window_advanced, px, py, 360, 180, 260);
    fl_g->window_advanced->show();
    fl_g->window_advanced->redraw();
}

static int help_secret_click_count = 0;

void help_secret_click_reset(void)
{
    help_secret_click_count = 0;
}

int help_secret_click_event(void)
{
    if (fl_g == NULL || fl_g->window_cfg == NULL || !fl_g->window_cfg->shown() ||
        fl_g->group_cfg_help == NULL || !fl_g->group_cfg_help->visible())
        return 0;
    int need = FL_SHIFT | FL_CTRL | FL_ALT;
    int mods_live = (Fl::get_key(FL_Shift_L) || Fl::get_key(FL_Shift_R)) &&
                    (Fl::get_key(FL_Control_L) || Fl::get_key(FL_Control_R)) &&
                    (Fl::get_key(FL_Alt_L) || Fl::get_key(FL_Alt_R));
#ifdef WIN32
    if (!mods_live) {
        mods_live = (GetAsyncKeyState(VK_SHIFT) & 0x8000) &&
                    (GetAsyncKeyState(VK_CONTROL) & 0x8000) &&
                    (GetAsyncKeyState(VK_MENU) & 0x8000);
    }
#endif
    if ((Fl::event_state() & need) != need && !mods_live)
        return 0;
    help_secret_click_count++;
    if (help_secret_click_count >= 10) {
        help_secret_click_count = 0;
        open_advanced_dialog(fl_g->window_cfg);
    }
    return 1;
}

// add new server
void button_add_srv_add_cb(void)
{
    int i, j, k;
    int server_exists;

#ifdef WITH_RADIOCO
    if (fl_g->radio_add_srv_radioco->value()) {
        if (fl_g->browser_add_srv_station_list->nchecked() == 0) {
            return;
        }

        radioco_stations_t stations;
        radioco_get_station_list(&stations);
        for (i = 0; i < stations.num_of_stations; i++) {
            if (fl_g->browser_add_srv_station_list->checked(i + 1) == 0) {
                continue;
            }

            server_exists = 0;
            // check if the name already exists
            for (j = 0; j < cfg.main.num_of_srv; j++) {
                if (!strcmp(stations.name[i], cfg.srv[j]->name)) {
                    server_exists = 1;
                    break;
                }
            }
            if (server_exists == 1) {
                // Update server credentials
                cfg.srv[j]->addr = (char *)realloc(cfg.srv[j]->addr, strlen(stations.host[i]) + 1);
                strcpy(cfg.srv[j]->addr, stations.host[i]);

                cfg.srv[j]->pwd = (char *)realloc(cfg.srv[j]->pwd, strlen(stations.password[i]) + 1);
                strcpy(cfg.srv[j]->pwd, stations.password[i]);

                cfg.srv[j]->port = stations.port[i];
                continue;
            }

            k = cfg.main.num_of_srv;
            cfg.main.num_of_srv++;

            cfg.srv = (server_t **)realloc(cfg.srv, cfg.main.num_of_srv * sizeof(server_t *));
            cfg.srv[k] = (server_t *)malloc(sizeof(server_t));
            memset(cfg.srv[k], 0, sizeof(server_t));

            cfg.srv[k]->name = (char *)malloc(strlen(stations.name[i]) + 1);
            strcpy(cfg.srv[k]->name, stations.name[i]);
            strrpl(&cfg.srv[k]->name, (char *)"[", (char *)"", MODE_ALL);
            strrpl(&cfg.srv[k]->name, (char *)"]", (char *)"", MODE_ALL);
            strrpl(&cfg.srv[k]->name, (char *)"/", (char *)"", MODE_ALL);
            strrpl(&cfg.srv[k]->name, (char *)"\\", (char *)"", MODE_ALL);
            strrpl(&cfg.srv[k]->name, (char *)";", (char *)"", MODE_ALL);

            cfg.srv[k]->addr = (char *)malloc(strlen(stations.host[i]) + 1);
            strcpy(cfg.srv[k]->addr, stations.host[i]);

            cfg.srv[k]->pwd = (char *)malloc(strlen(stations.password[i]) + 1);
            strcpy(cfg.srv[k]->pwd, stations.password[i]);

            cfg.srv[k]->port = stations.port[i];
            cfg.srv[k]->type = RADIOCO;

            if (cfg.main.num_of_srv > 1) {
                cfg.main.srv_ent = (char *)realloc(cfg.main.srv_ent, strlen(cfg.main.srv_ent) + strlen(cfg.srv[k]->name) + 2);
                sprintf(cfg.main.srv_ent + strlen(cfg.main.srv_ent), ";%s", cfg.srv[k]->name);
                cfg.main.srv = (char *)realloc(cfg.main.srv, strlen(cfg.srv[k]->name) + 1);
            }
            else {
                cfg.main.srv_ent = (char *)malloc(strlen(cfg.srv[k]->name) + 1);
                sprintf(cfg.main.srv_ent, "%s", cfg.srv[k]->name);
                cfg.main.srv = (char *)malloc(strlen(cfg.srv[k]->name) + 1);
            }

            fl_g->choice_cfg_act_srv->add(cfg.srv[k]->name);
            fl_g->choice_cfg_act_srv->redraw();
            strcpy(cfg.main.srv, cfg.srv[k]->name);
            fl_g->choice_cfg_act_srv->value(k);
        }

        // Activate del and edit buttons
        fl_g->button_cfg_edit_srv->activate();
        fl_g->button_cfg_del_srv->activate();

        fl_g->choice_cfg_act_srv->activate();

        // make last added server the active server
        choice_cfg_act_srv_cb();

        fl_g->browser_add_srv_station_list->clear();

        fl_g->window_add_srv->hide();

        return;
    }
#endif

    // figure out current server type
    int server_type;
    if (fl_g->radio_add_srv_shoutcast->value()) {
        server_type = SHOUTCAST;
    }
    if (fl_g->radio_add_srv_icecast->value()) {
        server_type = ICECAST;
    }
    if (fl_g->radio_add_srv_webrtc->value()) {
        server_type = WEBRTC;
    }

    // error checking
    const char *listener_url = fl_g->input_add_srv_listener_url->value();
    if (strlen(listener_url) > 0) {
        if (strncmp(listener_url, "http://", strlen("http://")) != 0 && strncmp(listener_url, "https://", strlen("https://")) != 0) {
            fl_alert(_("The custom listener URL must start with http:// or https://"));
            return;
        }
    }

    if (server_type == ICECAST) {
        if (strlen(fl_g->input_add_srv_mount->value()) == 0) {
            fl_alert(_("No mountpoint specified\nSetting mountpoint to \"stream\""));
            fl_g->input_add_srv_mount->value("stream");
        }
        if (strlen(fl_g->input_add_srv_usr->value()) == 0) {
            fl_alert(_("No user specified\nSetting user to \"source\""));
            fl_g->input_add_srv_usr->value("source");
        }
    }

    if (strlen(listener_url) > 0) {
        if (strstr(listener_url, "/status-json.xsl") == NULL && strstr(listener_url, "/7.xsl") == NULL && //
            strstr(listener_url, "/stats?sid") == NULL && strstr(listener_url, "/7.html") == NULL) {
            fl_alert(_("Unsupported listener URL.\nThe listener URL must end with status-json.xsl, 7.xsl, 7.html or contain stats?sid"));
            return;
        }
    }

    if (strlen(fl_g->input_add_srv_name->value()) == 0) {
        fl_alert(_("No name specified"));
        return;
    }
    if (cfg.main.srv_ent != NULL) {
        if (strlen(fl_g->input_add_srv_name->value()) + strlen(cfg.main.srv_ent) > 100000) {
            fl_alert(_("The number of characters of all your server names exeeds 100000\n"
                       "Please reduce the number of characters of each server name"));
            return;
        }
    }
    if (strpbrk(fl_g->input_add_srv_name->value(), "[];\\/\n\r") != NULL) {
        fl_alert(_("Newline characters and [];/\\ are not allowed within the server name"));
        return;
    }
    if (server_type != WEBRTC) {
        if (strlen(fl_g->input_add_srv_addr->value()) == 0) {
            fl_alert(_("No address specified"));
            return;
        }
        if (strlen(fl_g->input_add_srv_pwd->value()) == 0) {
            fl_alert(_("No password specified"));
            return;
        }
        if (strlen(fl_g->input_add_srv_port->value()) == 0) {
            fl_alert(_("No port specified"));
            return;
        }
        else if ((atoi(fl_g->input_add_srv_port->value()) > 65535) || (atoi(fl_g->input_add_srv_port->value()) < 1)) {
            fl_alert(_("Invalid port number\nThe port number must be between 1 and 65535"));
            return;
        }
    }
    if (server_type == WEBRTC) {
        // TODO: validate that the ICE server URL is a valid format for rtcCreatePeerConnection() in libdatachannel
        if (strlen(fl_g->input_webrtc_whip_url->value()) == 0) {
            fl_alert(_("No WHIP URL specified"));
            return;
        }
        // TODO: validate that the WHIP URL is in valid URL format
    }

    // check if the name already exists
    for (i = 0; i < cfg.main.num_of_srv; i++) {
        if (!strcmp(fl_g->input_add_srv_name->value(), cfg.srv[i]->name)) {
            fl_alert(_("Server name already exist!"));
            return;
        }
    }

    i = cfg.main.num_of_srv;
    cfg.main.num_of_srv++;

    cfg.srv = (server_t **)realloc(cfg.srv, cfg.main.num_of_srv * sizeof(server_t *));
    cfg.srv[i] = (server_t *)malloc(sizeof(server_t));
    memset(cfg.srv[i], 0, sizeof(server_t));

    cfg.srv[i]->name = (char *)malloc(strlen(fl_g->input_add_srv_name->value()) + 1);
    strcpy(cfg.srv[i]->name, fl_g->input_add_srv_name->value());

    cfg.srv[i]->type = server_type;
    if (server_type != WEBRTC) {
        cfg.srv[i]->addr = (char *)malloc(strlen(fl_g->input_add_srv_addr->value()) + 1);
        strcpy(cfg.srv[i]->addr, fl_g->input_add_srv_addr->value());

        // strip leading http:// from addr
        strrpl(&cfg.srv[i]->addr, (char *)"http://", (char *)"", MODE_ALL);
        strrpl(&cfg.srv[i]->addr, (char *)"https://", (char *)"", MODE_ALL);

        cfg.srv[i]->pwd = (char *)malloc(strlen(fl_g->input_add_srv_pwd->value()) + 1);
        strcpy(cfg.srv[i]->pwd, fl_g->input_add_srv_pwd->value());

        cfg.srv[i]->port = atoi(fl_g->input_add_srv_port->value());

        if (strlen(fl_g->input_add_srv_listener_url->value()) > 0) {
            cfg.srv[i]->custom_listener_url = (char *)malloc(strlen(fl_g->input_add_srv_listener_url->value()) + 1);
            strcpy(cfg.srv[i]->custom_listener_url, fl_g->input_add_srv_listener_url->value());
        }

        if (strlen(fl_g->input_add_srv_listener_mount->value()) > 0) {
            cfg.srv[i]->custom_listener_mount = (char *)malloc(strlen(fl_g->input_add_srv_listener_mount->value()) + 1);
            strcpy(cfg.srv[i]->custom_listener_mount, fl_g->input_add_srv_listener_mount->value());
        }
    }
    else { // WEBRTC
        if (strlen(fl_g->input_webrtc_icesrv_url->value()) > 0) {
            cfg.srv[i]->webrtc_ice = (char *)malloc(strlen(fl_g->input_webrtc_icesrv_url->value()) + 1);
            strcpy(cfg.srv[i]->webrtc_ice, fl_g->input_webrtc_icesrv_url->value());
        }

        cfg.srv[i]->webrtc_whip = (char *)malloc(strlen(fl_g->input_webrtc_whip_url->value()) + 1);
        strcpy(cfg.srv[i]->webrtc_whip, fl_g->input_webrtc_whip_url->value());

        if (strlen(fl_g->input_webrtc_auth_token->value()) > 0) {
            cfg.srv[i]->webrtc_auth = (char *)malloc(strlen(fl_g->input_webrtc_auth_token->value()) + 1);
            strcpy(cfg.srv[i]->webrtc_auth, fl_g->input_webrtc_auth_token->value());
        }
    }

    if (server_type == ICECAST) {
        cfg.srv[i]->mount = (char *)malloc(strlen(fl_g->input_add_srv_mount->value()) + 1);
        strcpy(cfg.srv[i]->mount, fl_g->input_add_srv_mount->value());

        cfg.srv[i]->usr = (char *)malloc(strlen(fl_g->input_add_srv_usr->value()) + 1);
        strcpy(cfg.srv[i]->usr, fl_g->input_add_srv_usr->value());

        cfg.srv[i]->icecast_protocol = fl_g->check_add_srv_protocol->value();
    }

    cfg.srv[i]->tls = fl_g->check_add_srv_tls->value();

    if (cfg.main.num_of_srv > 1) {
        cfg.main.srv_ent = (char *)realloc(cfg.main.srv_ent, strlen(cfg.main.srv_ent) + strlen(cfg.srv[i]->name) + 2);
        sprintf(cfg.main.srv_ent + strlen(cfg.main.srv_ent), ";%s", cfg.srv[i]->name);
        cfg.main.srv = (char *)realloc(cfg.main.srv, strlen(cfg.srv[i]->name) + 1);
    }
    else {
        cfg.main.srv_ent = (char *)malloc(strlen(cfg.srv[i]->name) + 1);
        sprintf(cfg.main.srv_ent, "%s", cfg.srv[i]->name);
        cfg.main.srv = (char *)malloc(strlen(cfg.srv[i]->name) + 1);
    }
    strcpy(cfg.main.srv, cfg.srv[i]->name);

    // reset the input fields and hide the window
    fl_g->input_add_srv_name->value("");
    fl_g->input_add_srv_addr->value("");
    fl_g->input_add_srv_port->value("");
    fl_g->input_add_srv_pwd->value("");
    fl_g->input_add_srv_mount->value("");
    fl_g->input_add_srv_usr->value("");
    fl_g->window_add_srv->hide();
    fl_g->check_add_srv_tls->value(0);
    fl_g->check_add_srv_protocol->value(ICECAST_PROTOCOL_PUT);
    fl_g->input_webrtc_icesrv_url->value("");
    fl_g->input_webrtc_whip_url->value("");
    fl_g->input_webrtc_auth_token->value("");
    fl_g->input_add_srv_listener_url->value("");
    fl_g->input_add_srv_listener_mount->value("");

    fl_g->choice_cfg_act_srv->add(cfg.srv[i]->name);
    fl_g->choice_cfg_act_srv->redraw();

    // Activate del and edit buttons
    fl_g->button_cfg_edit_srv->activate();
    fl_g->button_cfg_del_srv->activate();

    fl_g->choice_cfg_act_srv->activate();

    // make added server the active server
    fl_g->choice_cfg_act_srv->value(i);
    choice_cfg_act_srv_cb();
}

void button_cfg_del_srv_cb(void)
{
    int i;
    int diff;

    if (cfg.main.num_of_srv == 0) {
        return;
    }

    if (cfg.srv[cfg.selected_srv]->name != NULL) {
        free(cfg.srv[cfg.selected_srv]->name);
    }

    if (cfg.srv[cfg.selected_srv]->addr != NULL) {
        free(cfg.srv[cfg.selected_srv]->addr);
    }

    diff = cfg.main.num_of_srv - 1 - cfg.selected_srv;
    for (i = 0; i < diff; i++) {
        memcpy(cfg.srv[cfg.selected_srv + i], cfg.srv[cfg.selected_srv + i + 1], sizeof(server_t));
    }

    free(cfg.srv[cfg.main.num_of_srv - 1]);

    cfg.main.num_of_srv--;

    // rearrange the string that contains all server names
    memset(cfg.main.srv_ent, 0, strlen(cfg.main.srv_ent));
    for (i = 0; i < (int)cfg.main.num_of_srv; i++) {
        strcat(cfg.main.srv_ent, cfg.srv[i]->name);

        // the last entry doesn't have a trailing seperator ";"
        if (i < (int)cfg.main.num_of_srv - 1) {
            strcat(cfg.main.srv_ent, ";");
        }
    }

    fl_g->choice_cfg_act_srv->remove(cfg.selected_srv);
    fl_g->choice_cfg_act_srv->redraw(); // Yes we need this :-(

    if (cfg.main.num_of_srv == 0) {
        fl_g->button_cfg_edit_srv->deactivate();
        fl_g->button_cfg_del_srv->deactivate();
        fl_g->choice_cfg_act_srv->deactivate();
        free(cfg.main.srv);
    }

    if (cfg.selected_srv > 0) {
        cfg.selected_srv--;
    }
    else {
        cfg.selected_srv = 0;
    }

    if (cfg.main.num_of_srv > 0) {
        fl_g->choice_cfg_act_srv->value(cfg.selected_srv);
        choice_cfg_act_srv_cb();
    }
}

void button_cfg_del_icy_cb(void)
{
    int i;
    int diff;

    if (cfg.main.num_of_icy == 0) {
        return;
    }

    if (cfg.icy[cfg.selected_icy]->name != NULL) {
        free(cfg.icy[cfg.selected_icy]->name);
    }

    if (cfg.icy[cfg.selected_icy]->genre != NULL) {
        free(cfg.icy[cfg.selected_icy]->genre);
    }

    if (cfg.icy[cfg.selected_icy]->url != NULL) {
        free(cfg.icy[cfg.selected_icy]->url);
    }

    if (cfg.icy[cfg.selected_icy]->irc != NULL) {
        free(cfg.icy[cfg.selected_icy]->irc);
    }

    if (cfg.icy[cfg.selected_icy]->icq != NULL) {
        free(cfg.icy[cfg.selected_icy]->icq);
    }

    if (cfg.icy[cfg.selected_icy]->aim != NULL) {
        free(cfg.icy[cfg.selected_icy]->aim);
    }

    if (cfg.icy[cfg.selected_icy]->pub != NULL) {
        free(cfg.icy[cfg.selected_icy]->pub);
    }

    diff = cfg.main.num_of_icy - 1 - cfg.selected_icy;
    for (i = 0; i < diff; i++) {
        memcpy(cfg.icy[cfg.selected_icy + i], cfg.icy[cfg.selected_icy + i + 1], sizeof(icy_t));
    }

    free(cfg.icy[cfg.main.num_of_icy - 1]);

    cfg.main.num_of_icy--;

    // recreate the string that contains all ICY names
    memset(cfg.main.icy_ent, 0, strlen(cfg.main.icy_ent));
    for (i = 0; i < (int)cfg.main.num_of_icy; i++) {
        strcat(cfg.main.icy_ent, cfg.icy[i]->name);

        // do not add a trailing seperator ";" to the last entry
        if (i < (int)cfg.main.num_of_icy - 1) {
            strcat(cfg.main.icy_ent, ";");
        }
    }

    fl_g->choice_cfg_act_icy->remove(cfg.selected_icy);
    fl_g->choice_cfg_act_icy->redraw();

    if (cfg.main.num_of_icy == 0) {
        fl_g->button_cfg_edit_icy->deactivate();
        fl_g->button_cfg_del_icy->deactivate();
        fl_g->choice_cfg_act_icy->deactivate();
        free(cfg.main.icy);
    }

    if (cfg.selected_icy > 0) {
        cfg.selected_icy--;
    }
    else {
        cfg.selected_icy = 0;
    }

    if (cfg.main.num_of_icy > 0) {
        fl_g->choice_cfg_act_icy->value(cfg.selected_icy);
        choice_cfg_act_icy_cb();
    }
}

void button_disconnect_cb(bool ask)
{
    fl_g->label_current_listeners->hide();

    if (!connected && recording) {
        stop_recording(ask); // true = ask user if recording shall be stopped
    }

    if (connected && recording && cfg.rec.stop_rec) {
        stop_recording(false); // false = do not ask user
    }

    if (!recording) {
        fl_g->lcd->clear();
        fl_g->lcd->print((const uchar *)_("idle"), strlen(_("idle")));
        if (cfg.gui.option04) fl_g->sponsor_logo->hide();
        else fl_g->sponsor_logo->show();
        fl_g->sponsor_logo->redraw();
    }

    // We are not trying to connect anymore
    try_to_connect = 0;
    reconnect_pending = 0;
    disconnect = 1;

    reset_stream_signal_detection_timer();

    activate_stream_ui_elements();

    if (!recording) {
        Fl::remove_timeout(&display_info_timer);
    }
    else {
        display_info = REC_TIME;
    }

    Fl::remove_timeout(&songfile_timer);
    Fl::remove_timeout(&app_timer);
    Fl::remove_timeout(&is_connected_timer);
    Fl::remove_timeout(&reconnect_timer);
    Fl::remove_timeout(&song_url_timer);

    if (connected) {
        Fl::remove_timeout(&stream_silence_timer);

        /* Close the transport first so a worker blocked in send() returns
           immediately; then wait until the streaming thread has exited. */
        if (cfg.srv[cfg.selected_srv]->type == ICECAST) {
            ic_disconnect();
        }
#ifdef HAVE_LIBDATACHANNEL
        else if (cfg.srv[cfg.selected_srv]->type == WEBRTC) {
            webrtc_disconnect();
        }
#endif
        else {
            sc_disconnect();
        }
        snd_stop_streaming_thread();

        if (strlen(cfg.gui.window_title) == 0) {
            fl_g->window_main->label(BUTT_PRODUCT_STRING);
        }

#ifdef WIN32
        if (tray_agent_is_running(NULL) == 1) {
            tray_agent_send_cmd(TA_CONNECT_STATE);
        }
#endif
    }

    set_stream_button_state(Fl_Stream_Toggle_Button::STREAM_BTN_OFF);

    reconnect_pending = 0;
    disconnect = 0;
    sync_stream_ui_lock();
}

bool stop_recording(bool ask)
{
    if (!recording) {
        return false;
    }

    if (ask == true && cfg.rec.confirm_stop) {
        int rc = 0;
        rc = fl_choice(_("stop recording?"), _("No"), _("Yes"), NULL);
        if (rc == 0) // if NO pressed
            return false;
    }

    Fl::remove_timeout(&record_silence_timer);
    snd_stop_recording_thread();

    activate_rec_ui_elements();
    if (!connected) {
        fl_g->lcd->clear();
        fl_g->lcd->print((const uchar *)_("idle"), strlen(_("idle")));
        if (cfg.gui.option04) fl_g->sponsor_logo->hide();
        else fl_g->sponsor_logo->show();
        fl_g->sponsor_logo->redraw();
        Fl::remove_timeout(&display_info_timer);
    }
    else if (display_info == REC_TIME || display_info == REC_DATA) {
        display_info = cfg.gui.default_stream_info;
    }

    reset_record_signal_detection_timer();

    fl_g->button_record->color(FL_BACKGROUND_COLOR);
    fl_g->button_record->redraw();

    return true;
}

void button_record_cb(bool ask)
{
    char mode[4];
    int rc;

    if (recording) {
        stop_recording(true);
        return;
    }

    if (strlen(cfg.rec.filename) == 0) {
        fl_alert(_("No recording filename specified"));
        goto not_recording;
    }

    /* Keep the filename extension in sync with codec and container. */
    test_file_extension();

    if (eval_record_path(0) != 0) {
        goto not_recording;
    }

    // check if the file already exists
    if ((cfg.rec.overwrite_files == false) && (ask == true) && (fl_access(cfg.rec.path, F_OK)) == 0) {
        rc = fl_choice(_("%s already exists!"), _("overwrite"), _("cancel"), _("append"), cfg.rec.path);
        switch (rc) {
        case 0: // overwrite pressed
            strcpy(mode, "wb+");
            break;
        case 1: // cancel pressed
            fl_alert(_("Recording canceled"));
            return;
            break;
        case 2: // append pressed
            strcpy(mode, "ab");
        }
    }
    else { // selected file doesn't exist yet
        strcpy(mode, "wb+");
    }

    /* IMA-ADPCM stores one continuous block stream with fixed block headers;
       appending would require re-reading the last partial block. Overwrite
       instead so the WAV stays valid. */
    if (!strcmp(cfg.rec.codec, "wav") && cfg.wav_codec_rec.codec != 0 && strcmp(mode, "ab") == 0) {
        print_info(_("Appending to compressed WAV files is not supported; overwriting instead"), 1);
        strcpy(mode, "wb+");
    }

    if ((cfg.rec.fd = fl_fopen(cfg.rec.path, mode)) == NULL) {
        fl_alert(_("Could not open:\n%s"), cfg.rec.path);
        goto not_recording;
    }

    timer_init(&rec_timer, 1.0);
    timer_start(&rec_timer);

    // Clear libsamplerate state
    snd_reset_samplerate_conv(SND_REC);

    // Allow the flac codec to access the file pointed to by cfg.rec.fd
    if (!strcmp(cfg.rec.codec, "flac")) {
        flac_enc_init(&flac_rec);
        if (cfg.flac_codec_rec.container == 1 || cfg.flac_codec_rec.container == 2) {
            flac_rec.fmp4 = (cfg.flac_codec_rec.container == 1) ? 1 : 0;
            flac_rec.mkv = (cfg.flac_codec_rec.container == 2) ? 1 : 0;
            if (flac_enc_start_container_file(&flac_rec, cfg.rec.fd, flac_rec.mkv) != 0) {
                print_info(_("Error initializing FLAC recording container"), 1);
            }
        }
        else {
            flac_rec.fmp4 = 0;
            flac_rec.mkv = 0;
            flac_enc_init_FILE(&flac_rec, cfg.rec.fd);
        }
    }

    // User may not change any record related audio settings while recording
    deactivate_rec_ui_elements();

    snd_start_recording_thread();

    if (cfg.rec.split_time > 0) {
        split_recording_file_timer();
    }

    reset_record_silence_detection_timer();
    Fl::remove_timeout(&record_signal_timer);

    if (!connected) {
        display_info = REC_TIME;
        Fl::add_timeout(0.1, &display_info_timer);
    }

    fl_g->button_record->color(fl_rgb_color(255, 75, 75));
    fl_g->button_record->redraw();

    return;

not_recording:
    reset_record_signal_detection_timer();
    return;
}

void button_info_cb()
{
    if (!fl_g->info_visible) {
        // Show info output...

        fl_g->window_main->size_range(430, 276, 2400, 1500);

        if (cfg.gui.window_height > fl_g->info_output->y() + 10) {
            fl_g->window_main->resize(fl_g->window_main->x(), fl_g->window_main->y(), fl_g->window_main->w(), cfg.gui.window_height);
        }
        else {
            fl_g->window_main->resize(fl_g->window_main->x(), fl_g->window_main->y(), fl_g->window_main->w(), fl_g->info_output->y() + 190);
        }
        fl_g->info_output->show();
        fl_g->button_info->label(_("Hide log"));
        if (Fl_Toggle_3D_Button *tb = dynamic_cast<Fl_Toggle_3D_Button *>(fl_g->button_info)) tb->set_pressed(false);
        fl_g->info_visible = 1;
    }
    else {
        // Hide info output...
        /* Keep the gain slider row (-24 dB / +24 dB) visible below the buttons. */
        int compact_h = fl_g->info_output->y() - 4;
        fl_g->window_main->size_range(430, compact_h, 2400, 1500);
        fl_g->info_output->hide();
        fl_g->window_main->resize(fl_g->window_main->x(), fl_g->window_main->y(), fl_g->window_main->w(), compact_h);
        fl_g->button_info->label(_("Show log"));
        if (Fl_Toggle_3D_Button *tb = dynamic_cast<Fl_Toggle_3D_Button *>(fl_g->button_info)) tb->set_pressed(true);
        fl_g->info_visible = 0;
    }
}

void choice_cfg_act_srv_cb(void)
{
    cfg.selected_srv = fl_g->choice_cfg_act_srv->value();

    cfg.main.srv = (char *)realloc(cfg.main.srv, strlen(cfg.srv[cfg.selected_srv]->name) + 1);

    strcpy(cfg.main.srv, cfg.srv[cfg.selected_srv]->name);
}

void choice_cfg_act_icy_cb(void)
{
    cfg.selected_icy = fl_g->choice_cfg_act_icy->value();

    cfg.main.icy = (char *)realloc(cfg.main.icy, strlen(cfg.icy[cfg.selected_icy]->name) + 1);

    strcpy(cfg.main.icy, cfg.icy[cfg.selected_icy]->name);
}

void button_cfg_add_srv_cb(void)
{
    fl_g->window_add_srv->label(_("Add Server"));
    fl_g->radio_add_srv_shoutcast->setonly();
    fl_g->input_add_srv_mount->deactivate();
    fl_g->input_add_srv_usr->deactivate();

    fl_g->check_add_srv_tls->deactivate();
    fl_g->frame_add_srv_tls->deactivate();
    fl_g->button_add_srv_revoke_cert->deactivate();
    fl_g->check_add_srv_protocol->show();
    fl_g->check_add_srv_protocol->deactivate();

    fl_g->input_add_srv_pwd->input_type(FL_SECRET_INPUT);
    fl_g->input_add_srv_pwd->redraw();
    fl_g->button_cfg_show_pw->label(_("Show"));

    fl_g->button_add_srv_save->hide();
    fl_g->button_add_srv_add->show();

    fl_g->window_add_srv->position(fl_g->window_cfg->x(), fl_g->window_cfg->y());
    fl_g->input_add_srv_name->activate();
    fl_g->input_add_srv_name->take_focus();
    fl_g->window_add_srv->show();

    fl_g->radio_add_srv_radioco->activate();

    fl_g->input_add_srv_pwd->show();
    fl_g->input_add_srv_port->show();
    fl_g->input_add_srv_addr->show();
    fl_g->button_cfg_show_pw->show();
    fl_g->input_add_srv_mount->show();
    fl_g->input_add_srv_usr->show();
    fl_g->input_add_srv_listener_url->show();
    fl_g->input_add_srv_listener_mount->show();

    fl_g->browser_add_srv_station_list->hide();
    fl_g->button_add_srv_get_stations->hide();
    fl_g->button_add_srv_select_all->hide();
    fl_g->button_add_srv_deselect_all->hide();

    fl_g->input_webrtc_icesrv_url->hide();
    fl_g->input_webrtc_whip_url->hide();
    fl_g->input_webrtc_auth_token->hide();
}

void button_cfg_edit_srv_cb(void)
{
    char dummy[10];
    int srv;

    if (cfg.main.num_of_srv < 1) {
        return;
    }

    fl_g->window_add_srv->label(_("Edit Server"));

    srv = fl_g->choice_cfg_act_srv->value();

    if (cfg.srv[srv]->type == RADIOCO) {
        fl_message(_("Radio.co stations cannot be edited."));
        return;
    }

    fl_g->input_add_srv_name->value(cfg.srv[srv]->name);
    fl_g->input_add_srv_addr->value(cfg.srv[srv]->addr);

    if (cfg.srv[srv]->custom_listener_url != NULL) {
        fl_g->input_add_srv_listener_url->value(cfg.srv[srv]->custom_listener_url);
    }

    if (cfg.srv[srv]->custom_listener_mount != NULL) {
        fl_g->input_add_srv_listener_mount->value(cfg.srv[srv]->custom_listener_mount);
    }

    if (cfg.srv[srv]->type == SHOUTCAST) {
        fl_g->radio_add_srv_shoutcast->setonly();
        radio_add_srv_shoutcast_cb();
    }
    else if (cfg.srv[srv]->type == ICECAST) {
        fl_g->radio_add_srv_icecast->setonly();
        radio_add_srv_icecast_cb();
    }
    else if (cfg.srv[srv]->type == WEBRTC) {
        fl_g->radio_add_srv_webrtc->setonly();
        radio_add_srv_webrtc_cb();
    }

    snprintf(dummy, 6, "%u", cfg.srv[srv]->port);
    fl_g->input_add_srv_port->value(dummy);
    fl_g->input_add_srv_pwd->value(cfg.srv[srv]->pwd);

    fl_g->input_add_srv_pwd->input_type(FL_SECRET_INPUT);
    fl_g->input_add_srv_pwd->redraw();
    fl_g->button_cfg_show_pw->label(_("Show"));

    fl_g->radio_add_srv_radioco->deactivate();

    if (cfg.srv[srv]->type == SHOUTCAST) {
        fl_g->input_add_srv_mount->value("");
        fl_g->input_add_srv_mount->deactivate();
        fl_g->input_add_srv_usr->value("");
        fl_g->button_add_srv_revoke_cert->deactivate();
    }
    else if (cfg.srv[srv]->type == ICECAST) {
        fl_g->input_add_srv_mount->value(cfg.srv[srv]->mount);
        fl_g->input_add_srv_usr->value(cfg.srv[srv]->usr);

        if ((cfg.srv[srv]->cert_hash != NULL) && (strlen(cfg.srv[srv]->cert_hash) == 64)) {
            fl_g->button_add_srv_revoke_cert->activate();
        }
        else {
            fl_g->button_add_srv_revoke_cert->deactivate();
        }
    }
    else if (cfg.srv[srv]->type == WEBRTC) {
        fl_g->input_add_srv_addr->value("");
        fl_g->input_add_srv_port->value("");
        fl_g->input_add_srv_pwd->value("");
        fl_g->input_add_srv_mount->value("");

        if (cfg.srv[srv]->webrtc_ice != NULL) {
            fl_g->input_webrtc_icesrv_url->value(cfg.srv[srv]->webrtc_ice);
        }

        fl_g->input_webrtc_whip_url->value(cfg.srv[srv]->webrtc_whip);

        if (cfg.srv[srv]->webrtc_auth != NULL) {
            fl_g->input_webrtc_auth_token->value(cfg.srv[srv]->webrtc_auth);
        }
    }

    fl_g->check_add_srv_tls->value(cfg.srv[srv]->tls);
    fl_g->check_add_srv_protocol->value(cfg.srv[srv]->icecast_protocol);

    fl_g->input_add_srv_name->take_focus();

    fl_g->button_add_srv_add->hide();
    fl_g->button_add_srv_save->show();

    fl_g->window_add_srv->position(fl_g->window_cfg->x(), fl_g->window_cfg->y());
    fl_g->window_add_srv->show();
}

void button_cfg_add_icy_cb(void)
{
    fl_g->window_add_icy->label(_("Add Server Infos"));

    fl_g->button_add_icy_save->hide();
    fl_g->button_add_icy_add->show();
    fl_g->window_add_icy->position(fl_g->window_cfg->x(), fl_g->window_cfg->y());

    // give the "name" input field the input focus
    fl_g->input_add_icy_name->take_focus();

    fl_g->window_add_icy->show();
}

void update_song(void *user_data)
{
    int prefix_len = 0;
    int suffix_len = 0;
    char text_buf[512];
    char song_buf[512];
    song_buf[0] = '\0';

    int (*xc_update_song)(char *song_name) = NULL;

    int called_from_connect_cb;
    if (user_data != NULL) {
        called_from_connect_cb = *((int *)user_data);
    }
    else {
        called_from_connect_cb = 0;
    }

    if (!connected || cfg.main.song == NULL) {
        return;
    }

    if (cfg.srv[cfg.selected_srv]->type == WEBRTC) {
        print_info(_("Song update failed: WebRTC does not support song names"), 0);
        return;
    }

    // Make sure that song update is not triggered from different places at the same time
    if (atom_get_int(&is_updating_song) == 1) {
        return;
    }
    atom_set_int(&is_updating_song, 1);

    if (cfg.main.song_prefix != NULL) {
        prefix_len = strlen(cfg.main.song_prefix);
        snprintf(song_buf, sizeof(song_buf), "%s", cfg.main.song_prefix);
    }

    strncat(song_buf, cfg.main.song, sizeof(song_buf) - 1 - prefix_len);

    if (cfg.main.song_suffix != NULL) {
        suffix_len = strlen(cfg.main.song_suffix);
        strncat(song_buf, cfg.main.song_suffix, sizeof(song_buf) - 1 - prefix_len - suffix_len);
    }

    if (!strcmp(cfg.audio.codec, "flac")) {
        if (called_from_connect_cb == 0) {
            flac_update_song_title(&flac_stream, song_buf);
        }
        else {
            flac_set_initial_song_title(&flac_stream, song_buf);
        }
    }

    if (!strcmp(cfg.audio.codec, "opus")) {
        opus_update_song_title(&opus_stream, song_buf);
    }

    if (cfg.srv[cfg.selected_srv]->type == ICECAST) {
        xc_update_song = &ic_update_song;
    }
    else { // if(cfg.srv[cfg.selected_srv]->type == SHOUTCAST)
        xc_update_song = &sc_update_song;
    }

    if (xc_update_song(song_buf) == 0) {
        snprintf(text_buf, sizeof(text_buf), _("Updated songname to:\n%s\n"), song_buf);

        print_info(text_buf, 0);
#ifdef WIN32
        tray_agent_set_song(song_buf);
        tray_agent_send_cmd(TA_SONG_UPDATE);
#endif
    }
    else {
        print_info(_("Updating songname failed"), 1);
    }

    atom_set_int(&is_updating_song, 0);
}

void button_cfg_song_go_cb(void)
{
    cfg.main.song = (char *)realloc(cfg.main.song, strlen(fl_g->input_cfg_song->value()) + 1);
    strcpy(cfg.main.song, fl_g->input_cfg_song->value());

    Fl::add_timeout(cfg.main.song_delay, &update_song);

    // Set focus on the song input field and mark the whole text
    fl_g->input_cfg_song->take_focus();
    fl_g->input_cfg_song->position(0);
    fl_g->input_cfg_song->mark(fl_g->input_cfg_song->maximum_size());
}

void input_cfg_song_cb(void)
{
    if (strlen(fl_g->input_cfg_song->value()) == 0) {
        if (cfg.main.song != NULL) {
            free(cfg.main.song);
        }

        cfg.main.song = NULL;
    }
}

void input_cfg_song_prefix_cb(void)
{
    if (strlen(fl_g->input_cfg_song_prefix->value()) == 0) {
        if (cfg.main.song_prefix != NULL) {
            free(cfg.main.song_prefix);
        }

        cfg.main.song_prefix = NULL;
    }
    else {
        cfg.main.song_prefix = (char *)realloc(cfg.main.song_prefix, strlen(fl_g->input_cfg_song_prefix->value()) + 1);
        strcpy(cfg.main.song_prefix, fl_g->input_cfg_song_prefix->value());
    }
}
void input_cfg_song_suffix_cb(void)
{
    if (strlen(fl_g->input_cfg_song_suffix->value()) == 0) {
        if (cfg.main.song_suffix != NULL) {
            free(cfg.main.song_suffix);
        }

        cfg.main.song_suffix = NULL;
    }
    else {
        cfg.main.song_suffix = (char *)realloc(cfg.main.song_suffix, strlen(fl_g->input_cfg_song_suffix->value()) + 1);
        strcpy(cfg.main.song_suffix, fl_g->input_cfg_song_suffix->value());
    }
}

void input_cfg_buffer_cb(bool print_message)
{
    int ms;
    char text_buf[256];

    ms = fl_g->input_cfg_buffer->value();

    if (ms < 1) {
        return;
    }

    cfg.audio.buffer_ms = ms;
    snd_reopen_streams();

    if (print_message) {
        snprintf(text_buf, sizeof(text_buf), _("Audio buffer has been set to %d ms"), ms);
        print_info(text_buf, 0);
    }
}

void choice_cfg_resample_mode_cb(void)
{
    cfg.audio.resample_mode = fl_g->choice_cfg_resample_mode->value();
    snd_reopen_streams();
    switch (cfg.audio.resample_mode) {
    case SRC_SINC_BEST_QUALITY:
        print_info("Changed resample quality to SINC_BEST_QUALITY", 0);
        break;
    case SRC_SINC_MEDIUM_QUALITY:
        print_info("Changed resample quality to SINC_MEDIUM_QUALITY", 0);
        break;
    case SRC_SINC_FASTEST:
        print_info("Changed resample quality to SINC_FASTEST", 0);
        break;
    case SRC_ZERO_ORDER_HOLD:
        print_info("Changed resample quality to ZERO_ORDER_HOLD", 0);
        break;
    case SRC_LINEAR:
        print_info("Changed resample quality to LINEAR", 0);
        break;
    default:
        break;
    }
}

void radio_add_srv_shoutcast_cb(void)
{
    fl_g->input_add_srv_name->activate();

    fl_g->input_add_srv_pwd->show();
    fl_g->input_add_srv_port->show();
    fl_g->input_add_srv_addr->show();
    fl_g->button_cfg_show_pw->show();

    fl_g->input_add_srv_mount->show();
    fl_g->input_add_srv_usr->show();
    fl_g->input_add_srv_mount->deactivate();
    fl_g->input_add_srv_usr->deactivate();
    fl_g->input_add_srv_listener_url->show();
    fl_g->input_add_srv_listener_mount->show();
    fl_g->input_add_srv_listener_mount->deactivate();
    fl_g->check_add_srv_tls->deactivate();
    fl_g->frame_add_srv_tls->deactivate();
    fl_g->check_add_srv_protocol->show();
    fl_g->check_add_srv_protocol->deactivate();

    fl_g->browser_add_srv_station_list->hide();
    fl_g->button_add_srv_get_stations->hide();
    fl_g->button_add_srv_select_all->hide();
    fl_g->button_add_srv_deselect_all->hide();

    fl_g->input_webrtc_icesrv_url->hide();
    fl_g->input_webrtc_whip_url->hide();
    fl_g->input_webrtc_auth_token->hide();
}

void radio_add_srv_icecast_cb(void)
{
    fl_g->input_add_srv_name->activate();

    fl_g->input_add_srv_pwd->show();
    fl_g->input_add_srv_port->show();
    fl_g->input_add_srv_addr->show();
    fl_g->button_cfg_show_pw->show();
    fl_g->input_add_srv_mount->show();
    fl_g->input_add_srv_usr->show();
    fl_g->input_add_srv_listener_url->show();
    fl_g->input_add_srv_listener_mount->show();
    fl_g->input_add_srv_listener_mount->activate();

    fl_g->input_add_srv_mount->activate();
    fl_g->input_add_srv_usr->activate();

    fl_g->input_add_srv_mount->value("stream");
    fl_g->input_add_srv_usr->value("source");

#ifdef HAVE_LIBSSL
    fl_g->check_add_srv_tls->activate();
    fl_g->frame_add_srv_tls->activate();
#else
    fl_g->check_add_srv_tls->deactivate();
    fl_g->frame_add_srv_tls->deactivate();
#endif

    fl_g->check_add_srv_protocol->show();
    fl_g->check_add_srv_protocol->activate();

    fl_g->browser_add_srv_station_list->hide();
    fl_g->button_add_srv_get_stations->hide();
    fl_g->button_add_srv_select_all->hide();
    fl_g->button_add_srv_deselect_all->hide();

    fl_g->input_webrtc_icesrv_url->hide();
    fl_g->input_webrtc_whip_url->hide();
    fl_g->input_webrtc_auth_token->hide();
}

void radio_add_srv_webrtc_cb(void)
{
    fl_g->input_add_srv_pwd->hide();
    fl_g->input_add_srv_port->hide();
    fl_g->input_add_srv_addr->hide();

    fl_g->input_add_srv_mount->hide();
    fl_g->input_add_srv_usr->hide();
    fl_g->button_cfg_show_pw->hide();

    fl_g->input_add_srv_name->activate();

    fl_g->check_add_srv_tls->deactivate();
    fl_g->frame_add_srv_tls->deactivate();

    fl_g->check_add_srv_protocol->hide();
    fl_g->check_add_srv_protocol->deactivate();

    fl_g->browser_add_srv_station_list->hide();
    fl_g->button_add_srv_get_stations->hide();
    fl_g->button_add_srv_select_all->hide();
    fl_g->button_add_srv_deselect_all->hide();

    fl_g->input_webrtc_icesrv_url->show();
    fl_g->input_webrtc_whip_url->show();
    fl_g->input_webrtc_auth_token->show();

    fl_g->input_add_srv_listener_url->hide();
    fl_g->input_add_srv_listener_mount->hide();
}

void radio_add_srv_radioco_cb(void)
{
    fl_g->input_add_srv_pwd->hide();
    fl_g->input_add_srv_port->hide();
    fl_g->input_add_srv_addr->hide();

    fl_g->input_add_srv_mount->hide();
    fl_g->input_add_srv_usr->hide();
    fl_g->button_cfg_show_pw->hide();

    fl_g->input_add_srv_name->deactivate();

    fl_g->check_add_srv_tls->deactivate();
    fl_g->frame_add_srv_tls->deactivate();

    fl_g->check_add_srv_protocol->deactivate();

    fl_g->browser_add_srv_station_list->show();
    fl_g->button_add_srv_get_stations->show();
    fl_g->button_add_srv_select_all->show();
    fl_g->button_add_srv_deselect_all->show();

    fl_g->input_webrtc_icesrv_url->hide();
    fl_g->input_webrtc_whip_url->hide();
    fl_g->input_webrtc_auth_token->hide();

    fl_g->input_add_srv_listener_url->hide();
    fl_g->input_add_srv_listener_mount->hide();
}

void button_add_srv_get_stations_cb(void)
{
#ifdef WITH_RADIOCO
    if (fl_choice(_("butt will open Radio.co in a new browser window.\n\n"
                    "Login to Radio.co and allow butt access to your account."),
                  _("Cancel"), _("OK"), NULL) == 0) { // Cancel
        return;
    }

    radioco_request_access();

    Fl::add_timeout(1, &wait_for_radioco_timer);
#endif
}

void button_add_srv_select_all_cb(void)
{
    fl_g->browser_add_srv_station_list->check_all();
}
void button_add_srv_deselect_all_cb(void)
{
    fl_g->browser_add_srv_station_list->check_none();
}

void button_add_srv_show_pwd_cb(void)
{
    if (fl_g->input_add_srv_pwd->input_type() == FL_SECRET_INPUT) {
        fl_g->input_add_srv_pwd->input_type(FL_NORMAL_INPUT);
        fl_g->input_add_srv_pwd->redraw();
        fl_g->button_cfg_show_pw->label(_("Hide"));
    }
    else {
        fl_g->input_add_srv_pwd->input_type(FL_SECRET_INPUT);
        fl_g->input_add_srv_pwd->redraw();
        fl_g->button_cfg_show_pw->label(_("Show"));
    }
}

void button_add_srv_revoke_cert_cb(void)
{
    int srv;
    srv = fl_g->choice_cfg_act_srv->value();

    if (cfg.srv[srv]->cert_hash != NULL) {
        free(cfg.srv[srv]->cert_hash);
        cfg.srv[srv]->cert_hash = NULL;
        fl_g->button_add_srv_revoke_cert->deactivate();
    }
    else {
        fl_alert(_("Could not revoke trust for certificate"));
    }
}

// Called if the Save button was pressed after editing a server
void button_add_srv_save_cb(void)
{
    int i;

    if (cfg.main.num_of_srv < 1) {
        return;
    }

    int srv_num = fl_g->choice_cfg_act_srv->value();

    // figure out current server type
    int server_type;
    if (fl_g->radio_add_srv_shoutcast->value()) {
        server_type = SHOUTCAST;
    }
    if (fl_g->radio_add_srv_icecast->value()) {
        server_type = ICECAST;
    }
    if (fl_g->radio_add_srv_webrtc->value()) {
        server_type = WEBRTC;
    }

    // error checking
    const char *listener_url = fl_g->input_add_srv_listener_url->value();
    if (strlen(listener_url) > 0) {
        if (strncmp(listener_url, "http://", strlen("http://")) != 0 && strncmp(listener_url, "https://", strlen("https://")) != 0) {
            fl_alert(_("The custom listener URL must start with http:// or https://"));
            return;
        }
    }

    if (server_type == ICECAST) {
        if (strlen(fl_g->input_add_srv_mount->value()) == 0) {
            fl_alert(_("No mountpoint specified\nSetting mountpoint to \"stream\""));
            fl_g->input_add_srv_mount->value("stream");
        }
        if (strlen(fl_g->input_add_srv_usr->value()) == 0) {
            fl_alert(_("No user specified\nSetting user to \"source\""));
            fl_g->input_add_srv_usr->value("source");
        }
    }

    if (strlen(listener_url) > 0) {
        if (strstr(listener_url, "/status-json.xsl") == NULL && strstr(listener_url, "/7.xsl") == NULL && //
            strstr(listener_url, "/stats?sid") == NULL && strstr(listener_url, "/7.html") == NULL) {
            fl_alert(_("Unsupported listener URL.\nThe listener URL must end with status-json.xsl, 7.xsl, 7.html or contain stats?sid"));
            return;
        }
    }

    if (strlen(fl_g->input_add_srv_name->value()) == 0) {
        fl_alert(_("No name specified"));
        return;
    }
    if (cfg.main.srv_ent != NULL) {
        if (strlen(fl_g->input_add_srv_name->value()) + strlen(cfg.main.srv_ent) > 100000) {
            fl_alert(_("The number of characters of all your server names exeeds 100000\n"
                       "Please reduce the number of characters of each server name"));
            return;
        }
    }
    if (strpbrk(fl_g->input_add_srv_name->value(), "[];\\/\n\r") != NULL) {
        fl_alert(_("Newline characters and [];/\\ are not allowed within the server name"));
        return;
    }
    if (server_type != WEBRTC) {
        if (strlen(fl_g->input_add_srv_addr->value()) == 0) {
            fl_alert(_("No address specified"));
            return;
        }
        if (strlen(fl_g->input_add_srv_pwd->value()) == 0) {
            fl_alert(_("No password specified"));
            return;
        }
        if (strlen(fl_g->input_add_srv_port->value()) == 0) {
            fl_alert(_("No port specified"));
            return;
        }
        else if ((atoi(fl_g->input_add_srv_port->value()) > 65535) || (atoi(fl_g->input_add_srv_port->value()) < 1)) {
            fl_alert(_("Invalid port number\nThe port number must be between 1 and 65535"));
            return;
        }
    }
    if (server_type == WEBRTC) {
        // TODO: validate that the ICE server URL is a valid format for rtcCreatePeerConnection() in libdatachannel
        if (strlen(fl_g->input_webrtc_whip_url->value()) == 0) {
            fl_alert(_("No WHIP URL specified"));
            return;
        }
        // TODO: validate that the WHIP URL is in valid URL format
    }

    // check if the name already exists
    for (i = 0; i < cfg.main.num_of_srv; i++) {
        if (i == srv_num) // don't check name against it self
            continue;
        if (!strcmp(fl_g->input_add_srv_name->value(), cfg.srv[i]->name)) {
            fl_alert(_("Server name already exist!"));
            return;
        }
    }

    // update current server name
    cfg.srv[srv_num]->name = (char *)realloc(cfg.srv[srv_num]->name, sizeof(char) * strlen(fl_g->input_add_srv_name->value()) + 1);

    strcpy(cfg.srv[srv_num]->name, fl_g->input_add_srv_name->value());

    // rewrite the string that contains all server names
    // first get the needed memory space

    int len = 0;
    for (int i = 0; i < cfg.main.num_of_srv; i++) {
        len += strlen(cfg.srv[i]->name) + 1;
    }
    // allocate enough memory
    cfg.main.srv_ent = (char *)realloc(cfg.main.srv_ent, sizeof(char) * len + 1);

    memset(cfg.main.srv_ent, 0, len);
    // now append the server strings
    for (int i = 0; i < cfg.main.num_of_srv; i++) {
        strcat(cfg.main.srv_ent, cfg.srv[i]->name);
        if (i < cfg.main.num_of_srv - 1) {
            strcat(cfg.main.srv_ent, ";");
        }
    }

    // update current server type
    cfg.srv[srv_num]->type = server_type;

    // update current server address
    cfg.srv[srv_num]->addr = (char *)realloc(cfg.srv[srv_num]->addr, sizeof(char) * strlen(fl_g->input_add_srv_addr->value()) + 1);

    strcpy(cfg.srv[srv_num]->addr, fl_g->input_add_srv_addr->value());

    // strip leading http:// from addr
    strrpl(&cfg.srv[srv_num]->addr, (char *)"http://", (char *)"", MODE_ALL);
    strrpl(&cfg.srv[srv_num]->addr, (char *)"https://", (char *)"", MODE_ALL);

    // update current server port
    cfg.srv[srv_num]->port = (unsigned int)atoi(fl_g->input_add_srv_port->value());

    // update current server password
    cfg.srv[srv_num]->pwd = (char *)realloc(cfg.srv[srv_num]->pwd, strlen(fl_g->input_add_srv_pwd->value()) + 1);

    strcpy(cfg.srv[srv_num]->pwd, fl_g->input_add_srv_pwd->value());

    // update current server mountpoint and user
    if (cfg.srv[srv_num]->type == ICECAST) {
        cfg.srv[srv_num]->mount = (char *)realloc(cfg.srv[srv_num]->mount, sizeof(char) * strlen(fl_g->input_add_srv_mount->value()) + 1);
        strcpy(cfg.srv[srv_num]->mount, fl_g->input_add_srv_mount->value());

        cfg.srv[srv_num]->usr = (char *)realloc(cfg.srv[srv_num]->usr, sizeof(char) * strlen(fl_g->input_add_srv_usr->value()) + 1);
        strcpy(cfg.srv[srv_num]->usr, fl_g->input_add_srv_usr->value());

        cfg.srv[srv_num]->icecast_protocol = fl_g->check_add_srv_protocol->value();
    }

    cfg.srv[srv_num]->tls = fl_g->check_add_srv_tls->value();

    // update the current webrtc urls
    if (cfg.srv[srv_num]->type == WEBRTC) {
        cfg.srv[srv_num]->webrtc_ice = (char *)realloc(cfg.srv[srv_num]->webrtc_ice, sizeof(char) * strlen(fl_g->input_webrtc_icesrv_url->value()) + 1);
        strcpy(cfg.srv[srv_num]->webrtc_ice, fl_g->input_webrtc_icesrv_url->value());

        cfg.srv[srv_num]->webrtc_whip = (char *)realloc(cfg.srv[srv_num]->webrtc_whip, sizeof(char) * strlen(fl_g->input_webrtc_whip_url->value()) + 1);
        strcpy(cfg.srv[srv_num]->webrtc_whip, fl_g->input_webrtc_whip_url->value());

        cfg.srv[srv_num]->webrtc_auth = (char *)realloc(cfg.srv[srv_num]->webrtc_auth, sizeof(char) * strlen(fl_g->input_webrtc_auth_token->value()) + 1);
        strcpy(cfg.srv[srv_num]->webrtc_auth, fl_g->input_webrtc_auth_token->value());
    }

    cfg.srv[srv_num]->custom_listener_url =
        (char *)realloc(cfg.srv[srv_num]->custom_listener_url, sizeof(char) * strlen(fl_g->input_add_srv_listener_url->value()) + 1);
    strcpy(cfg.srv[srv_num]->custom_listener_url, fl_g->input_add_srv_listener_url->value());

    cfg.srv[srv_num]->custom_listener_mount =
        (char *)realloc(cfg.srv[srv_num]->custom_listener_mount, sizeof(char) * strlen(fl_g->input_add_srv_listener_mount->value()) + 1);
    strcpy(cfg.srv[srv_num]->custom_listener_mount, fl_g->input_add_srv_listener_mount->value());

    fl_g->choice_cfg_act_srv->replace(srv_num, cfg.srv[srv_num]->name);
    fl_g->choice_cfg_act_srv->redraw();

    // reset the input fields and hide the window
    fl_g->input_add_srv_name->value("");
    fl_g->input_add_srv_addr->value("");
    fl_g->input_add_srv_port->value("");
    fl_g->input_add_srv_pwd->value("");
    fl_g->input_add_srv_mount->value("");
    fl_g->input_add_srv_usr->value("");
    fl_g->check_add_srv_tls->value(0);
    fl_g->input_add_srv_listener_url->value("");
    fl_g->input_add_srv_listener_mount->value("");
    fl_g->check_add_srv_protocol->value(ICECAST_PROTOCOL_PUT);
    fl_g->input_webrtc_icesrv_url->value("");
    fl_g->input_webrtc_whip_url->value("");
    fl_g->input_webrtc_auth_token->value("");

    fl_g->window_add_srv->hide();

    choice_cfg_act_srv_cb();
}

void button_add_icy_save_cb(void)
{
    int i;

    if (cfg.main.num_of_icy < 1) {
        return;
    }

    int icy_num = fl_g->choice_cfg_act_icy->value();
    int len = 0;

    if (strlen(fl_g->input_add_icy_name->value()) == 0) {
        fl_alert(_("No name specified"));
        return;
    }
    if (cfg.main.icy_ent != NULL) {
        if (strlen(fl_g->input_add_icy_name->value()) + strlen(cfg.main.icy_ent) > 100000) {
            fl_alert(_("The number of characters of all your icy names exeeds 100000\n"
                       "Please reduce the number of characters of each icy name"));
            return;
        }
    }
    if (strpbrk(fl_g->input_add_icy_name->value(), "[];\\/\n\r") != NULL) {
        fl_alert(_("Newline characters and [];/\\ are not allowed within the icy name"));
        return;
    }

    // check if the name already exists
    for (i = 0; i < cfg.main.num_of_icy; i++) {
        if (i == icy_num) // don't check name against it self
            continue;
        if (!strcmp(fl_g->input_add_icy_name->value(), cfg.icy[i]->name)) {
            fl_alert(_("Icy name already exist!"));
            return;
        }
    }

    // update current icy name
    cfg.icy[icy_num]->name = (char *)realloc(cfg.icy[icy_num]->name, sizeof(char) * strlen(fl_g->input_add_icy_name->value()) + 1);

    strcpy(cfg.icy[icy_num]->name, fl_g->input_add_icy_name->value());

    // rewrite the string that contains all server names
    // first get the needed memory space
    for (int i = 0; i < cfg.main.num_of_icy; i++)
        len += strlen(cfg.icy[i]->name) + 1;
    // reserve enough memory
    cfg.main.icy_ent = (char *)realloc(cfg.main.icy_ent, sizeof(char) * len + 1);

    memset(cfg.main.icy_ent, 0, len);
    // now append the server strings
    for (int i = 0; i < cfg.main.num_of_icy; i++) {
        strcat(cfg.main.icy_ent, cfg.icy[i]->name);
        if (i < cfg.main.num_of_icy - 1) {
            strcat(cfg.main.icy_ent, ";");
        }
    }

    cfg.icy[icy_num]->desc = (char *)realloc(cfg.icy[icy_num]->desc, strlen(fl_g->input_add_icy_desc->value()) + 1);
    strcpy(cfg.icy[icy_num]->desc, fl_g->input_add_icy_desc->value());

    cfg.icy[icy_num]->genre = (char *)realloc(cfg.icy[icy_num]->genre, strlen(fl_g->input_add_icy_genre->value()) + 1);
    strcpy(cfg.icy[icy_num]->genre, fl_g->input_add_icy_genre->value());

    cfg.icy[icy_num]->url = (char *)realloc(cfg.icy[icy_num]->url, strlen(fl_g->input_add_icy_url->value()) + 1);
    strcpy(cfg.icy[icy_num]->url, fl_g->input_add_icy_url->value());

    cfg.icy[icy_num]->icq = (char *)realloc(cfg.icy[icy_num]->icq, strlen(fl_g->input_add_icy_icq->value()) + 1);
    strcpy(cfg.icy[icy_num]->icq, fl_g->input_add_icy_icq->value());

    cfg.icy[icy_num]->irc = (char *)realloc(cfg.icy[icy_num]->irc, strlen(fl_g->input_add_icy_irc->value()) + 1);
    strcpy(cfg.icy[icy_num]->irc, fl_g->input_add_icy_irc->value());

    cfg.icy[icy_num]->aim = (char *)realloc(cfg.icy[icy_num]->aim, strlen(fl_g->input_add_icy_aim->value()) + 1);
    strcpy(cfg.icy[icy_num]->aim, fl_g->input_add_icy_aim->value());

    sprintf(cfg.icy[icy_num]->pub, "%d", fl_g->check_add_icy_pub->value());

    cfg.icy[icy_num]->expand_variables = fl_g->check_expand_variables->value();

    fl_g->input_add_icy_name->value("");
    fl_g->input_add_icy_desc->value("");
    fl_g->input_add_icy_url->value("");
    fl_g->input_add_icy_genre->value("");
    fl_g->input_add_icy_irc->value("");
    fl_g->input_add_icy_icq->value("");
    fl_g->input_add_icy_aim->value("");
    fl_g->check_add_icy_pub->value(0);
    fl_g->check_expand_variables->value(0);

    fl_g->window_add_icy->hide();

    fl_g->choice_cfg_act_icy->replace(icy_num, cfg.icy[icy_num]->name);
    fl_g->choice_cfg_act_icy->redraw();
    choice_cfg_act_icy_cb();
}

/*
void choice_cfg_edit_srv_cb(void)
{
    char dummy[10];
    int server = fl_g->choice_cfg_edit_srv->value();

    fl_g->input_cfg_addr->value(cfg.srv[server]->addr);

    snprintf(dummy, 6, "%u", cfg.srv[server]->port);
    fl_g->input_cfg_port->value(dummy);
    fl_g->input_cfg_passwd->value(cfg.srv[server]->pwd);

    if(cfg.srv[server]->type == SHOUTCAST) {
        fl_g->input_cfg_mount->value("");
        fl_g->input_cfg_mount->deactivate();
        fl_g->radio_cfg_shoutcast->value(1);
        fl_g->radio_cfg_icecast->value(0);
    }
    else //if(cfg.srv[server]->type == ICECAST)
    {
        fl_g->input_cfg_mount->value(cfg.srv[server]->mount);
        fl_g->input_cfg_mount->activate();
        fl_g->radio_cfg_icecast->value(1);
        fl_g->radio_cfg_shoutcast->value(0);
    }
}
*/

#ifdef HAVE_LIBFDK_AAC
/* The classic AAC container is an explicit option for legacy profiles
   (cfg.aac_codec_stream.classic_fmp4); xHE-AAC / Auto+xHE is always forced
   to fMP4 by aac_stream_classic_fmp4_effective(). */

/* Builds a fresh encoder setup from the current cfg values and checks whether
   the AAC encoder accepts it.  The active encoder object stays untouched. */
static void init_aac_test_enc(aac_enc *enc, int stream)
{
    memset(enc, 0, sizeof(*enc));
    enc->channel = cfg.audio.channel;
    enc->samplerate = stream ? snd_get_stream_samplerate() : snd_get_rec_samplerate();
    enc->state = AAC_READY;

    if (stream) {
        enc->bitrate = cfg.audio.bitrate;
        enc->bitrate_mode = cfg.aac_codec_stream.bitrate_mode;
        enc->profile = cfg.aac_codec_stream.profile;
        enc->afterburner = cfg.aac_codec_stream.afterburner == 0 ? 1 : 0;
        enc->vbr_level = cfg.aac_codec_stream.vbr_level;
        enc->mp4_mode = aac_stream_classic_fmp4_effective();
        enc->live_mp4 = 0;
    }
    else {
        enc->bitrate = cfg.rec.bitrate;
        enc->bitrate_mode = cfg.aac_codec_rec.bitrate_mode;
        enc->profile = cfg.aac_codec_rec.profile;
        enc->afterburner = cfg.aac_codec_rec.afterburner == 0 ? 1 : 0;
        enc->vbr_level = cfg.aac_codec_rec.vbr_level;
        enc->mp4_mode = cfg.rec.mp4_container;
    }
}

static int test_aac_settings(int stream)
{
    aac_enc test_enc;
    int rc;

    init_aac_test_enc(&test_enc, stream);
    rc = aac_enc_init(&test_enc);
    aac_enc_close(&test_enc);
    return rc;
}

static int try_reinit_aac_stream(void)
{
    if (stream_ui_locked()) {
        return 1;
    }
    if (test_aac_settings(1) != 0) {
        return 1;
    }
    aac_enc_close(&aac_stream);
    sync_aac_stream_from_cfg();
    if (aac_enc_init(&aac_stream) != 0) {
        return 1;
    }
    return 0;
}

static int try_reinit_aac_rec(void)
{
    if (recording) {
        return 1;
    }
    if (test_aac_settings(0) != 0) {
        return 1;
    }
    aac_enc_close(&aac_rec);
    sync_aac_rec_from_cfg();
    if (aac_enc_init(&aac_rec) != 0) {
        return 1;
    }
    return 0;
}

static int pick_aac_bitrate_from_choice(Fl_Input_Choice *choice, int current_bitrate, int *new_bitrate)
{
    (void)current_bitrate;
    int v = parse_bitrate_text(choice->value());
    if (v < 8 || v > 2048) {
        return 1;
    }
    *new_bitrate = v;
    return 0;
}
/* Builds a helpful message for an invalid AAC bitrate/profile/channel
   combination.  Returns 1 if a specific hint was produced, 0 for a generic
   fallback hint (always fills msg). */
static int aac_bitrate_invalid_hint(int stream, int bitrate, char *msg, size_t msg_size)
{
    const char *what = stream ? "Stream" : "Record";
    int profile = stream ? cfg.aac_codec_stream.profile : cfg.aac_codec_rec.profile;
    int xhe = aac_profile_is_xhe(profile);
    int mono = (cfg.audio.channel == 1);
    int *bitrates;
    int n;
    int best = 0;
    int best_diff = 0;

    bitrates = NULL;
    n = get_bitrate_list_for_codec(CHOICE_AAC, &bitrates);

    if (bitrate <= 8) {
        if (xhe) {
            snprintf(msg, msg_size,
                     _("%s: 8 kbps is not supported by xHE-AAC.\n"
                       "Use AAC-LC or HE-AAC (stereo; AAC-LC also works in mono).\n"
                       "Next valid xHE-AAC bitrate: %d kbps."),
                     what, mono ? 12 : 16);
        }
        else {
            snprintf(msg, msg_size,
                     _("%s: 8 kbps is not supported by this AAC profile and channel combination.\n"
                       "8 kbps requires AAC-LC (mono or stereo) or HE-AAC in stereo.\n"
                       "Next valid bitrate: %d kbps."),
                     what, mono ? 12 : 16);
        }
        return 1;
    }

    if (xhe) {
        int max_bitrate = mono ? 160 : 384;
        if (bitrate == 12 && !mono) {
            snprintf(msg, msg_size,
                     _("%s: xHE-AAC at 12 kbps requires Mono.\n"
                       "Use 16 kbps in Stereo, or switch the channel mode to Mono."),
                     what);
            return 1;
        }
        if (bitrate > max_bitrate) {
            snprintf(msg, msg_size,
                     _("%s: xHE-AAC supports at most %d kbps in %s (CBR).\n"
                       "Higher values are not xHE-AAC compatible.\n"
                       "Next valid bitrate: %d kbps."),
                     what, max_bitrate, mono ? "Mono" : "Stereo", max_bitrate);
            return 1;
        }
    }

    if (n > 0 && bitrates != NULL) {
        int i;
        best = bitrates[0];
        best_diff = abs(best - bitrate);
        for (i = 1; i < n; i++) {
            int d = abs(bitrates[i] - bitrate);
            if (d < best_diff) {
                best_diff = d;
                best = bitrates[i];
            }
        }
        snprintf(msg, msg_size,
                 _("%s: %d kbps is not supported with %d Hz, %s, this AAC profile and bitrate mode.\n"
                   "Nearest bitrate in the AAC list: %d kbps."),
                 what, bitrate, cfg.audio.samplerate, mono ? "Mono" : "Stereo", best);
        return 0;
    }

    snprintf(msg, msg_size, _("%s: %d kbps is not supported by this AAC configuration."), what, bitrate);
    return 0;
}

static const char *bitrate_codec_display_name(int codec)
{
    switch (codec) {
    case CHOICE_MP3: return "MP3";
    case CHOICE_OGG: return "Vorbis";
    case CHOICE_OPUS: return "Opus";
    case CHOICE_AAC: return "AAC";
    case CHOICE_FLAC: return "FLAC";
    case CHOICE_WAV: return "WAV";
    default: return "codec";
    }
}

static void log_bitrate_failsafe(int requested, int used, int codec)
{
    char buf[384];
    snprintf(buf, sizeof(buf),
             _("Warning:\nBitrate %d kbps is not supported by %s.\nFailsafe bitrate %d kbps is used."),
             requested, bitrate_codec_display_name(codec), used);
    print_info(buf, 1);
}

/* Called on a codec switch: keep the main bitrate if the new codec supports
   it; otherwise use the 128 kbps failsafe (or the closest allowed value) and
   log a hint.  Codec tab bitrate fields are never read here. */
static int prepare_bitrate_for_codec_switch(int codec, int is_rec)
{
    int old = is_rec ? cfg.rec.bitrate : cfg.audio.bitrate;
    if (bitrate_allowed_for_codec(codec, is_rec, old)) {
        return old;
    }
    int fb = bitrate_failsafe_for_codec(codec, is_rec, old);
    if (is_rec) {
        cfg.rec.bitrate = fb;
    }
    else {
        cfg.audio.bitrate = fb;
    }
    log_bitrate_failsafe(old, fb, codec);
    return fb;
}

#ifdef HAVE_LIBFDK_AAC
static void aac_emit_profile_hints(int stream)
{
    int profile = stream ? cfg.aac_codec_stream.profile : cfg.aac_codec_rec.profile;
    int bitrate = stream ? cfg.audio.bitrate : cfg.rec.bitrate;
    int sr = stream ? snd_get_stream_samplerate() : snd_get_rec_samplerate();
    int chan = cfg.audio.channel;

    if (profile == CHOICE_AAC_PROFILE_HE_AACv2 && bitrate >= 16) {
        print_info(_("Info: HE-AAC v2 always uses Parametric Stereo and is encoded as stereo; Mono is ignored."), 0);
    }
    if ((profile == CHOICE_AAC_PROFILE_HE_AACv1 || profile == CHOICE_AAC_PROFILE_HE_AACv2) &&
        (sr == 22050 || sr == 24000)) {
        if (chan == 2 || bitrate >= 16) {
            print_info(_("Info: 22050/24000Hz may be not supported"), 0);
        }
    }
    if (aac_profile_is_xhe(profile) && sr == 32000 && bitrate > 22) {
        print_info(_("Info: 32000 Hz may be not supported"), 0);
    }
}
#endif

static int apply_stream_aac_bitrate(int new_bitrate)
{
    int old_bitrate = cfg.audio.bitrate;
    char text_buf[512];
    char hint_buf[384];

    if (stream_ui_locked() || stream_active_codec_idx() != CHOICE_AAC) {
        sync_stream_bitrate_display(CHOICE_AAC, old_bitrate);
        return 1;
    }

    if (new_bitrate < 8 || new_bitrate > 2048) {
        print_info(_("Warning:\nThe stream bitrate is out of range (8 - 2048 kbps)"), 1);
        sync_stream_bitrate_display(CHOICE_AAC, old_bitrate);
        return 1;
    }
    if (new_bitrate == old_bitrate) {
        sync_stream_bitrate_display(CHOICE_AAC, old_bitrate);
        return 0;
    }
    int old_channel = cfg.audio.channel;
    int failsafe_channel = 0;
    cfg.audio.bitrate = new_bitrate;
    if (new_bitrate == 12 && cfg.aac_codec_stream.bitrate_mode == CHOICE_CBR &&
        aac_profile_is_xhe(cfg.aac_codec_stream.profile) && cfg.audio.channel != 1) {
        failsafe_channel = 1;
        set_global_channel_mode(1);
        print_info(_("xHE-AAC at 12 kbps CBR requires Mono; channel mode set to Mono."), 1);
    }
    if (try_reinit_aac_stream() != 0) {
        cfg.audio.bitrate = old_bitrate;
        if (failsafe_channel != 0) {
            set_global_channel_mode(old_channel);
            failsafe_channel = 0;
        }
        aac_bitrate_invalid_hint(1, new_bitrate, hint_buf, sizeof(hint_buf));
        int failsafe = 128;
        int recovered = 0;
        if (bitrate_allowed_for_codec(CHOICE_AAC, 0, failsafe)) {
            cfg.audio.bitrate = failsafe;
            if (try_reinit_aac_stream() == 0) {
                recovered = 1;
            }
            else {
                cfg.audio.bitrate = old_bitrate;
            }
        }
        if (recovered) {
            log_bitrate_failsafe(new_bitrate, failsafe, CHOICE_AAC);
            print_info(hint_buf, 1);
            sync_stream_bitrate_display(CHOICE_AAC, cfg.audio.bitrate);
            return 0;
        }
        try_reinit_aac_stream();
        sync_stream_bitrate_display(CHOICE_AAC, old_bitrate);
        print_info(_("Warning:\nThe stream Sample-/Bitrate combination is invalid"), 1);
        snprintf(text_buf, sizeof(text_buf), "%s\n%s", hint_buf,
                 _("The previous values have been set\n"));
        print_info(text_buf, 1);
        return 1;
    }
    sync_stream_bitrate_display(CHOICE_AAC, cfg.audio.bitrate);
    aac_emit_profile_hints(1);
    return 0;
}

static int apply_rec_aac_bitrate(int new_bitrate)
{
    int old_bitrate = cfg.rec.bitrate;
    char text_buf[512];
    char hint_buf[384];

    if (recording || rec_active_codec_idx() != CHOICE_AAC) {
        sync_rec_bitrate_display(CHOICE_AAC, old_bitrate);
        return 1;
    }

    if (new_bitrate < 8 || new_bitrate > 2048) {
        print_info(_("Warning:\nThe record bitrate is out of range (8 - 2048 kbps)"), 1);
        sync_rec_bitrate_display(CHOICE_AAC, old_bitrate);
        return 1;
    }
    if (new_bitrate == old_bitrate) {
        sync_rec_bitrate_display(CHOICE_AAC, old_bitrate);
        return 0;
    }
    int old_channel = cfg.audio.channel;
    int failsafe_channel = 0;
    cfg.rec.bitrate = new_bitrate;
    if (new_bitrate == 12 && cfg.aac_codec_rec.bitrate_mode == CHOICE_CBR &&
        aac_profile_is_xhe(cfg.aac_codec_rec.profile) && cfg.audio.channel != 1) {
        failsafe_channel = 1;
        set_global_channel_mode(1);
        print_info(_("xHE-AAC at 12 kbps CBR requires Mono; channel mode set to Mono."), 1);
    }
    if (try_reinit_aac_rec() != 0) {
        cfg.rec.bitrate = old_bitrate;
        if (failsafe_channel != 0) {
            set_global_channel_mode(old_channel);
            failsafe_channel = 0;
        }
        aac_bitrate_invalid_hint(0, new_bitrate, hint_buf, sizeof(hint_buf));
        int failsafe = 128;
        int recovered = 0;
        if (bitrate_allowed_for_codec(CHOICE_AAC, 1, failsafe)) {
            cfg.rec.bitrate = failsafe;
            if (try_reinit_aac_rec() == 0) {
                recovered = 1;
            }
            else {
                cfg.rec.bitrate = old_bitrate;
            }
        }
        if (recovered) {
            log_bitrate_failsafe(new_bitrate, failsafe, CHOICE_AAC);
            print_info(hint_buf, 1);
            sync_rec_bitrate_display(CHOICE_AAC, cfg.rec.bitrate);
            return 0;
        }
        try_reinit_aac_rec();
        sync_rec_bitrate_display(CHOICE_AAC, old_bitrate);
        print_info(_("Warning:\nThe record Sample-/Bitrate combination is invalid"), 1);
        snprintf(text_buf, sizeof(text_buf), "%s\n%s", hint_buf,
                 _("The previous values have been set\n"));
        print_info(text_buf, 1);
        return 1;
    }
    sync_rec_bitrate_display(CHOICE_AAC, cfg.rec.bitrate);
    aac_emit_profile_hints(0);
    return 0;
}
#endif
/* --------------------------------------------------------------------------
   Vorbis runtime adaptation helpers
   -------------------------------------------------------------------------- */
void sync_vorbis_widgets(int is_rec)
{
    if (fl_g == NULL) {
        return;
    }
    if (is_rec) {
        if (fl_g->choice_rec_vorbis_bitrate_mode != NULL) {
            fl_g->choice_rec_vorbis_bitrate_mode->value(vorbis_mode_to_menu(cfg.vorbis_codec_rec.bitrate_mode));
            fl_g->choice_rec_vorbis_bitrate_mode->redraw();
        }
        set_vorbis_vbr_quality_value(fl_g->choice_rec_vorbis_vbr_quality, cfg.vorbis_codec_rec.vbr_quality);
        if (fl_g->choice_rec_vorbis_vbr_min_bitrate != NULL) {
            int idx = (cfg.vorbis_codec_rec.vbr_min_bitrate > 0)
                          ? get_bitrate_index(CHOICE_OGG, cfg.vorbis_codec_rec.vbr_min_bitrate) + 1
                          : 0;
            fl_g->choice_rec_vorbis_vbr_min_bitrate->value(idx >= 0 ? idx : 0);
            fl_g->choice_rec_vorbis_vbr_min_bitrate->redraw();
        }
        if (fl_g->choice_rec_vorbis_vbr_max_bitrate != NULL) {
            int idx = (cfg.vorbis_codec_rec.vbr_max_bitrate > 0)
                          ? get_bitrate_index(CHOICE_OGG, cfg.vorbis_codec_rec.vbr_max_bitrate) + 1
                          : 0;
            fl_g->choice_rec_vorbis_vbr_max_bitrate->value(idx >= 0 ? idx : 0);
            fl_g->choice_rec_vorbis_vbr_max_bitrate->redraw();
        }
    }
    else {
        if (fl_g->choice_stream_vorbis_bitrate_mode != NULL) {
            fl_g->choice_stream_vorbis_bitrate_mode->value(vorbis_mode_to_menu(cfg.vorbis_codec_stream.bitrate_mode));
            fl_g->choice_stream_vorbis_bitrate_mode->redraw();
        }
        set_vorbis_vbr_quality_value(fl_g->choice_stream_vorbis_vbr_quality, cfg.vorbis_codec_stream.vbr_quality);
        if (fl_g->choice_stream_vorbis_vbr_min_bitrate != NULL) {
            int idx = (cfg.vorbis_codec_stream.vbr_min_bitrate > 0)
                          ? get_bitrate_index(CHOICE_OGG, cfg.vorbis_codec_stream.vbr_min_bitrate) + 1
                          : 0;
            fl_g->choice_stream_vorbis_vbr_min_bitrate->value(idx >= 0 ? idx : 0);
            fl_g->choice_stream_vorbis_vbr_min_bitrate->redraw();
        }
        if (fl_g->choice_stream_vorbis_vbr_max_bitrate != NULL) {
            int idx = (cfg.vorbis_codec_stream.vbr_max_bitrate > 0)
                          ? get_bitrate_index(CHOICE_OGG, cfg.vorbis_codec_stream.vbr_max_bitrate) + 1
                          : 0;
            fl_g->choice_stream_vorbis_vbr_max_bitrate->value(idx >= 0 ? idx : 0);
            fl_g->choice_stream_vorbis_vbr_max_bitrate->redraw();
        }
    }
}

void commit_vorbis_from_enc(const vorbis_enc *vorbis, int is_rec)
{
    if (vorbis == NULL) {
        return;
    }
    if (is_rec) {
        if (vorbis->bitrate > 0 && codec_cfg_from_name(cfg.rec.codec) == CHOICE_OGG) {
            cfg.rec.bitrate = vorbis->bitrate;
        }
        cfg.vorbis_codec_rec.bitrate_mode = vorbis->bitrate_mode;
        cfg.vorbis_codec_rec.vbr_quality = vorbis->vbr_quality;
        cfg.vorbis_codec_rec.vbr_min_bitrate = vorbis->vbr_min_bitrate;
        cfg.vorbis_codec_rec.vbr_max_bitrate = vorbis->vbr_max_bitrate;
    }
    else {
        if (vorbis->bitrate > 0 && codec_cfg_from_name(cfg.audio.codec) == CHOICE_OGG) {
            cfg.audio.bitrate = vorbis->bitrate;
        }
        cfg.vorbis_codec_stream.bitrate_mode = vorbis->bitrate_mode;
        cfg.vorbis_codec_stream.vbr_quality = vorbis->vbr_quality;
        cfg.vorbis_codec_stream.vbr_min_bitrate = vorbis->vbr_min_bitrate;
        cfg.vorbis_codec_stream.vbr_max_bitrate = vorbis->vbr_max_bitrate;
    }
    sync_vorbis_widgets(is_rec);
}

static void vorbis_sync_encoder_from_cfg(vorbis_enc *enc, int is_rec)
{
    if (enc == NULL) {
        return;
    }
    enc->channel = cfg.audio.channel;
    enc->samplerate = is_rec ? snd_get_rec_samplerate() : snd_get_stream_samplerate();
    enc->bitrate = is_rec ? cfg.rec.bitrate : cfg.audio.bitrate;
    if (is_rec) {
        enc->bitrate_mode = cfg.vorbis_codec_rec.bitrate_mode;
        enc->vbr_quality = cfg.vorbis_codec_rec.vbr_quality;
        enc->vbr_min_bitrate = cfg.vorbis_codec_rec.vbr_min_bitrate;
        enc->vbr_max_bitrate = cfg.vorbis_codec_rec.vbr_max_bitrate;
    }
    else {
        enc->bitrate_mode = cfg.vorbis_codec_stream.bitrate_mode;
        enc->vbr_quality = cfg.vorbis_codec_stream.vbr_quality;
        enc->vbr_min_bitrate = cfg.vorbis_codec_stream.vbr_min_bitrate;
        enc->vbr_max_bitrate = cfg.vorbis_codec_stream.vbr_max_bitrate;
    }
}

/* Reinitialise the live Vorbis encoder from cfg, let the encoder adapt any
   unsupported sample-rate/bitrate/quality combination, and commit the adapted
   values back to cfg and the GUI. Never blocks or reverts a selection. */
static int vorbis_reinit_adapt(int is_rec)
{
    vorbis_enc *enc = is_rec ? &vorbis_rec : &vorbis_stream;
    vorbis_sync_encoder_from_cfg(enc, is_rec);
    int rc = vorbis_enc_reinit(enc);
    if (rc != 0) {
        /* vorbis_enc_init already falls back to VBR/Q0.4; retry once with
           the safest supported values if an encoder DLL still refused. */
        enc->channel = (enc->channel == 1) ? 1 : 2;
        if (enc->samplerate < 8000) enc->samplerate = 8000;
        if (enc->samplerate > 96000) enc->samplerate = 96000;
        enc->bitrate_mode = 1;
        enc->vbr_quality = 0.4f;
        enc->vbr_min_bitrate = 0;
        enc->vbr_max_bitrate = 0;
        rc = vorbis_enc_reinit(enc);
    }
    commit_vorbis_from_enc(enc, is_rec);
    return rc;
}

static int reinit_codec_bitrate_direction(int codec_idx, int is_rec, int bitrate)
{
    int rc = 0;
    if (is_rec) {
        switch (codec_idx) {
        case CHOICE_MP3:
            lame_rec.bitrate = bitrate;
            rc = lame_enc_reinit(&lame_rec);
            break;
        case CHOICE_OGG:
            rc = vorbis_reinit_adapt(1);
            if (rc != 0) rc = 0;
            break;
        case CHOICE_OPUS:
            opus_rec.bitrate = bitrate * 1000;
            rc = opus_enc_reinit(&opus_rec);
            break;
        default:
            rc = 1;
            break;
        }
    }
    else {
        switch (codec_idx) {
        case CHOICE_MP3:
            lame_stream.bitrate = bitrate;
            rc = lame_enc_reinit(&lame_stream);
            break;
        case CHOICE_OGG:
            rc = vorbis_reinit_adapt(0);
            if (rc != 0) rc = 0;
            break;
        case CHOICE_OPUS:
            opus_stream.bitrate = bitrate * 1000;
            rc = opus_enc_reinit(&opus_stream);
            break;
        default:
            rc = 1;
            break;
        }
    }
    return rc;
}

static int apply_stream_bitrate_internal(int codec_idx, int new_bitrate)
{
    int old_bitrate = cfg.audio.bitrate;
    int requested = new_bitrate;
    int used_failsafe = 0;

    if (stream_ui_locked() || stream_active_codec_idx() != codec_idx) {
        sync_stream_bitrate_display(codec_idx, old_bitrate);
        return 1;
    }
    if (new_bitrate < 8 || new_bitrate > 1024) {
        print_info(_("Warning:\nThe stream bitrate is out of range (8 - 1024 kbps)"), 1);
        sync_stream_bitrate_display(codec_idx, old_bitrate);
        return 1;
    }
    if (!bitrate_allowed_for_codec(codec_idx, 0, new_bitrate)) {
        new_bitrate = bitrate_failsafe_for_codec(codec_idx, 0, new_bitrate);
        used_failsafe = 1;
    }
    if (new_bitrate == old_bitrate && !used_failsafe) {
        sync_stream_bitrate_display(codec_idx, old_bitrate);
        return 0;
    }

    cfg.audio.bitrate = new_bitrate;
    int rc = reinit_codec_bitrate_direction(codec_idx, 0, new_bitrate);
    if (rc != 0) {
        cfg.audio.bitrate = old_bitrate;
        int fb = bitrate_failsafe_for_codec(codec_idx, 0, new_bitrate);
        int recovered = 0;
        if (!used_failsafe && fb != old_bitrate) {
            cfg.audio.bitrate = fb;
            if (reinit_codec_bitrate_direction(codec_idx, 0, fb) == 0) {
                new_bitrate = fb;
                used_failsafe = 1;
                recovered = 1;
            }
            else {
                cfg.audio.bitrate = old_bitrate;
            }
        }
        if (!recovered) {
            cfg.audio.bitrate = old_bitrate;
            reinit_codec_bitrate_direction(codec_idx, 0, old_bitrate);
            sync_stream_bitrate_display(codec_idx, old_bitrate);
            print_info(_("Warning:\nThe stream Sample-/Bitrate combination is invalid"), 1);
            print_info(_("The previous values have been set"), 1);
            return 1;
        }
    }

    if (codec_idx != CHOICE_OGG) {
        cfg.audio.bitrate = new_bitrate;
    }
    else {
        new_bitrate = cfg.audio.bitrate;
    }
    if (used_failsafe) {
        log_bitrate_failsafe(requested, cfg.audio.bitrate, codec_idx);
    }
    sync_stream_bitrate_display(codec_idx, cfg.audio.bitrate);
    return 0;
}

void choice_cfg_bitrate_cb(void)
{
    int codec_idx = codec_ui_to_cfg(fl_g->choice_cfg_codec->value());
    int new_bitrate = parse_bitrate_text(fl_g->choice_cfg_bitrate->value());

    if (codec_idx == CHOICE_AAC) {
        apply_stream_aac_bitrate(new_bitrate);
        return;
    }
    apply_stream_bitrate_internal(codec_idx, new_bitrate);
}

void button_stream_codec_settings_cb(void)
{
    place_window_on_screen(fl_g->window_stream_codec_settings, fl_g->window_cfg->x(), fl_g->window_cfg->y(), 420, 600, 600);
    /* The visible tab always matches the codec selected on the main page. */
    sync_codec_tabs_from_main();
    fl_g->window_stream_codec_settings->show();
}

void button_rec_codec_settings_cb(void)
{
    place_window_on_screen(fl_g->window_rec_codec_settings, fl_g->window_cfg->x(), fl_g->window_cfg->y(), 420, 600, 600);
    /* The visible tab always matches the codec selected on the main page. */
    sync_codec_tabs_from_main();
    fl_g->window_rec_codec_settings->show();
}

/* Switching a tab in the codec settings windows is equivalent to choosing
   that codec on the main page: the global codec selector and encoder are
   updated, so controls never affect a different active codec. */
void tabs_stream_codec_settings_cb(Fl_Widget *o, void *)
{
    if (fl_g == NULL || o == NULL || fl_g->choice_cfg_codec == NULL) {
        return;
    }
    Fl_Widget *tab = ((Fl_Tabs *)o)->value();
    int codec = -1;
    if (tab == fl_g->tab_stream_mp3) {
        codec = CHOICE_MP3;
    }
    else if (tab == fl_g->tab_stream_ogg) {
        codec = CHOICE_OGG;
    }
    else if (tab == fl_g->tab_stream_opus) {
        codec = CHOICE_OPUS;
    }
    else if (tab == fl_g->tab_stream_aac) {
        codec = CHOICE_AAC;
    }
    else if (tab == fl_g->tab_stream_flac) {
        codec = CHOICE_FLAC;
    }
    else if (tab == fl_g->tab_stream_wav) {
        codec = CHOICE_WAV;
    }
    if (codec < 0 || codec_ui_to_cfg(fl_g->choice_cfg_codec->value()) == codec) {
        return;
    }

    fl_g->choice_cfg_codec->value(codec_cfg_to_ui(codec));
    switch (codec) {
    case CHOICE_MP3:
        choice_cfg_codec_mp3_cb();
        break;
    case CHOICE_OGG:
        choice_cfg_codec_ogg_cb();
        break;
    case CHOICE_OPUS:
        choice_cfg_codec_opus_cb();
        break;
    case CHOICE_AAC:
        choice_cfg_codec_aac_cb();
        break;
    case CHOICE_FLAC:
        choice_cfg_codec_flac_cb();
        break;
    case CHOICE_WAV:
        choice_cfg_codec_wav_cb();
        break;
    default:
        break;
    }
    sync_codec_tabs_from_main();
}

void tabs_rec_codec_settings_cb(Fl_Widget *o, void *)
{
    if (fl_g == NULL || o == NULL || fl_g->choice_rec_codec == NULL) {
        return;
    }
    Fl_Widget *tab = ((Fl_Tabs *)o)->value();
    int codec = -1;
    if (tab == fl_g->tab_rec_mp3) {
        codec = CHOICE_MP3;
    }
    else if (tab == fl_g->tab_rec_ogg) {
        codec = CHOICE_OGG;
    }
    else if (tab == fl_g->tab_rec_opus) {
        codec = CHOICE_OPUS;
    }
    else if (tab == fl_g->tab_rec_aac) {
        codec = CHOICE_AAC;
    }
    else if (tab == fl_g->tab_rec_flac) {
        codec = CHOICE_FLAC;
    }
    else if (tab == fl_g->tab_rec_wav) {
        codec = CHOICE_WAV;
    }
    if (codec < 0 || codec_ui_to_cfg(fl_g->choice_rec_codec->value()) == codec) {
        return;
    }

    fl_g->choice_rec_codec->value(codec_cfg_to_ui(codec));
    switch (codec) {
    case CHOICE_MP3:
        choice_rec_codec_mp3_cb();
        break;
    case CHOICE_OGG:
        choice_rec_codec_ogg_cb();
        break;
    case CHOICE_OPUS:
        choice_rec_codec_opus_cb();
        break;
    case CHOICE_AAC:
        choice_rec_codec_aac_cb();
        break;
    case CHOICE_FLAC:
        choice_rec_codec_flac_cb();
        break;
    case CHOICE_WAV:
        choice_rec_codec_wav_cb();
        break;
    default:
        break;
    }
    sync_codec_tabs_from_main();
}

static int apply_rec_bitrate_internal(int codec_idx, int new_bitrate)
{
    int old_bitrate = cfg.rec.bitrate;
    int requested = new_bitrate;
    int used_failsafe = 0;

    if (recording || rec_active_codec_idx() != codec_idx) {
        sync_rec_bitrate_display(codec_idx, old_bitrate);
        return 1;
    }
    if (new_bitrate < 8 || new_bitrate > 1024) {
        print_info(_("Warning:\nThe record bitrate is out of range (8 - 1024 kbps)"), 1);
        sync_rec_bitrate_display(codec_idx, old_bitrate);
        return 1;
    }
    if (!bitrate_allowed_for_codec(codec_idx, 1, new_bitrate)) {
        new_bitrate = bitrate_failsafe_for_codec(codec_idx, 1, new_bitrate);
        used_failsafe = 1;
    }
    if (new_bitrate == old_bitrate && !used_failsafe) {
        sync_rec_bitrate_display(codec_idx, old_bitrate);
        return 0;
    }

    cfg.rec.bitrate = new_bitrate;
    int rc = reinit_codec_bitrate_direction(codec_idx, 1, new_bitrate);
    if (rc != 0) {
        cfg.rec.bitrate = old_bitrate;
        int fb = bitrate_failsafe_for_codec(codec_idx, 1, new_bitrate);
        int recovered = 0;
        if (!used_failsafe && fb != old_bitrate) {
            cfg.rec.bitrate = fb;
            if (reinit_codec_bitrate_direction(codec_idx, 1, fb) == 0) {
                new_bitrate = fb;
                used_failsafe = 1;
                recovered = 1;
            }
            else {
                cfg.rec.bitrate = old_bitrate;
            }
        }
        if (!recovered) {
            cfg.rec.bitrate = old_bitrate;
            reinit_codec_bitrate_direction(codec_idx, 1, old_bitrate);
            sync_rec_bitrate_display(codec_idx, old_bitrate);
            print_info(_("Warning:\nThe record Sample-/Bitrate combination is invalid"), 1);
            print_info(_("The previous values have been set"), 1);
            return 1;
        }
    }

    if (codec_idx != CHOICE_OGG) {
        cfg.rec.bitrate = new_bitrate;
    }
    else {
        new_bitrate = cfg.rec.bitrate;
    }
    if (used_failsafe) {
        log_bitrate_failsafe(requested, cfg.rec.bitrate, codec_idx);
    }
    sync_rec_bitrate_display(codec_idx, cfg.rec.bitrate);
    return 0;
}

void choice_rec_bitrate_cb(void)
{
    int codec_idx = codec_ui_to_cfg(fl_g->choice_rec_codec->value());
    int new_bitrate = parse_bitrate_text(fl_g->choice_rec_bitrate->value());

    if (codec_idx == CHOICE_AAC) {
        apply_rec_aac_bitrate(new_bitrate);
        return;
    }
    apply_rec_bitrate_internal(codec_idx, new_bitrate);
}

void choice_codec_bitrate_widget_cb(Fl_Widget *o, void *)
{
    Fl_Input_Choice *w = (Fl_Input_Choice *)o;
    int is_rec = 0;
    int codec_idx = CHOICE_MP3;

    if (w == fl_g->choice_stream_mp3_bitrate) {
        is_rec = 0; codec_idx = CHOICE_MP3;
    }
    else if (w == fl_g->choice_stream_ogg_bitrate) {
        is_rec = 0; codec_idx = CHOICE_OGG;
    }
    else if (w == fl_g->choice_stream_opus_bitrate) {
        is_rec = 0; codec_idx = CHOICE_OPUS;
    }
    else if (w == fl_g->choice_rec_mp3_bitrate) {
        is_rec = 1; codec_idx = CHOICE_MP3;
    }
    else if (w == fl_g->choice_rec_ogg_bitrate) {
        is_rec = 1; codec_idx = CHOICE_OGG;
    }
    else if (w == fl_g->choice_rec_opus_bitrate) {
        is_rec = 1; codec_idx = CHOICE_OPUS;
    }

    int new_bitrate = parse_bitrate_text(w->value());
    if (!is_rec) {
        if (new_bitrate > 0) {
            apply_stream_bitrate_internal(codec_idx, new_bitrate);
        }
        else {
            sync_stream_bitrate_display(codec_idx, cfg.audio.bitrate);
        }
    }
    else {
        if (new_bitrate > 0) {
            apply_rec_bitrate_internal(codec_idx, new_bitrate);
        }
        else {
            sync_rec_bitrate_display(codec_idx, cfg.rec.bitrate);
        }
    }
}

/* MP3 VBR mode: keep cfg.audio.bitrate / cfg.rec.bitrate, the encoder and
   both bitrate widgets in sync with the displayed VBR quality-table bitrate
   (also after switching codec/mode in loaded or shipped configs). */
static void sync_mp3_vbr_bitrate_to_quality(int is_rec)
{
    int mode = is_rec ? cfg.mp3_codec_rec.bitrate_mode : cfg.mp3_codec_stream.bitrate_mode;
    if (mode != 1) {
        return;
    }
    float q = is_rec ? cfg.mp3_codec_rec.vbr_quality : cfg.mp3_codec_stream.vbr_quality;
    int sr = mp3_effective_samplerate(is_rec);
    int idx = mp3_vbr_quality_nearest_index(q);
    int b = mp3_vbr_quality_bitrate_for_index(cfg.audio.channel, sr, idx);
    if (b <= 0) {
        return;
    }
    lame_enc *enc = is_rec ? &lame_rec : &lame_stream;
    int changed = 0;
    if (is_rec ? (cfg.rec.bitrate != b) : (cfg.audio.bitrate != b)) {
        if (is_rec) {
            cfg.rec.bitrate = b;
        }
        else {
            cfg.audio.bitrate = b;
        }
        changed = 1;
    }
    if (enc->bitrate != b) {
        enc->bitrate = b;
        changed = 1;
    }
    if (changed) {
        lame_enc_reinit(enc);
    }
    if (fl_g != NULL) {
        refresh_codec_bitrate_widgets();
    }
}

/* --------------------------------------------------------------------------
   Short codec guidance hints. Only explicit user actions trigger them
   (samplerate/resampler change, lowpass enable); switching codecs or
   connecting never prints them. Opus never emits AAC/SBR hints.
   -------------------------------------------------------------------------- */
static void guidance_samplerate_changed(void)
{
    if (fl_g == NULL) {
        return;
    }
    int stream_opus = !strcmp(cfg.audio.codec, "opus");
    int rec_opus = !strcmp(cfg.rec.codec, "opus");
    if ((stream_opus && snd_get_stream_samplerate() != 48000) ||
        (rec_opus && snd_get_rec_samplerate() != 48000)) {
        print_info(_("opus arbeitet intern immer mit 48khz"), 0);
    }
#ifdef HAVE_LIBFDK_AAC
    int stream_aac = !strcmp(cfg.audio.codec, "aac");
    int rec_aac = !strcmp(cfg.rec.codec, "aac");
    int s_xhe = 0, s_he = 0, r_xhe = 0, r_he = 0;
    if (stream_aac) {
        int p = cfg.aac_codec_stream.profile;
        s_xhe = aac_profile_is_xhe(p);
        s_he = (p == CHOICE_AAC_PROFILE_HE_AACv1 || p == CHOICE_AAC_PROFILE_HE_AACv2);
    }
    if (rec_aac) {
        int p = cfg.aac_codec_rec.profile;
        r_xhe = aac_profile_is_xhe(p);
        r_he = (p == CHOICE_AAC_PROFILE_HE_AACv1 || p == CHOICE_AAC_PROFILE_HE_AACv2);
    }
    if (s_xhe || r_xhe) {
        print_info(_("Info: xHE-AAC nutzt eine SBR/USAC-Schicht; eine niedrigere Samplerate senkt die SBR-Schwelle."), 0);
    }
    else if (s_he || r_he) {
        print_info(_("Info: HE-AAC nutzt eine SBR-Schicht; eine niedrigere Samplerate senkt die SBR-Schwelle."), 0);
    }
#endif
}

static void guidance_lowpass_activated(void)
{
    if (fl_g == NULL) {
        return;
    }
    int opus_low = !strcmp(cfg.audio.codec, "opus") || !strcmp(cfg.rec.codec, "opus");
    int sbr = 0;
#ifdef HAVE_LIBFDK_AAC
    for (int is_rec = 0; is_rec < 2; is_rec++) {
        if (!strcmp(is_rec ? cfg.rec.codec : cfg.audio.codec, "aac")) {
            int p = is_rec ? cfg.aac_codec_rec.profile : cfg.aac_codec_stream.profile;
            if (p == CHOICE_AAC_PROFILE_HE_AACv1 || p == CHOICE_AAC_PROFILE_HE_AACv2 || aac_profile_is_xhe(p)) {
                sbr = 1;
            }
        }
    }
#endif
    if (sbr || opus_low) {
        static time_t last_lowpass_info = 0;
        time_t now = time(NULL);
        if (now - last_lowpass_info >= 10) {
            last_lowpass_info = now;
            print_info(_("Info: HE-AAC/xHE-AAC/Opus rekonstruieren hohe Frequenzen, daher bringt ein globaler Lowpass-Filter wenig Nutzen."), 0);
        }
    }
}

static void guidance_resampler_activated(int is_rec)
{
    const char *codec = is_rec ? cfg.rec.codec : cfg.audio.codec;
    if (!strcmp(codec, "opus")) {
        print_info(_("opus arbeitet intern immer mit 48khz"), 0);
        return;
    }
#ifdef HAVE_LIBFDK_AAC
    if (strcmp(codec, "aac") != 0) {
        return;
    }
    int p = is_rec ? cfg.aac_codec_rec.profile : cfg.aac_codec_stream.profile;
    if (aac_profile_is_xhe(p)) {
        print_info(_("Info: xHE-AAC nutzt eine SBR/USAC-Schicht; eine niedrigere Samplerate senkt die SBR-Schwelle."), 0);
    }
    else if (p == CHOICE_AAC_PROFILE_HE_AACv1 || p == CHOICE_AAC_PROFILE_HE_AACv2) {
        print_info(_("Info: HE-AAC nutzt eine SBR-Schicht; eine niedrigere Samplerate senkt die SBR-Schwelle."), 0);
    }
#else
    (void)is_rec;
#endif
}

void choice_cfg_samplerate_cb()
{
    int rc;
    int old_sr;
    int sel_sr;
    int *sr_list;
    char text_buf[256];

    sr_list = cfg.audio.pcm_list[cfg.audio.dev_num]->sr_list;
    old_sr = cfg.audio.samplerate;

    for (int i = 0; sr_list[i] != 0; i++) {
        if (sr_list[i] == cfg.audio.samplerate) {
            old_sr = i;
        }
    }

    sel_sr = fl_g->choice_cfg_samplerate->value();

    cfg.audio.samplerate = sr_list[sel_sr];
    resampler_ensure_supported(-1, -1, 1);
    rebuild_resampler_choices();

    refresh_mp3_vbr_limits();

    // Reinit streaming codecs
    lame_stream.samplerate_in = snd_get_stream_samplerate();
    vorbis_stream.samplerate = snd_get_stream_samplerate();
    opus_stream.samplerate = snd_get_stream_samplerate();
#ifdef HAVE_LIBFDK_AAC
    aac_stream.samplerate = snd_get_stream_samplerate();
#endif
    flac_stream.samplerate = snd_get_stream_samplerate();

    if (codec_ui_to_cfg(fl_g->choice_cfg_codec->value()) == CHOICE_MP3) {
        rc = lame_enc_reinit(&lame_stream);
        if (rc != 0) {
            print_info(_("Warning:\nThe stream Sample-/Bitrate combination is invalid"), 1);
            fl_g->choice_cfg_samplerate->value(old_sr);
            fl_g->choice_cfg_samplerate->redraw();
            cfg.audio.samplerate = sr_list[old_sr];
            lame_stream.samplerate_in = snd_get_stream_samplerate();
            lame_enc_reinit(&lame_stream);
            print_info(_("The previous values have been set"), 1);
            return;
        }
    }
    if (codec_ui_to_cfg(fl_g->choice_cfg_codec->value()) == CHOICE_OGG) {
        /* Vorbis adapts bitrate/mode/quality to the new samplerate; the
           selection is never reverted. */
        vorbis_reinit_adapt(0);
    }

    if (codec_ui_to_cfg(fl_g->choice_cfg_codec->value()) == CHOICE_OPUS) {
        rc = opus_enc_reinit(&opus_stream);
        if (rc != 0) {
            print_info(_("Warning:\nThe stream Sample-/Bitrate combination is invalid"), 1);
            cfg.audio.samplerate = sr_list[old_sr];
            opus_stream.samplerate = snd_get_stream_samplerate();
            fl_g->choice_cfg_samplerate->value(old_sr);
            fl_g->choice_cfg_samplerate->redraw();
            opus_enc_reinit(&opus_stream);
            print_info(_("The previous values have been set"), 1);
            return;
        }
    }

#ifdef HAVE_LIBFDK_AAC
    if (codec_ui_to_cfg(fl_g->choice_cfg_codec->value()) == CHOICE_AAC) {
        rc = aac_enc_reinit(&aac_stream);
        if (rc != 0) {
            print_info(_("Warning:\nThe stream Sample-/Bitrate combination is invalid"), 1);
            cfg.audio.samplerate = sr_list[old_sr];
            aac_stream.samplerate = snd_get_stream_samplerate();
            fl_g->choice_cfg_samplerate->value(old_sr);
            fl_g->choice_cfg_samplerate->redraw();
            aac_enc_reinit(&aac_stream);
            print_info(_("The previous values have been set"), 1);
            return;
        }
    }
#endif

    if (codec_ui_to_cfg(fl_g->choice_cfg_codec->value()) == CHOICE_FLAC) {
        rc = flac_enc_reinit(&flac_stream);
        if (rc != 0) {
            print_info(_("Warning:\nThe stream Sample-/Bitrate combination is invalid"), 1);
            cfg.audio.samplerate = sr_list[old_sr];
            flac_stream.samplerate = snd_get_stream_samplerate();
            fl_g->choice_cfg_samplerate->value(old_sr);
            fl_g->choice_cfg_samplerate->redraw();
            flac_enc_reinit(&flac_stream);
            print_info(_("The previous values have been set"), 1);
            return;
        }
    }

    // Reinit record codecs
    lame_rec.samplerate_in = snd_get_rec_samplerate();
    vorbis_rec.samplerate = snd_get_rec_samplerate();
    opus_rec.samplerate = snd_get_rec_samplerate();
#ifdef HAVE_LIBFDK_AAC
    aac_rec.samplerate = snd_get_rec_samplerate();
#endif
    flac_rec.samplerate = snd_get_rec_samplerate();

    if (codec_ui_to_cfg(fl_g->choice_rec_codec->value()) == CHOICE_MP3) {
        rc = lame_enc_reinit(&lame_rec);
        if (rc != 0) {
            print_info(_("Warning:\nThe record Sample-/Bitrate combination is invalid"), 1);
            cfg.audio.samplerate = sr_list[old_sr];
            lame_rec.samplerate_in = snd_get_rec_samplerate();
            fl_g->choice_cfg_samplerate->value(old_sr);
            fl_g->choice_cfg_samplerate->redraw();
            lame_enc_reinit(&lame_rec);
            print_info(_("The previous values have been set"), 1);
            return;
        }
    }
    if (codec_ui_to_cfg(fl_g->choice_rec_codec->value()) == CHOICE_OGG) {
        /* Vorbis recording adapts instead of reverting the samplerate. */
        vorbis_reinit_adapt(1);
    }

    if (codec_ui_to_cfg(fl_g->choice_rec_codec->value()) == CHOICE_OPUS) {
        rc = opus_enc_reinit(&opus_rec);
        if (rc != 0) {
            print_info(_("Warning:\nThe record Sample-/Bitrate combination is invalid"), 1);
            cfg.audio.samplerate = sr_list[old_sr];
            opus_rec.samplerate = snd_get_rec_samplerate();
            fl_g->choice_cfg_samplerate->value(old_sr);
            fl_g->choice_cfg_samplerate->redraw();
            opus_enc_reinit(&opus_rec);
            print_info(_("The previous values have been set"), 1);
            return;
        }
    }

#ifdef HAVE_LIBFDK_AAC
    if (codec_ui_to_cfg(fl_g->choice_rec_codec->value()) == CHOICE_AAC) {
        rc = aac_enc_reinit(&aac_rec);
        if (rc != 0) {
            print_info(_("Warning:\nThe record Sample-/Bitrate combination is invalid"), 1);
            cfg.audio.samplerate = sr_list[old_sr];
            aac_rec.samplerate = snd_get_rec_samplerate();
            fl_g->choice_cfg_samplerate->value(old_sr);
            fl_g->choice_cfg_samplerate->redraw();
            aac_enc_reinit(&aac_rec);
            print_info(_("The previous values have been set"), 1);
            return;
        }
    }
#endif
    if (codec_ui_to_cfg(fl_g->choice_rec_codec->value()) == CHOICE_FLAC) {
        rc = flac_enc_reinit(&flac_rec);
        if (rc != 0) {
            print_info(_("Warning:\nThe record Sample-/Bitrate combination is invalid"), 1);
            cfg.audio.samplerate = sr_list[old_sr];
            flac_rec.samplerate = snd_get_rec_samplerate();
            fl_g->choice_cfg_samplerate->value(old_sr);
            fl_g->choice_cfg_samplerate->redraw();
            flac_enc_reinit(&flac_rec);
            print_info(_("The previous values have been set"), 1);
            return;
        }
    }

    // The buffer size is dependand on the samplerate
    input_cfg_buffer_cb(0);

    snprintf(text_buf, sizeof(text_buf), _("Samplerate set to: %dHz"), cfg.audio.samplerate);
    print_info(text_buf, 0);
    guidance_samplerate_changed();

    snd_reopen_streams();
}

static void sync_channel_widgets(int channel)
{
    if (fl_g == NULL) {
        return;
    }
    if (fl_g->choice_cfg_channel != NULL) {
        fl_g->choice_cfg_channel->value(channel == 1 ? 0 : 1);
    }
    sync_mp3_channel_widgets(channel);
    sync_mp3_vbr_quality_widgets();
    sync_filter_widgets();
}

void set_global_channel_mode(int channel)
{
    channel = (channel == 1) ? 1 : 2;
    if (channel != cfg.audio.channel && (stream_ui_locked() || recording)) {
        /* The hardware channel layout is shared by both directions and can
           not be changed while a live direction is running. */
        sync_channel_widgets(cfg.audio.channel);
        update_aac_gui_state();
        return;
    }

#ifdef HAVE_LIBFDK_AAC
    /* HE-AAC v2 (Parametric Stereo) needs a stereo input pair. Switching to
       mono while an active AAC codec uses HE-AAC v2 moves both AAC profiles
       (stream and recording) back to HE-AAC v1; inactive codecs never
       influence the channel mode or emit warnings. */
    if (channel == 1) {
        int stream_aac_active = (!strcmp(cfg.audio.codec, "aac") &&
                                  cfg.aac_codec_stream.profile == CHOICE_AAC_PROFILE_HE_AACv2);
        int rec_aac_active = (!strcmp(cfg.rec.codec, "aac") &&
                              cfg.aac_codec_rec.profile == CHOICE_AAC_PROFILE_HE_AACv2);
        if (stream_aac_active || rec_aac_active) {
            cfg.aac_codec_stream.profile = CHOICE_AAC_PROFILE_HE_AACv1;
            cfg.aac_codec_rec.profile = CHOICE_AAC_PROFILE_HE_AACv1;
            if (fl_g->choice_stream_aac_profile != NULL) {
                fl_g->choice_stream_aac_profile->value(cfg.aac_codec_stream.profile);
                fl_g->choice_stream_aac_profile->redraw();
            }
            if (fl_g->choice_rec_aac_profile != NULL) {
                fl_g->choice_rec_aac_profile->value(cfg.aac_codec_rec.profile);
                fl_g->choice_rec_aac_profile->redraw();
            }
            print_info(_("AAC profile changed\nHE-AAC v2 requires Stereo; switched to HE-AAC v1."), 1);
        }
    }
#endif

    int changed = (cfg.audio.channel != channel);
    cfg.audio.channel = channel;
    sync_channel_widgets(channel);

    if (!changed) {
        update_aac_gui_state();
        return;
    }

    // Reinit streaming codecs
    lame_stream.channel = channel;
    vorbis_stream.channel = channel;
    opus_stream.channel = channel;
#ifdef HAVE_LIBFDK_AAC
    aac_stream.channel = channel;
#endif
    flac_stream.channel = channel;

    if (codec_ui_to_cfg(fl_g->choice_cfg_codec->value()) == CHOICE_MP3) {
        lame_enc_reinit(&lame_stream);
    }
    if (codec_ui_to_cfg(fl_g->choice_cfg_codec->value()) == CHOICE_OGG) {
        vorbis_reinit_adapt(0);
    }
    if (codec_ui_to_cfg(fl_g->choice_cfg_codec->value()) == CHOICE_OPUS) {
        opus_enc_reinit(&opus_stream);
    }
#ifdef HAVE_LIBFDK_AAC
    if (codec_ui_to_cfg(fl_g->choice_cfg_codec->value()) == CHOICE_AAC) {
        aac_enc_reinit(&aac_stream);
    }
#endif
    if (codec_ui_to_cfg(fl_g->choice_cfg_codec->value()) == CHOICE_FLAC) {
        flac_enc_reinit(&flac_stream);
    }

    // Reinit recording codecs
    lame_rec.channel = channel;
    vorbis_rec.channel = channel;
    opus_rec.channel = channel;
#ifdef HAVE_LIBFDK_AAC
    aac_rec.channel = channel;
#endif
    flac_rec.channel = channel;

    if (codec_ui_to_cfg(fl_g->choice_rec_codec->value()) == CHOICE_MP3) {
        lame_enc_reinit(&lame_rec);
    }
    if (codec_ui_to_cfg(fl_g->choice_rec_codec->value()) == CHOICE_OGG) {
        vorbis_reinit_adapt(1);
    }
    if (codec_ui_to_cfg(fl_g->choice_rec_codec->value()) == CHOICE_OPUS) {
        opus_enc_reinit(&opus_rec);
    }
#ifdef HAVE_LIBFDK_AAC
    if (codec_ui_to_cfg(fl_g->choice_rec_codec->value()) == CHOICE_AAC) {
        aac_enc_reinit(&aac_rec);
    }
#endif
    if (codec_ui_to_cfg(fl_g->choice_rec_codec->value()) == CHOICE_FLAC) {
        flac_enc_reinit(&flac_rec);
    }

    snd_reopen_streams();
    refresh_codec_bitrate_widgets();
    update_aac_gui_state();

    print_channel_mode_throttled(channel);
}

void choice_cfg_channel_stereo_cb(void)
{
    set_global_channel_mode(2);
}

void choice_cfg_channel_mono_cb(void)
{
    set_global_channel_mode(1);
}


void check_rec_confirm_stop_cb(void)
{
    if (fl_g->check_rec_confirm_stop == NULL) {
        return;
    }
    cfg.rec.confirm_stop = fl_g->check_rec_confirm_stop->value() ? 1 : 0;
    print_info(cfg.rec.confirm_stop ? _("Recording stop confirmation enabled")
                                    : _("Recording stop confirmation disabled"), 0);
}
void check_stream_confirm_stop_cb(void)
{
    if (fl_g->check_stream_confirm_stop == NULL) {
        return;
    }
    cfg.audio.confirm_stop = fl_g->check_stream_confirm_stop->value() ? 1 : 0;
    print_info(cfg.audio.confirm_stop ? _("Stream disconnect confirmation enabled")
                                      : _("Stream disconnect confirmation disabled"), 0);
}
void button_add_srv_cancel_cb(void)
{
#ifdef WITH_RADIOCO
    if (radioco_get_state() == RADIOCO_STATE_WAITING) {
        radioco_cancel();
    }
#endif

    fl_g->input_add_srv_name->value("");
    fl_g->input_add_srv_addr->value("");
    fl_g->input_add_srv_port->value("");
    fl_g->input_add_srv_pwd->value("");
    fl_g->input_add_srv_mount->value("");
    fl_g->input_add_srv_usr->value("");
    fl_g->input_add_srv_listener_url->value("");
    fl_g->input_add_srv_listener_mount->value("");
    fl_g->input_webrtc_icesrv_url->value("");
    fl_g->input_webrtc_whip_url->value("");
    fl_g->input_webrtc_auth_token->value("");
    fl_g->check_add_srv_tls->value(0);
    fl_g->check_add_srv_protocol->value(ICECAST_PROTOCOL_PUT);
    fl_g->browser_add_srv_station_list->clear();
    fl_g->window_add_srv->hide();
}

void button_add_icy_add_cb(void)
{
    int i;
    // error checking
    if (strlen(fl_g->input_add_icy_name->value()) == 0) {
        fl_alert(_("No name specified"));
        return;
    }

    if (cfg.main.icy_ent != NULL) {
        if (strlen(fl_g->input_add_icy_name->value()) + strlen(cfg.main.icy_ent) > 100000) {
            fl_alert(_("The number of characters of all your icy names exeeds 100000\n"
                       "Please reduce the number of characters of each icy name"));
            return;
        }
    }
    if (strpbrk(fl_g->input_add_icy_name->value(), "[];\\/\n\r") != NULL) {
        fl_alert(_("Newline characters and [];/\\ are not allowed within the icy name"));
        return;
    }

    // check if the name already exists
    for (i = 0; i < cfg.main.num_of_icy; i++) {
        if (!strcmp(fl_g->input_add_icy_name->value(), cfg.icy[i]->name)) {
            fl_alert(_("Server name already exist!"));
            return;
        }
    }

    i = cfg.main.num_of_icy;
    cfg.main.num_of_icy++;

    cfg.icy = (icy_t **)realloc(cfg.icy, cfg.main.num_of_icy * sizeof(icy_t *));
    cfg.icy[i] = (icy_t *)malloc(sizeof(icy_t));

    cfg.icy[i]->name = (char *)malloc(strlen(fl_g->input_add_icy_name->value()) + 1);
    strcpy(cfg.icy[i]->name, fl_g->input_add_icy_name->value());

    cfg.icy[i]->desc = (char *)malloc(strlen(fl_g->input_add_icy_desc->value()) + 1);
    strcpy(cfg.icy[i]->desc, fl_g->input_add_icy_desc->value());

    cfg.icy[i]->url = (char *)malloc(strlen(fl_g->input_add_icy_url->value()) + 1);
    strcpy(cfg.icy[i]->url, fl_g->input_add_icy_url->value());

    cfg.icy[i]->genre = (char *)malloc(strlen(fl_g->input_add_icy_genre->value()) + 1);
    strcpy(cfg.icy[i]->genre, fl_g->input_add_icy_genre->value());

    cfg.icy[i]->irc = (char *)malloc(strlen(fl_g->input_add_icy_irc->value()) + 1);
    strcpy(cfg.icy[i]->irc, fl_g->input_add_icy_irc->value());

    cfg.icy[i]->icq = (char *)malloc(strlen(fl_g->input_add_icy_icq->value()) + 1);
    strcpy(cfg.icy[i]->icq, fl_g->input_add_icy_icq->value());

    cfg.icy[i]->aim = (char *)malloc(strlen(fl_g->input_add_icy_aim->value()) + 1);
    strcpy(cfg.icy[i]->aim, fl_g->input_add_icy_aim->value());

    cfg.icy[i]->pub = (char *)malloc(16 * sizeof(char));
    snprintf(cfg.icy[i]->pub, 15, "%d", fl_g->check_add_icy_pub->value());

    if (cfg.main.num_of_icy > 1) {
        cfg.main.icy_ent = (char *)realloc(cfg.main.icy_ent, strlen(cfg.main.icy_ent) + strlen(cfg.icy[i]->name) + 2);
        sprintf(cfg.main.icy_ent + strlen(cfg.main.icy_ent), ";%s", cfg.icy[i]->name);
        cfg.main.icy = (char *)realloc(cfg.main.icy, strlen(cfg.icy[i]->name) + 1);
    }
    else {
        cfg.main.icy_ent = (char *)malloc(strlen(cfg.icy[i]->name) + 1);
        sprintf(cfg.main.icy_ent, "%s", cfg.icy[i]->name);
        cfg.main.icy = (char *)malloc(strlen(cfg.icy[i]->name) + 1);
    }
    strcpy(cfg.main.icy, cfg.icy[i]->name);

    cfg.icy[i]->expand_variables = fl_g->check_expand_variables->value();

    fl_g->input_add_icy_name->value("");
    fl_g->input_add_icy_desc->value("");
    fl_g->input_add_icy_url->value("");
    fl_g->input_add_icy_genre->value("");
    fl_g->input_add_icy_irc->value("");
    fl_g->input_add_icy_icq->value("");
    fl_g->input_add_icy_aim->value("");
    fl_g->check_add_icy_pub->value(0);
    fl_g->check_expand_variables->value(0);

    fl_g->window_add_icy->hide();

    fl_g->choice_cfg_act_icy->add(cfg.icy[i]->name);
    fl_g->choice_cfg_act_icy->redraw();

    fl_g->button_cfg_edit_icy->activate();
    fl_g->button_cfg_del_icy->activate();

    fl_g->choice_cfg_act_icy->activate();

    // make added icy data the active icy entry
    fl_g->choice_cfg_act_icy->value(i);
    choice_cfg_act_icy_cb();
}

void button_add_icy_cancel_cb(void)
{
    fl_g->input_add_icy_name->value("");
    fl_g->input_add_icy_desc->value("");
    fl_g->input_add_icy_url->value("");
    fl_g->input_add_icy_genre->value("");
    fl_g->input_add_icy_irc->value("");
    fl_g->input_add_icy_icq->value("");
    fl_g->input_add_icy_aim->value("");
    fl_g->check_add_icy_pub->value(0);
    fl_g->window_add_icy->hide();
}

void button_cfg_edit_icy_cb(void)
{
    if (cfg.main.num_of_icy < 1) {
        return;
    }

    int icy = fl_g->choice_cfg_act_icy->value();

    fl_g->window_add_icy->label(_("Edit Server Infos"));

    fl_g->button_add_icy_add->hide();
    fl_g->button_add_icy_save->show();

    fl_g->input_add_icy_name->value(cfg.icy[icy]->name);
    fl_g->input_add_icy_desc->value(cfg.icy[icy]->desc);
    fl_g->input_add_icy_genre->value(cfg.icy[icy]->genre);
    fl_g->input_add_icy_url->value(cfg.icy[icy]->url);
    fl_g->input_add_icy_irc->value(cfg.icy[icy]->irc);
    fl_g->input_add_icy_icq->value(cfg.icy[icy]->icq);
    fl_g->input_add_icy_aim->value(cfg.icy[icy]->aim);

    if (!strcmp(cfg.icy[icy]->pub, "1")) {
        fl_g->check_add_icy_pub->value(1);
    }
    else {
        fl_g->check_add_icy_pub->value(0);
    }

    fl_g->check_expand_variables->value(cfg.icy[icy]->expand_variables);

    fl_g->window_add_icy->position(fl_g->window_cfg->x(), fl_g->window_cfg->y());

    // give the "name" input field the input focus
    fl_g->input_add_icy_name->take_focus();
    fl_g->window_add_icy->show();
}

void choice_cfg_dev_cb(void)
{
    char info_buf[256];
    int new_dev_num = fl_g->choice_cfg_dev->value();
    int prev_dev_num = cfg.audio.dev_num;

    if (cfg.audio.dev2_num >= 0 && cfg.audio.pcm_list[cfg.audio.dev2_num]->is_asio && cfg.audio.pcm_list[new_dev_num]->is_asio) {
        fl_alert(_(
            "Primary and secondary audio device are both ASIO devices.\nYou can not use two ASIO devices at the same time.\nPlease select a different device.\n"));
        // Fall back to previous selected secondary device
        fl_g->choice_cfg_dev->value(prev_dev_num);
        return;
    }

    // save current device name to config struct
    cfg.audio.dev_name = (char *)realloc(cfg.audio.dev_name, strlen(cfg.audio.pcm_list[new_dev_num]->name) + 1);
    strcpy(cfg.audio.dev_name, cfg.audio.pcm_list[new_dev_num]->name);

    // In case the previous selected audio device had only 1 input channel but the new selected audio device has more than 1,
    // select channel 1 and 2 by default for the new device instead of 1 and 1 to prevent that the user unintentionally streams the
    // left channel in both stereo channels
    if ((cfg.audio.pcm_list[new_dev_num]->num_of_channels > 1) && (cfg.audio.left_ch == 1) && cfg.audio.right_ch == 1) {
        cfg.audio.left_ch = 1;
        cfg.audio.right_ch = 2;
    }

    cfg.audio.dev_num = new_dev_num;
    update_samplerates_list();
    if (snd_reopen_streams() != 0) {
        fl_alert(_("butt could not open selected audio device.\nPlease try another device.\n"));

        // Fall back to previous selected primary device
        fl_g->choice_cfg_dev2->value(prev_dev_num);
        cfg.audio.dev_num = prev_dev_num;
        cfg.audio.dev_name = (char *)realloc(cfg.audio.dev_name, strlen(fl_g->choice_cfg_dev->text()) + 1);
        strcpy(cfg.audio.dev_name, fl_g->choice_cfg_dev->text());
        update_samplerates_list();
        if (snd_reopen_streams() != 0) {
            return;
        }
    }

    update_channel_lists();

    snprintf(info_buf, sizeof(info_buf), _("Primary device:\n%s\n"), cfg.audio.dev_name);
    print_info(info_buf, 1);
}

void choice_cfg_dev2_cb(void)
{
    char info_buf[256];
    int new_dev2_num = fl_g->choice_cfg_dev2->value() - 1;
    int prev_dev2_num = cfg.audio.dev2_num;

    if (new_dev2_num == -1) {
        cfg.audio.dev2_name = (char *)realloc(cfg.audio.dev2_name, strlen(fl_g->choice_cfg_dev2->text()) + 1);
        strcpy(cfg.audio.dev2_name, fl_g->choice_cfg_dev2->text());
    }
    else {
        if (cfg.audio.pcm_list[new_dev2_num]->is_asio && cfg.audio.pcm_list[cfg.audio.dev_num]->is_asio) {
            fl_alert(_(
                "Primary and secondary audio device are both ASIO devices.\nYou can not use two ASIO devices at the same time.\nPlease select a different device.\n"));
            // Fall back to previous selected secondary device
            fl_g->choice_cfg_dev2->value(prev_dev2_num + 1);
            return;
        }

        cfg.audio.dev2_name = (char *)realloc(cfg.audio.dev2_name, strlen(cfg.audio.pcm_list[new_dev2_num]->name) + 1);
        strcpy(cfg.audio.dev2_name, cfg.audio.pcm_list[new_dev2_num]->name);

        // In case the previous selected audio device had only 1 input channel but the new selected audio device has more than 1,
        // select channel 1 and 2 by default for the new device instead of 1 and 1 to prevent that the user unintentionally streams the
        // left channel in both stereo channels
        if ((cfg.audio.pcm_list[new_dev2_num]->num_of_channels > 1) && (cfg.audio.left_ch2 == 1) && cfg.audio.right_ch2 == 1) {
            cfg.audio.left_ch2 = 1;
            cfg.audio.right_ch2 = 2;
        }
    }

    cfg.audio.dev2_num = new_dev2_num;
    if (snd_reopen_streams() != 0) {
        fl_alert(_("butt could not open secondary audio device.\nPlease try another device.\n"));

        // Fall back to previous selected secondary device
        fl_g->choice_cfg_dev2->value(prev_dev2_num + 1);
        cfg.audio.dev2_num = prev_dev2_num;
        cfg.audio.dev2_name = (char *)realloc(cfg.audio.dev2_name, strlen(fl_g->choice_cfg_dev2->text()) + 1);
        strcpy(cfg.audio.dev2_name, fl_g->choice_cfg_dev2->text());
        if (snd_reopen_streams() != 0) {
            return;
        }
    }

    update_channel_lists();

    snprintf(info_buf, sizeof(info_buf), _("Secondary device:\n%s\n"), cfg.audio.dev2_name);
    print_info(info_buf, 1);
}

void button_cfg_rescan_devices_cb(void)
{
    if (connected || recording) {
        return;
    }

    fl_g->choice_cfg_dev->deactivate();
    fl_g->choice_cfg_dev2->deactivate();
    fl_g->button_cfg_rescan_devices->deactivate();
    Fl::check(); // Force UI update

    int dev_count;
    char *current_device = strdup(cfg.audio.pcm_list[cfg.audio.dev_num]->name);
    char *current_device2 = NULL;
    if (cfg.audio.dev2_num >= 0) {
        current_device2 = strdup(cfg.audio.pcm_list[cfg.audio.dev2_num]->name);
    }

    snd_close_streams();

    // Portaudio must be terminated and initialized again to detect new/missing devices
    snd_close_portaudio();
    snd_free_device_list(cfg.audio.pcm_list, cfg.audio.dev_count);
    snd_init();

    cfg.audio.pcm_list = snd_get_devices(&dev_count);
    cfg.audio.dev_count = dev_count;

    fl_g->choice_cfg_dev->clear();
    fl_g->choice_cfg_dev2->clear();
    fl_g->choice_cfg_dev->textsize(14);
    fl_g->choice_cfg_dev2->textsize(14);

    fl_g->choice_cfg_dev2->add(_("None"));
    for (int i = 0; i < cfg.audio.dev_count; i++) {
        unsigned long dev_name_len = strlen(cfg.audio.pcm_list[i]->name) + 10;
        char *dev_name = (char *)malloc(dev_name_len);

        snprintf(dev_name, dev_name_len, "%d: %s", i, cfg.audio.pcm_list[i]->name);
        fl_g->choice_cfg_dev->add(dev_name);
        fl_g->choice_cfg_dev2->add(dev_name);
        free(dev_name);
    }

    cfg.audio.dev_num = snd_get_dev_num_by_name(current_device);
    free(current_device);

    if (current_device2 != NULL) {
        cfg.audio.dev2_num = snd_get_dev_num_by_name(current_device2);
        free(current_device2);
    }

    snd_open_streams();

    fl_g->choice_cfg_dev->value(cfg.audio.dev_num);
    fl_g->choice_cfg_dev2->value(cfg.audio.dev2_num + 1);
    fl_g->choice_cfg_dev->take_focus();

    fl_g->choice_cfg_dev->activate();
    fl_g->choice_cfg_dev2->activate();
    fl_g->button_cfg_rescan_devices->activate();
}

void radio_cfg_ID_cb(void)
{
    cfg.audio.dev_remember = REMEMBER_BY_ID;
}

void radio_cfg_name_cb(void)
{
    cfg.audio.dev_remember = REMEMBER_BY_NAME;
    // save current device names to config struct
    cfg.audio.dev_name = (char *)realloc(cfg.audio.dev_name, strlen(cfg.audio.pcm_list[cfg.audio.dev_num]->name) + 1);
    strcpy(cfg.audio.dev_name, cfg.audio.pcm_list[cfg.audio.dev_num]->name);

    if (cfg.audio.dev2_num >= 0) {
        cfg.audio.dev2_name = (char *)realloc(cfg.audio.dev2_name, strlen(cfg.audio.pcm_list[cfg.audio.dev2_num]->name) + 1);
        strcpy(cfg.audio.dev2_name, cfg.audio.pcm_list[cfg.audio.dev2_num]->name);
    }
}

void choice_cfg_left_channel_cb(void)
{
    cfg.audio.left_ch = fl_g->choice_cfg_left_channel->value() + 1;
}

void choice_cfg_right_channel_cb(void)
{
    cfg.audio.right_ch = fl_g->choice_cfg_right_channel->value() + 1;
}

void choice_cfg_left_channel2_cb(void)
{
    cfg.audio.left_ch2 = fl_g->choice_cfg_left_channel2->value() + 1;
}

void choice_cfg_right_channel2_cb(void)
{
    cfg.audio.right_ch2 = fl_g->choice_cfg_right_channel2->value() + 1;
}

void choice_cfg_codec_mp3_cb(void)
{
    resampler_ensure_supported(CHOICE_MP3, codec_cfg_from_name(cfg.rec.codec), 1);
    rebuild_resampler_choices();
    prepare_bitrate_for_codec_switch(CHOICE_MP3, 0);
    lame_stream.samplerate_in = snd_get_stream_samplerate();
    update_stream_bitrate_list(CHOICE_MP3);
    lame_stream.bitrate = cfg.audio.bitrate;

    if (lame_enc_reinit(&lame_stream) != 0) {
        print_info(_("MP3 encoder doesn't support current\n"
                     "Sample-/Bitrate combination"),
                   1);

        if (!strcmp(cfg.audio.codec, "ogg")) {
            fl_g->choice_cfg_codec->value(codec_cfg_to_ui(CHOICE_OGG));
        }
        else if (!strcmp(cfg.audio.codec, "opus")) {
            fl_g->choice_cfg_codec->value(codec_cfg_to_ui(CHOICE_OPUS));
        }
        else if (!strcmp(cfg.audio.codec, "aac")) {
            fl_g->choice_cfg_codec->value(codec_cfg_to_ui(CHOICE_AAC));
        }
        else if (!strcmp(cfg.audio.codec, "flac")) {
            fl_g->choice_cfg_codec->value(codec_cfg_to_ui(CHOICE_FLAC));
        }
        else if (!strcmp(cfg.audio.codec, "wav")) {
            fl_g->choice_cfg_codec->value(codec_cfg_to_ui(CHOICE_WAV));
        }

        return;
    }

    strcpy(cfg.audio.codec, "mp3");
    update_codec_samplerates();
    print_info(_("Stream codec set to mp3"), 0);

    fl_g->choice_cfg_bitrate->activate();
    fl_g->choice_cfg_bitrate->show();
    update_aac_gui_state();
}

void choice_cfg_codec_ogg_cb(void)
{
    resampler_ensure_supported(CHOICE_OGG, codec_cfg_from_name(cfg.rec.codec), 1);
    rebuild_resampler_choices();
    prepare_bitrate_for_codec_switch(CHOICE_OGG, 0);
    vorbis_stream.samplerate = snd_get_stream_samplerate();
    update_stream_bitrate_list(CHOICE_OGG);
    vorbis_reinit_adapt(0);

    strcpy(cfg.audio.codec, "ogg");
    update_codec_samplerates();
    print_info(_("Stream codec set to ogg/vorbis"), 0);
    fl_g->choice_cfg_bitrate->activate();
    fl_g->choice_cfg_bitrate->show();
    update_aac_gui_state();
}

void choice_cfg_codec_opus_cb(void)
{
    resampler_ensure_supported(CHOICE_OPUS, codec_cfg_from_name(cfg.rec.codec), 1);
    rebuild_resampler_choices();
    prepare_bitrate_for_codec_switch(CHOICE_OPUS, 0);
    opus_stream.samplerate = snd_get_stream_samplerate();
    update_stream_bitrate_list(CHOICE_OPUS);
    opus_stream.bitrate = cfg.audio.bitrate * 1000;

    if (opus_enc_reinit(&opus_stream) != 0) {
        print_info(_("Opus encoder doesn't support current\n"
                     "Sample-/Bitrate combination"),
                   1);

        if (!strcmp(cfg.audio.codec, "mp3")) {
            fl_g->choice_cfg_codec->value(codec_cfg_to_ui(CHOICE_MP3));
        }
        else if (!strcmp(cfg.audio.codec, "ogg")) {
            fl_g->choice_cfg_codec->value(codec_cfg_to_ui(CHOICE_OGG));
        }
        else if (!strcmp(cfg.audio.codec, "aac")) {
            fl_g->choice_cfg_codec->value(codec_cfg_to_ui(CHOICE_AAC));
        }
        else if (!strcmp(cfg.audio.codec, "flac")) {
            fl_g->choice_cfg_codec->value(codec_cfg_to_ui(CHOICE_FLAC));
        }
        else if (!strcmp(cfg.audio.codec, "wav")) {
            fl_g->choice_cfg_codec->value(codec_cfg_to_ui(CHOICE_WAV));
        }

        return;
    }

    strcpy(cfg.audio.codec, "opus");
    update_codec_samplerates();
    fl_g->choice_cfg_bitrate->activate();
    fl_g->choice_cfg_bitrate->show();
    update_aac_gui_state();
}

void choice_cfg_codec_aac_cb(void)
{
#ifdef HAVE_LIBFDK_AAC
    if (g_aac_lib_available == 0 && g_xhe_lib_available == 0) {
        fl_g->window_missing_aac_lib->position(fl_g->window_cfg->x(), fl_g->window_cfg->y() + fl_g->window_cfg->h() / 2);
        fl_g->window_missing_aac_lib->show();
        if (!strcmp(cfg.audio.codec, "ogg")) {
            fl_g->choice_cfg_codec->value(codec_cfg_to_ui(CHOICE_OGG));
        }
        else if (!strcmp(cfg.audio.codec, "opus")) {
            fl_g->choice_cfg_codec->value(codec_cfg_to_ui(CHOICE_OPUS));
        }
        else if (!strcmp(cfg.audio.codec, "mp3")) {
            fl_g->choice_cfg_codec->value(codec_cfg_to_ui(CHOICE_MP3));
        }
        else if (!strcmp(cfg.audio.codec, "flac")) {
            fl_g->choice_cfg_codec->value(codec_cfg_to_ui(CHOICE_FLAC));
        }
        else if (!strcmp(cfg.audio.codec, "wav")) {
            fl_g->choice_cfg_codec->value(codec_cfg_to_ui(CHOICE_WAV));
        }

        return;
    }

    resampler_ensure_supported(CHOICE_AAC, codec_cfg_from_name(cfg.rec.codec), 1);
    rebuild_resampler_choices();
    update_stream_bitrate_list(CHOICE_AAC);
    sync_aac_stream_from_cfg();

    if (aac_enc_reinit(&aac_stream) != 0) {
        int old_b = cfg.audio.bitrate;
        int recovered = 0;
        int fb = 128;
        if (old_b != fb && bitrate_allowed_for_codec(CHOICE_AAC, 0, fb)) {
            cfg.audio.bitrate = fb;
            sync_aac_stream_from_cfg();
            if (aac_enc_reinit(&aac_stream) == 0) {
                log_bitrate_failsafe(old_b, fb, CHOICE_AAC);
                recovered = 1;
            }
            else {
                cfg.audio.bitrate = old_b;
                sync_aac_stream_from_cfg();
                aac_enc_reinit(&aac_stream);
            }
        }
        if (!recovered) {
            print_info(_("AAC encoder doesn't support current\n"
                         "Sample-/Bitrate combination"),
                       1);

            if (!strcmp(cfg.audio.codec, "ogg")) {
                fl_g->choice_cfg_codec->value(codec_cfg_to_ui(CHOICE_OGG));
            }
            else if (!strcmp(cfg.audio.codec, "opus")) {
                fl_g->choice_cfg_codec->value(codec_cfg_to_ui(CHOICE_OPUS));
            }
            else if (!strcmp(cfg.audio.codec, "mp3")) {
                fl_g->choice_cfg_codec->value(codec_cfg_to_ui(CHOICE_MP3));
            }
            else if (!strcmp(cfg.audio.codec, "flac")) {
                fl_g->choice_cfg_codec->value(codec_cfg_to_ui(CHOICE_FLAC));
            }

            return;
        }
    }

    strcpy(cfg.audio.codec, "aac");
    update_codec_samplerates();
    print_info(_("Stream codec set to aac"), 0);
    fl_g->choice_cfg_bitrate->activate();
    fl_g->choice_cfg_bitrate->show();
    update_aac_gui_state();
#endif
}

void choice_cfg_codec_flac_cb(void)
{
    resampler_ensure_supported(CHOICE_FLAC, codec_cfg_from_name(cfg.rec.codec), 1);
    rebuild_resampler_choices();
    flac_stream.samplerate = snd_get_stream_samplerate();
    if (flac_enc_reinit(&flac_stream) != 0) {
        print_info(_("ERROR: While initializing flac settings"), 1);

        if (!strcmp(cfg.audio.codec, "mp3")) {
            fl_g->choice_cfg_codec->value(codec_cfg_to_ui(CHOICE_MP3));
        }
        else if (!strcmp(cfg.audio.codec, "ogg")) {
            fl_g->choice_cfg_codec->value(codec_cfg_to_ui(CHOICE_OGG));
        }
        else if (!strcmp(cfg.audio.codec, "opus")) {
            fl_g->choice_cfg_codec->value(codec_cfg_to_ui(CHOICE_OPUS));
        }
        else if (!strcmp(cfg.audio.codec, "aac")) {
            fl_g->choice_cfg_codec->value(codec_cfg_to_ui(CHOICE_AAC));
        }
        else if (!strcmp(cfg.audio.codec, "wav")) {
            fl_g->choice_cfg_codec->value(codec_cfg_to_ui(CHOICE_WAV));
        }

        return;
    }
    strcpy(cfg.audio.codec, "flac");
    update_codec_samplerates();
    print_info(_("Stream codec set to flac"), 0);

    fl_g->choice_cfg_bitrate->hide();
    fl_g->window_cfg->redraw();
    sync_codec_tabs_from_main();
}

void choice_cfg_codec_wav_cb(void)
{
    resampler_ensure_supported(CHOICE_WAV, codec_cfg_from_name(cfg.rec.codec), 1);
    rebuild_resampler_choices();
    
    strcpy(cfg.audio.codec, "wav");
    update_codec_samplerates();
    print_info(_("Stream codec set to wav (experimental)"), 0);

    fl_g->choice_cfg_bitrate->hide();
    fl_g->window_cfg->redraw();
    sync_codec_tabs_from_main();
}

void choice_rec_codec_mp3_cb(void)
{
    resampler_ensure_supported(codec_cfg_from_name(cfg.audio.codec), CHOICE_MP3, 1);
    rebuild_resampler_choices();
    prepare_bitrate_for_codec_switch(CHOICE_MP3, 1);
    lame_rec.samplerate_in = snd_get_rec_samplerate();
    update_rec_bitrate_list(CHOICE_MP3);
    lame_rec.bitrate = cfg.rec.bitrate;

    if (lame_enc_reinit(&lame_rec) != 0) {
        print_info(_("MP3 encoder doesn't support current\n"
                     "Sample-/Bitrate combination"),
                   1);

        // fall back to old rec codec
        if (!strcmp(cfg.rec.codec, "ogg")) {
            fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_OGG));
        }
        else if (!strcmp(cfg.rec.codec, "wav")) {
            fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_WAV));
        }
        else if (!strcmp(cfg.rec.codec, "opus")) {
            fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_OPUS));
        }
        else if (!strcmp(cfg.rec.codec, "aac")) {
            fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_AAC));
        }
        else if (!strcmp(cfg.rec.codec, "flac")) {
            fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_FLAC));
        }

        return;
    }
    strcpy(cfg.rec.codec, "mp3");
    update_codec_samplerates();

    // check if the extension of the filename matches
    // the current selected codec
    test_file_extension();

    print_info(_("Record codec set to mp3"), 0);
    fl_g->choice_rec_bitrate->activate();
    fl_g->choice_rec_bitrate->show();
    update_aac_gui_state();
}

void choice_rec_codec_ogg_cb(void)
{
    resampler_ensure_supported(codec_cfg_from_name(cfg.audio.codec), CHOICE_OGG, 1);
    rebuild_resampler_choices();
    prepare_bitrate_for_codec_switch(CHOICE_OGG, 1);
    vorbis_rec.samplerate = snd_get_rec_samplerate();
    update_rec_bitrate_list(CHOICE_OGG);
    vorbis_reinit_adapt(1);
    strcpy(cfg.rec.codec, "ogg");
    update_codec_samplerates();

    // check if the extension of the filename matches
    // the current selected codec
    test_file_extension();

    print_info(_("Record codec set to ogg/vorbis"), 0);
    fl_g->choice_rec_bitrate->activate();
    fl_g->choice_rec_bitrate->show();
    update_aac_gui_state();
}

void choice_rec_codec_opus_cb(void)
{
    resampler_ensure_supported(codec_cfg_from_name(cfg.audio.codec), CHOICE_OPUS, 1);
    rebuild_resampler_choices();
    prepare_bitrate_for_codec_switch(CHOICE_OPUS, 1);
    opus_rec.samplerate = snd_get_rec_samplerate();
    update_rec_bitrate_list(CHOICE_OPUS);
    opus_rec.bitrate = cfg.rec.bitrate * 1000;

    if (opus_enc_reinit(&opus_rec) != 0) {
        print_info(_("Opus encoder doesn't support current\n"
                     "Sample-/Bitrate combination"),
                   1);

        if (!strcmp(cfg.rec.codec, "mp3")) {
            fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_MP3));
        }
        else if (!strcmp(cfg.rec.codec, "wav")) {
            fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_WAV));
        }
        else if (!strcmp(cfg.rec.codec, "ogg")) {
            fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_OGG));
        }
        else if (!strcmp(cfg.rec.codec, "aac")) {
            fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_AAC));
        }
        else if (!strcmp(cfg.rec.codec, "flac")) {
            fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_FLAC));
        }

        return;
    }
    strcpy(cfg.rec.codec, "opus");
    update_codec_samplerates();

    // check if the extension of the filename matches
    // the current selected codec
    test_file_extension();

    print_info(_("Record codec set to opus"), 0);
    fl_g->choice_rec_bitrate->activate();
    fl_g->choice_rec_bitrate->show();
    update_aac_gui_state();
}

void choice_rec_codec_aac_cb(void)
{
#ifdef HAVE_LIBFDK_AAC
    if (g_aac_lib_available == 0 && g_xhe_lib_available == 0) {
        fl_g->window_missing_aac_lib->position(fl_g->window_cfg->x(), fl_g->window_cfg->y() + fl_g->window_cfg->h() / 2);
        fl_g->window_missing_aac_lib->show();

        if (!strcmp(cfg.rec.codec, "ogg")) {
            fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_OGG));
        }
        else if (!strcmp(cfg.rec.codec, "opus")) {
            fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_OPUS));
        }
        else if (!strcmp(cfg.rec.codec, "mp3")) {
            fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_MP3));
        }
        else if (!strcmp(cfg.rec.codec, "flac")) {
            fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_FLAC));
        }
        else if (!strcmp(cfg.rec.codec, "wav")) {
            fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_WAV));
        }

        return;
    }

    resampler_ensure_supported(codec_cfg_from_name(cfg.audio.codec), CHOICE_AAC, 1);
    rebuild_resampler_choices();
    update_rec_bitrate_list(CHOICE_AAC);
    sync_aac_rec_from_cfg();
    if (aac_enc_reinit(&aac_rec) != 0) {
        int old_b = cfg.rec.bitrate;
        int recovered = 0;
        int fb = 128;
        if (old_b != fb && bitrate_allowed_for_codec(CHOICE_AAC, 1, fb)) {
            cfg.rec.bitrate = fb;
            sync_aac_rec_from_cfg();
            if (aac_enc_reinit(&aac_rec) == 0) {
                log_bitrate_failsafe(old_b, fb, CHOICE_AAC);
                recovered = 1;
            }
            else {
                cfg.rec.bitrate = old_b;
                sync_aac_rec_from_cfg();
                aac_enc_reinit(&aac_rec);
            }
        }
        if (!recovered) {
            print_info(_("AAC encoder doesn't support current\n"
                         "Sample-/Bitrate combination"),
                       1);

            // fall back to old rec codec
            if (!strcmp(cfg.rec.codec, "ogg")) {
                fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_OGG));
            }
            else if (!strcmp(cfg.rec.codec, "wav")) {
                fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_WAV));
            }
            else if (!strcmp(cfg.rec.codec, "opus")) {
                fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_OPUS));
            }
            else if (!strcmp(cfg.rec.codec, "flac")) {
                fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_FLAC));
            }
            else if (!strcmp(cfg.rec.codec, "mp3")) {
                fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_MP3));
            }

            return;
        }
    }
    strcpy(cfg.rec.codec, "aac");
    update_codec_samplerates();

    // check if the extension of the filename matches
    // the current selected codec
    test_file_extension();

    print_info(_("Record codec set to aac"), 0);
    fl_g->choice_rec_bitrate->activate();
    fl_g->choice_rec_bitrate->show();
    update_aac_gui_state();
#endif
}

void choice_rec_codec_flac_cb(void)
{
    resampler_ensure_supported(codec_cfg_from_name(cfg.audio.codec), CHOICE_FLAC, 1);
    rebuild_resampler_choices();
    flac_rec.samplerate = snd_get_rec_samplerate();
    if (flac_enc_reinit(&flac_rec) != 0) {
        print_info(_("ERROR: While initializing flac settings"), 1);

        if (!strcmp(cfg.rec.codec, "mp3")) {
            fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_MP3));
        }
        else if (!strcmp(cfg.rec.codec, "ogg")) {
            fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_OGG));
        }
        else if (!strcmp(cfg.rec.codec, "opus")) {
            fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_OPUS));
        }
        else if (!strcmp(cfg.rec.codec, "wav")) {
            fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_WAV));
        }
        else if (!strcmp(cfg.rec.codec, "aac")) {
            fl_g->choice_rec_codec->value(codec_cfg_to_ui(CHOICE_AAC));
        }

        return;
    }
    strcpy(cfg.rec.codec, "flac");
    update_codec_samplerates();

    // check if the extension of the filename matches
    // the current selected codec
    test_file_extension();

    print_info(_("Record codec set to flac"), 0);
    fl_g->choice_rec_bitrate->hide();
    fl_g->window_cfg->redraw();
    sync_codec_tabs_from_main();
}

void choice_rec_codec_wav_cb(void)
{
    resampler_ensure_supported(codec_cfg_from_name(cfg.audio.codec), CHOICE_WAV, 1);
    rebuild_resampler_choices();
    
    fl_g->choice_rec_bitrate->hide();
    fl_g->window_cfg->redraw();

    strcpy(cfg.rec.codec, "wav");
    update_codec_samplerates();

    // check if the extension of the filename matches
    // the current selected codec
    test_file_extension();

    print_info(_("Record codec set to wav"), 0);
    sync_codec_tabs_from_main();
}

void input_tls_cert_file_cb(void)
{
    cfg.tls.cert_file = (char *)realloc(cfg.tls.cert_file, strlen(fl_g->input_tls_cert_file->value()) + 1);

    strcpy(cfg.tls.cert_file, fl_g->input_tls_cert_file->value());
    fl_g->input_tls_cert_file->tooltip(cfg.tls.cert_file);
}

void input_tls_cert_dir_cb(void)
{
    int len = strlen(fl_g->input_tls_cert_dir->value());

    cfg.tls.cert_dir = (char *)realloc(cfg.tls.cert_dir, len + 2);

    strcpy(cfg.tls.cert_dir, fl_g->input_tls_cert_dir->value());

#ifdef WIN32 // Replace all "Windows slashes" with "unix slashes"
    strrpl(&cfg.tls.cert_dir, (char *)"\\", (char *)"/", MODE_ALL);
#endif

    // Append an '/' if there isn't one
    if ((len > 0) && (cfg.tls.cert_dir[len - 1] != '/')) {
        strcat(cfg.tls.cert_dir, "/");
    }

    fl_g->input_tls_cert_dir->value(cfg.tls.cert_dir);
    fl_g->input_tls_cert_dir->tooltip(cfg.tls.cert_dir);
}

void button_tls_browse_file_cb(void)
{
    Fl_My_Native_File_Chooser nfc;
    nfc.title(_("Select certificate file..."));
    nfc.type(Fl_My_Native_File_Chooser::BROWSE_FILE);

    switch (nfc.show()) {
    case -1:
        fl_alert(_("ERROR: %s"), nfc.errmsg());
        break;
    case 1:
        break; // cancel pressed
    default:
        fl_g->input_tls_cert_file->value(nfc.filename());
        input_tls_cert_file_cb();
    }
}

void button_tls_browse_dir_cb(void)
{
    Fl_My_Native_File_Chooser nfc;
    nfc.title(_("Select certificate directory..."));
    nfc.type(Fl_My_Native_File_Chooser::BROWSE_DIRECTORY);
    nfc.options(Fl_My_Native_File_Chooser::NEW_FOLDER);

    nfc.directory(fl_g->input_tls_cert_dir->value());

    switch (nfc.show()) {
    case -1:
        fl_alert(_("ERROR: %s"), nfc.errmsg()); // error
        break;
    case 1:
        break; // cancel pressed
    default:
        fl_g->input_tls_cert_dir->value(nfc.filename());
        input_tls_cert_dir_cb();
        break;
    }
}

void ILM216_cb(void)
{
    if (Fl::event_button() == 1) // left mouse button
    {
        // change the display mode only when connected or recording
        // this will prevent confusing the user
        if (!connected && !recording) {
            return;
        }

        switch (display_info) {
        case STREAM_TIME:
            if (recording) {
                display_info = REC_TIME;
            }
            else {
                display_info = SENT_DATA;
                cfg.gui.default_stream_info = display_info;
            }
            break;

        case REC_TIME:
            if (connected) {
                display_info = SENT_DATA;
                cfg.gui.default_stream_info = display_info;
            }
            else {
                display_info = REC_DATA;
            }
            break;

        case SENT_DATA:
            display_info = STREAM_STATE;
            cfg.gui.default_stream_info = display_info;
            break;

        case STREAM_STATE:
            if (recording) {
                display_info = REC_DATA;
            }
            else {
                display_info = STREAM_TIME;
                cfg.gui.default_stream_info = display_info;
            }
            break;

        case REC_DATA:
            if (connected) {
                display_info = STREAM_TIME;
                cfg.gui.default_stream_info = display_info;
            }
            else {
                display_info = REC_TIME;
            }
        }
    }
    /* if(Fl::event_button() == 3) //right mouse button
     {
         uchar r, g, b;

         Fl_Color bg, txt;
         bg  = (Fl_Color)cfg.main.bg_color;
         txt = (Fl_Color)cfg.main.txt_color;

         //Set the r g b values the color_chooser should start with
         r = (bg & 0xFF000000) >> 24;
         g = (bg & 0x00FF0000) >> 16;
         b = (bg & 0x0000FF00) >>  8;

         fl_color_chooser((const char*)"select background color", r, g, b);

         //The color_chooser changes the r, g, b, values to selected color
         cfg.main.bg_color = fl_rgb_color(r, g, b);

         fl_g->lcd->redraw();

         r = (txt & 0xFF000000) >> 24;
         g = (txt & 0x00FF0000) >> 16;
         b = (txt & 0x0000FF00) >>  8;

         fl_color_chooser((const char*)"select text color", r, g, b);
         cfg.main.txt_color = fl_rgb_color(r, g, b);

         fl_g->lcd->redraw();


     }*/
}

void button_rec_browse_cb(void)
{
    Fl_My_Native_File_Chooser nfc;
    nfc.title(_("Record to..."));
    nfc.type(Fl_My_Native_File_Chooser::BROWSE_DIRECTORY);
    nfc.options(Fl_My_Native_File_Chooser::NEW_FOLDER);

    nfc.directory(fl_g->input_rec_folder->value());

    switch (nfc.show()) {
    case -1:
        fl_alert(_("ERROR: %s"), nfc.errmsg()); // error
        break;
    case 1:
        break; // cancel
    default:
        fl_g->input_rec_folder->value(nfc.filename());
        input_rec_folder_cb();

        break;
    }
}
void button_rec_split_now_cb(void)
{
    if (recording) {
        split_recording_file();
    }
    else {
        fl_alert(_("File splitting only works if recording is active."));
    }
}

void input_rec_filename_cb(void)
{
    char *tooltip;

    cfg.rec.filename = (char *)realloc(cfg.rec.filename, strlen(fl_g->input_rec_filename->value()) + 1);

    strcpy(cfg.rec.filename, fl_g->input_rec_filename->value());

    // check if the extension of the filename matches
    // the current selected codec
    test_file_extension();

    tooltip = strdup(cfg.rec.filename);

    expand_string(&tooltip);

    fl_g->input_rec_filename->copy_tooltip(tooltip);

    free(tooltip);
}

void input_rec_folder_cb(void)
{
    char *tooltip;
    int len = strlen(fl_g->input_rec_folder->value());

    cfg.rec.folder = (char *)realloc(cfg.rec.folder, len + 2);

    strcpy(cfg.rec.folder, fl_g->input_rec_folder->value());

#ifdef WIN32 // Replace all "Windows slashes" with "unix slashes"
    char *p;
    p = cfg.rec.folder;
    while (*p != '\0') {
        if (*p == '\\') {
            *p = '/';
        }
        p++;
    }
#endif

    // Append an '/' if there isn't one
    if (cfg.rec.folder[len - 1] != '/') {
        strcat(cfg.rec.folder, "/");
    }

    fl_g->input_rec_folder->value(cfg.rec.folder);

    tooltip = strdup(cfg.rec.folder);
    expand_string(&tooltip);
    fl_g->input_rec_folder->copy_tooltip(tooltip);
    free(tooltip);
}

void input_log_filename_cb(void)
{
    cfg.main.log_file = (char *)realloc(cfg.main.log_file, strlen(fl_g->input_log_filename->value()) + 1);

    strcpy(cfg.main.log_file, fl_g->input_log_filename->value());
    fl_g->input_log_filename->tooltip(cfg.main.log_file);
}

void button_cfg_browse_songfile_cb(void)
{
    Fl_My_Native_File_Chooser nfc;
    nfc.title(_("Select Songfile"));
    nfc.type(Fl_My_Native_File_Chooser::BROWSE_FILE);
    switch (nfc.show()) {
    case -1:
        fl_alert(_("ERROR: %s"), nfc.errmsg());
        break;
    case 1:
        break; // cancel
    default:
        fl_g->input_cfg_song_file->value(nfc.filename());
        input_cfg_song_file_cb();
    }
}

void input_cfg_song_file_cb(void)
{
    int len = strlen(fl_g->input_cfg_song_file->value());

    cfg.main.song_path = (char *)realloc(cfg.main.song_path, len + 1);

    strcpy(cfg.main.song_path, fl_g->input_cfg_song_file->value());

#ifdef WIN32 // Replace all "Windows slashes" with "unix slashes"
    char *p;
    p = cfg.main.song_path;
    while (*p != '\0') {
        if (*p == '\\') {
            *p = '/';
        }
        p++;
    }
#endif

    fl_g->input_cfg_song_file->value(cfg.main.song_path);
    fl_g->input_cfg_song_file->tooltip(cfg.main.song_path);
}

void check_gui_attach_cb(void)
{
    if (fl_g->check_gui_attach->value()) {
        cfg.gui.attach = 1;
        Fl::add_timeout(0.1, &cfg_win_pos_timer);
    }
    else {
        cfg.gui.attach = 0;
        Fl::remove_timeout(&cfg_win_pos_timer);
    }
}

void check_gui_ontop_cb(void)
{
    if (fl_g->check_gui_ontop->value()) {
        fl_g->window_main->stay_on_top(1);
        fl_g->window_cfg->stay_on_top(1);
        cfg.gui.ontop = 1;
    }
    else {
        fl_g->window_main->stay_on_top(0);
        fl_g->window_cfg->stay_on_top(0);
        cfg.gui.ontop = 0;
    }
}
void check_gui_hide_log_window_cb(void)
{
    if (fl_g->check_gui_hide_log_window->value()) {
        cfg.gui.hide_log_window = 1;
    }
    else {
        cfg.gui.hide_log_window = 0;
    }
}

void check_gui_disable_log_cb(void)
{
    cfg.main.disable_log = fl_g->check_gui_disable_log->value() ? 1 : 0;
}

void check_gui_crash_logger_cb(void)
{
    cfg.gui.crash_logger = fl_g->check_gui_crash_logger->value() ? 0 : 1;
    butt_set_crash_logger_enabled(cfg.gui.crash_logger);
}

void check_gui_remember_pos_cb(void)
{
    if (fl_g->check_gui_remember_pos->value()) {
        cfg.gui.remember_pos = 1;
    }
    else {
        cfg.gui.remember_pos = 0;
    }
}

void check_gui_lcd_auto_cb(void)
{
    if (fl_g->check_gui_lcd_auto->value()) {
        cfg.gui.lcd_auto = 1;
    }
    else {
        cfg.gui.lcd_auto = 0;
    }
}

void check_gui_start_minimized_cb(void)
{
    cfg.gui.start_minimized = fl_g->check_gui_start_minimized->value();
}

void check_gui_disable_gain_slider_cb(void)
{
    cfg.gui.disable_gain_slider = fl_g->check_gui_disable_gain_slider->value();

    if (cfg.gui.disable_gain_slider) {
        fl_g->slider_gain->deactivate();
        fl_g->label_n24dB->deactivate();
        fl_g->label_p24dB->deactivate();
        fl_g->slider_gain->tooltip(_("Gain control is disabled. Enable in Settings->GUI"));
    }
    else {
        fl_g->slider_gain->activate();
        fl_g->label_n24dB->activate();
        fl_g->label_p24dB->activate();
        fl_g->slider_gain->tooltip(_("Master Gain"));
    }
}

void check_gui_show_listeners_cb(void)
{
    cfg.gui.show_listeners = fl_g->check_gui_show_listeners->value();

    if (connected) {
        if (cfg.gui.show_listeners) {
            static int reset = 1;
            Fl::remove_timeout(&request_listener_count_timer);
            Fl::add_timeout(0.5, &request_listener_count_timer, &reset);
        }
        else {
            Fl::remove_timeout(&request_listener_count_timer);
            fl_g->label_current_listeners->hide();
        }
    }
}

void input_gui_listeners_update_rate_cb(void)
{
    int rate = (int)fl_g->input_gui_listeners_update_rate->value();
    if (rate < 1) rate = 1;
    if (rate > 999) rate = 999;
    if (fl_g->input_gui_listeners_update_rate->value() != rate) {
        fl_g->input_gui_listeners_update_rate->value(rate);
    }

    cfg.gui.listeners_update_rate = rate;

    if (cfg.gui.show_listeners) {
        static int reset = 1;
        Fl::remove_timeout(&request_listener_count_timer);
        Fl::add_timeout(0.5, &request_listener_count_timer, &reset);
    }
}

void color_chooser(const char *text, int &cfg_color)
{
    uchar r, g, b;
    Fl_Color c;
    c = (Fl_Color)cfg_color;

    // Set the r g b values the color_chooser should start with
    r = (c & 0xFF000000) >> 24;
    g = (c & 0x00FF0000) >> 16;
    b = (c & 0x0000FF00) >> 8;

    fl_color_chooser(text, r, g, b);

    // The fl_color_chooser sets the r, g, b values to the selected color
    cfg_color = fl_rgb_color(r, g, b);
}

void button_gui_bg_color_cb(void)
{
    color_chooser(_("select background color"), cfg.main.bg_color);

    fl_g->button_gui_bg_color->color(cfg.main.bg_color, fl_lighter((Fl_Color)cfg.main.bg_color));
    fl_g->button_gui_bg_color->redraw();
    fl_g->lcd->redraw();
    fl_g->sponsor_logo->redraw();
}

void button_gui_text_color_cb(void)
{
    color_chooser(_("select text color"), cfg.main.txt_color);

    fl_g->button_gui_text_color->color(cfg.main.txt_color, fl_lighter((Fl_Color)cfg.main.txt_color));
    fl_g->button_gui_text_color->redraw();
    fl_g->lcd->redraw();
    fl_g->sponsor_logo->redraw();
}

void button_gui_vu_low_color_cb(void)
{
    color_chooser("", cfg.gui.vu_low_color);

    fl_g->button_gui_vu_low_color->color(cfg.gui.vu_low_color, fl_lighter((Fl_Color)cfg.gui.vu_low_color));
    fl_g->button_gui_vu_low_color->redraw();
}

void button_gui_vu_mid_color_cb(void)
{
    color_chooser("", cfg.gui.vu_mid_color);

    fl_g->button_gui_vu_mid_color->color(cfg.gui.vu_mid_color, fl_lighter((Fl_Color)cfg.gui.vu_mid_color));
    fl_g->button_gui_vu_mid_color->redraw();
}
void button_gui_vu_high_color_cb(void)
{
    color_chooser("", cfg.gui.vu_high_color);

    fl_g->button_gui_vu_high_color->color(cfg.gui.vu_high_color, fl_lighter((Fl_Color)cfg.gui.vu_high_color));
    fl_g->button_gui_vu_high_color->redraw();
}
void input_gui_vu_mid_range_start_cb(void)
{
    if (fl_g->input_gui_vu_mid_range_start->value() < -54) {
        fl_alert(_("Value must be a number between -54 and 0"));
        fl_g->input_gui_vu_mid_range_start->value(cfg.gui.vu_mid_range_start);
    }
    if (fl_g->input_gui_vu_mid_range_start->value() > 0) {
        fl_alert(_("Value must be a number between -54 and 0"));
        fl_g->input_gui_vu_mid_range_start->value(cfg.gui.vu_mid_range_start);
    }

    cfg.gui.vu_mid_range_start = fl_g->input_gui_vu_mid_range_start->value();
}
void input_gui_vu_high_range_start_cb(void)
{
    if (fl_g->input_gui_vu_high_range_start->value() < -54) {
        fl_alert(_("Value must be a number between -54 and 0"));
        fl_g->input_gui_vu_high_range_start->value(cfg.gui.vu_high_range_start);
    }
    if (fl_g->input_gui_vu_high_range_start->value() > 0) {
        fl_alert(_("Value must be a number between -54 and 0"));
        fl_g->input_gui_vu_high_range_start->value(cfg.gui.vu_high_range_start);
    }

    cfg.gui.vu_high_range_start = fl_g->input_gui_vu_high_range_start->value();
}

void choice_gui_language_cb(void)
{
    lang_id_to_str(fl_g->choice_gui_language->value(), &cfg.gui.lang_str, LANG_MAPPING_NEW);
    fl_alert(_("Please restart butt to apply new language."));
}

void choice_gui_vu_mode_cb(void)
{
    cfg.gui.vu_mode = (fl_g->choice_gui_vu_mode->value() == 0) ? VU_MODE_GRADIENT : VU_MODE_SOLID;
    if (fl_g->vumeter != NULL)
        fl_g->vumeter->redraw();
}

void check_advanced_option01_cb(void)
{
    cfg.gui.option01 = fl_g->check_advanced_option01->value() ? 1 : 0;
    update_advanced_options_gui();
}

void check_advanced_option02_cb(void)
{
    cfg.gui.option02 = fl_g->check_advanced_option02->value() ? 1 : 0;
    update_advanced_options_gui();
}

void check_advanced_option03_cb(void)
{
    cfg.gui.option03 = fl_g->check_advanced_option03->value() ? 1 : 0;
    update_advanced_options_gui();
}

void check_advanced_option04_cb(void)
{
    cfg.gui.option04 = fl_g->check_advanced_option04->value() ? 1 : 0;
    update_advanced_options_gui();
}

void check_stream_wav_enable_cb(void)
{
    cfg.wav_codec_stream.enable_experimental_streaming = fl_g->check_stream_wav_enable->value() ? 1 : 0;
    update_wav_streaming_gui();
}

void check_stream_wav_extra_codecs_cb(void)
{
    cfg.wav_codec_stream.enable_extra_codecs = fl_g->check_stream_wav_extra_codecs->value() ? 1 : 0;
    update_wav_streaming_gui();
}

void check_gui_always_show_vu_tabs_cb(void)
{
    cfg.gui.always_show_vu_tabs = fl_g->check_gui_always_show_vu_tabs->value();

    if (cfg.gui.always_show_vu_tabs == 0) {
        fl_g->invisible_tab_box->enable();
        hide_vu_tabs();
    }
    else {
        fl_g->invisible_tab_box->disable();
        show_vu_tabs();
    }
}

void input_gui_window_title_cb(void)
{
    cfg.gui.window_title = (char *)realloc(cfg.gui.window_title, strlen(fl_g->input_gui_window_title->value()) + 1);
    strcpy(cfg.gui.window_title, fl_g->input_gui_window_title->value());

    if (strlen(cfg.gui.window_title) > 0) {
        fl_g->window_main->label(cfg.gui.window_title);
    }
    else {
        fl_g->window_main->label(BUTT_PRODUCT_STRING);
    }
}

void spinner_gui_screen_scale_cb(void)
{
#if defined(BUTT_HAS_SCREEN_SCALING)
    int percent = (int)fl_g->spinner_gui_screen_scale->value();

    if (percent < 25) {
        percent = 25;
    }
    if (percent > 300) {
        percent = 300;
    }

    cfg.gui.screen_scale = percent;

    float factor = (float)percent / 100.0f;
    for (int s = 0; s < Fl::screen_count(); s++) {
        Fl::screen_scale(s, factor);
    }
#endif
}

void check_cfg_overwrite_existing_files_cb(void)
{
    cfg.rec.overwrite_files = fl_g->check_cfg_overwrite_existing_files->value();
}

void check_cfg_auto_start_rec_cb(void)
{
    cfg.rec.start_rec = fl_g->check_cfg_auto_start_rec->value();
    fl_g->lcd->redraw(); // update the little record icon
    fl_g->sponsor_logo->redraw();
}

void check_cfg_auto_stop_rec_cb(void)
{
    cfg.rec.stop_rec = fl_g->check_cfg_auto_stop_rec->value();
}

void check_cfg_rec_after_launch_cb(void)
{
    cfg.rec.rec_after_launch = fl_g->check_cfg_rec_after_launch->value();
}

void check_cfg_rec_hourly_cb(void)
{
    // cfg.rec.start_rec_hourly = fl_g->check_cfg_rec_hourly->value();
}

void check_cfg_connect_cb(void)
{
    cfg.main.connect_at_startup = fl_g->check_cfg_connect->value();
}

void check_cfg_force_reconnecting_cb(void)
{
    cfg.main.force_reconnecting = fl_g->check_cfg_force_reconnecting->value();
}

void input_cfg_present_level_cb(void)
{
    if (fl_g->input_cfg_present_level->value() < -144) {
        fl_alert(_("Value must be a number between -144.0 and 0"));
        fl_g->input_cfg_present_level->value(-cfg.audio.signal_level);
    }

    if (fl_g->input_cfg_present_level->value() > 0) {
        fl_alert(_("Value must be a number between -144.0 and 0"));
        fl_g->input_cfg_present_level->value(-cfg.audio.signal_level);
    }

    cfg.audio.signal_level = -fl_g->input_cfg_present_level->value();
}

void input_cfg_absent_level_cb(void)
{
    if (fl_g->input_cfg_absent_level->value() < -144) {
        fl_alert(_("Value must be a number between -144.0 and 0"));
        fl_g->input_cfg_absent_level->value(-cfg.audio.silence_level);
    }

    if (fl_g->input_cfg_absent_level->value() > 0) {
        fl_alert(_("Value must be a number between -144.0 and 0"));
        fl_g->input_cfg_absent_level->value(-cfg.audio.silence_level);
    }

    cfg.audio.silence_level = -fl_g->input_cfg_absent_level->value();
}

void check_cfg_disable_signal_detection_cb(void)
{
    cfg.audio.disable_signal_detection = fl_g->check_cfg_disable_signal_detection->value() ? 1 : 0;
}

void check_stream_signal_cb(void)
{
    cfg.main.signal_detection = fl_g->check_stream_signal->value();

    if (cfg.main.signal_detection == 1) {
        if (fl_g->input_cfg_signal->value() < 0.1) {
            fl_g->input_cfg_signal->value(1);
            cfg.main.signal_threshold = fl_g->input_cfg_signal->value();
        }
        reset_stream_signal_detection_timer();
    }
    else {
        Fl::remove_timeout(&stream_signal_timer);
    }
}

void check_stream_silence_cb(void)
{
    cfg.main.silence_detection = fl_g->check_stream_silence->value();

    if (cfg.main.silence_detection == 1) {
        if (fl_g->input_cfg_silence->value() < 0.1) {
            fl_g->input_cfg_silence->value(1);
            cfg.main.silence_threshold = fl_g->input_cfg_silence->value();
        }
        reset_stream_silence_detection_timer();
    }
    else {
        Fl::remove_timeout(&stream_silence_timer);
    }
}

void input_cfg_signal_cb(void)
{
    // Values < 0.1 are not allowed
    if (fl_g->input_cfg_signal->value() < 0.1) {
        fl_g->input_cfg_signal->value(0.1);
    }

    reset_stream_signal_detection_timer();
    cfg.main.signal_threshold = fl_g->input_cfg_signal->value();
}

void input_cfg_silence_cb(void)
{
    // Values < 0.1 are not allowed
    if (fl_g->input_cfg_silence->value() < 0.1) {
        fl_g->input_cfg_silence->value(0.1);
    }

    reset_stream_silence_detection_timer();
    cfg.main.silence_threshold = fl_g->input_cfg_silence->value();
}

void input_cfg_reconnect_delay_cb(void)
{
    cfg.main.reconnect_delay = fl_g->input_cfg_reconnect_delay->value();
}

void check_rec_signal_cb(void)
{
    cfg.rec.signal_detection = fl_g->check_rec_signal->value();

    if (cfg.rec.signal_detection == 1) {
        if (fl_g->input_rec_signal->value() < 0.1) {
            fl_g->input_rec_signal->value(1);
            cfg.rec.signal_threshold = fl_g->input_rec_signal->value();
        }
        reset_record_signal_detection_timer();
    }
    else {
        Fl::remove_timeout(&record_signal_timer);
    }
}

void check_rec_silence_cb(void)
{
    cfg.rec.silence_detection = fl_g->check_rec_silence->value();

    if (cfg.rec.silence_detection == 1) {
        if (fl_g->input_rec_silence->value() < 0.1) {
            fl_g->input_rec_silence->value(1);
            cfg.rec.silence_threshold = fl_g->input_rec_silence->value();
        }
        Fl::remove_timeout(&record_silence_timer);
        Fl::add_timeout(1, &record_silence_timer);
    }
    else {
        Fl::remove_timeout(&record_silence_timer);
    }
}

void input_rec_signal_cb(void)
{
    // Values < 0.1 are not allowed
    if (fl_g->input_rec_signal->value() < 0.1) {
        fl_g->input_rec_signal->value(0.1);
    }

    reset_record_signal_detection_timer();
    cfg.rec.signal_threshold = fl_g->input_rec_signal->value();
}

void input_rec_silence_cb(void)
{
    // Values < 0.1 are not allowed
    if (fl_g->input_rec_silence->value() < 0.1) {
        fl_g->input_rec_silence->value(0.1);
    }

    reset_record_silence_detection_timer();
    cfg.rec.silence_threshold = fl_g->input_rec_silence->value();
}

void check_song_update_active_cb(void)
{
    if (fl_g->check_song_update_active->value()) {
        if (connected) {
            static int reset = 1;
            Fl::remove_timeout(&songfile_timer);
            Fl::add_timeout(0.1, &songfile_timer, &reset);
        }
        cfg.main.song_update = 1;
    }
    else {
        Fl::remove_timeout(&songfile_timer);
        if (cfg.main.song != NULL) {
            free(cfg.main.song);
            cfg.main.song = NULL;
        }
        cfg.main.song_update = 0;
    }
}

void check_read_last_line_cb(void)
{
    cfg.main.read_last_line = fl_g->check_read_last_line->value();
}

void check_sync_to_full_hour_cb(void)
{
    if (fl_g->check_sync_to_full_hour->value()) {
        cfg.rec.sync_to_hour = 1;
    }
    else {
        cfg.rec.sync_to_hour = 0;
    }
}

void slider_gain_cb(void *called_by)
{
    char str[10];
    float gain_db;

    if (called_by != (void *)CB_CALLED_BY_MIDI) {
        cfg.midi.commands[MIDI_CMD_MASTER_GAIN].picked_up = 0;
    }

    // Without redrawing the main window the slider knob is not redrawn correctly
    fl_g->window_main->redraw();

    gain_db = (float)fl_g->slider_gain->value();

    snprintf(str, 10, "%+.1f dB", gain_db);
    fl_g->text_mixer_master_volume->copy_label(str);
    fl_g->slider_mixer_master_gain->value_cb2("dB");

    if (gain_db > -0.1 && gain_db < 0.1) {
        cfg.main.gain = 1;
        fl_g->slider_gain->value(0);
        fl_g->slider_mixer_master_gain->value(0);
    }
    else {
        cfg.main.gain = util_db_to_factor(gain_db);
        fl_g->slider_mixer_master_gain->value(gain_db);
    }

    fl_g->slider_gain->value_cb2("dB");
}

void vu_tabs_cb(void)
{
    const char *active_tab = fl_g->vu_tabs->value()->label();
    if (!strcmp(active_tab, _("Streaming"))) {
        fl_g->label_volume->label(_("Streaming volume"));
        snd_set_vu_level_type(SND_STREAM);
    }
    else {
        fl_g->label_volume->label(_("Recording volume"));
        snd_set_vu_level_type(SND_REC);
    }
}

void input_rec_split_time_cb(void)
{
    // Values < 0 are not allowed
    if (fl_g->input_rec_split_time->value() < 0) {
        fl_g->input_rec_split_time->value(0);
    }

    cfg.rec.split_time = fl_g->input_rec_split_time->value();
}

void button_cfg_export_cb(void)
{
    char *filename;

    Fl_My_Native_File_Chooser nfc;

    nfc.title(_("Export to..."));
    nfc.type(Fl_My_Native_File_Chooser::BROWSE_SAVE_FILE);
    nfc.options(Fl_My_Native_File_Chooser::NEW_FOLDER);

    switch (nfc.show()) {
    case -1:
        fl_alert(_("ERROR: %s"), nfc.errmsg()); // error
        return;
        break;
    case 1:
        return; // cancel
        break;
    default:
        filename = (char *)nfc.filename();
    }

    cfg_write_file(filename);
}

void button_cfg_import_cb(void)
{
    char *filename;
    char info_buf[256];

    Fl_My_Native_File_Chooser nfc;
    nfc.title(_("Import..."));
    nfc.type(Fl_My_Native_File_Chooser::BROWSE_FILE);

    switch (nfc.show()) {
    case -1:
        fl_alert(_("ERROR: %s"), nfc.errmsg()); // error
        return;
        break;
    case 1:
        return; // cancel
        break;
    default:
        filename = (char *)nfc.filename();
        break;
    }

    // read config and initialize config struct
    if (cfg_set_values(filename) != 0) {
        snprintf(info_buf, sizeof(info_buf), _("Could not import config %s"), filename);
        print_info(info_buf, 1);
        return;
    }

    // re-initialize some stuff after config has been successfully imported
    init_main_gui_and_audio();
    fill_cfg_widgets();
    if (snd_reopen_streams() != 0) {
        fl_alert(_("butt could not open selected audio device.\nPlease try another device.\n"));
        return;
    }
    update_channel_lists();

    snprintf(info_buf, sizeof(info_buf), _("Config imported %s"), filename);
    print_info(info_buf, 1);
}

void check_update_at_startup_cb(void)
{
    if (cfg.gui.option01) {
        cfg.main.check_for_update = 0;
        fl_g->check_update_at_startup->value(0);
        return;
    }
    cfg.main.check_for_update = fl_g->check_update_at_startup->value();
}

void check_start_agent_cb(void)
{
    cfg.main.start_agent = fl_g->check_start_agent->value();
}

void button_start_agent_cb(void)
{
#ifdef WIN32
    if (tray_agent_is_running(NULL) == 0) {
        if (tray_agent_start() == 0) {
            tray_agent_send_cmd(TA_START);
            Fl::add_timeout(1, &has_agent_been_started_timer);
        }
    }
    else {
        fl_alert("butt agent is already running.");
    }
#endif
}

void button_stop_agent_cb(void)
{
#ifdef WIN32
    if (tray_agent_is_running(NULL) == 1) {
        tray_agent_stop();
        Fl::add_timeout(1, &has_agent_been_stopped_timer);
    }
    else {
        fl_alert("butt agent is currently not running.");
    }

#endif
}

void check_minimize_to_tray_cb(void)
{
    cfg.main.minimize_to_tray = fl_g->check_minimize_to_tray->value();

    if (cfg.main.minimize_to_tray == 1) {
        fl_g->window_main->minimize_to_tray = true;
    }
    else {
        fl_g->window_main->minimize_to_tray = false;
    }
}

void button_cfg_check_for_updates_cb(void)
{
    if (cfg.gui.option01)
        return;
    int rc;
    char uri[100];
    char *new_version;
    int ret = update_check_for_new_version();

    switch (ret) {
    case UPDATE_NEW_VERSION:
        new_version = update_get_version();
        rc = fl_choice(_("New version available: %s\nYou have version %s"), _("Cancel"), _("Get new version"), NULL, new_version, VERSION);
        if (rc == 1) {
            // snprintf(uri, sizeof(uri)-1, "https://sourceforge.net/projects/butt/files/butt/butt-%s/", new_version);
            snprintf(uri, sizeof(uri) - 1, "https://danielnoethen.de/butt/index.html#_download");
            fl_open_uri(uri);
        }

        break;
    case UPDATE_SOCKET_ERROR:
        fl_alert(_("Could not get update information.\nReason: Network error"));
        break;
    case UPDATE_ILLEGAL_ANSWER:
        fl_alert(_("Could not get update information.\nReason: Unknown answer from server"));
        break;
    case UPDATE_UP_TO_DATE:
        fl_alert(_("You have the latest version!"));
        break;
    default:
        fl_alert(_("Could not get update information.\nReason: Unknown"));
        break;
    }
}

void button_cfg_log_browse_cb(void)
{
    Fl_My_Native_File_Chooser nfc;
    nfc.title(_("Select logfile..."));
    nfc.type(Fl_My_Native_File_Chooser::BROWSE_SAVE_FILE);
    nfc.options(Fl_My_Native_File_Chooser::NEW_FOLDER);

    switch (nfc.show()) {
    case -1:
        fl_alert(_("ERROR: %s"), nfc.errmsg());
        break;
    case 1:
        break; // cancel
    default:
        fl_g->input_log_filename->value(nfc.filename());
        input_log_filename_cb();
    }
}

void window_main_close_cb(bool ask)
{
    if (ask) {
        int ask_stream = connected && cfg.audio.confirm_stop;
        int ask_rec = recording && cfg.rec.confirm_stop;
        if (ask_stream || ask_rec) {
            int ret;
            if (ask_stream && ask_rec) {
                fl_message_title("Streaming");
                ret = fl_choice(_("butt is currently streaming and recording.\n"
                                  "Do you really want to close butt now?"),
                                _("no"), _("yes"), NULL);
            }
            else if (ask_stream) {
                fl_message_title("Streaming");
                ret = fl_choice(_("butt is currently streaming.\n"
                                  "Do you really want to close butt now?"),
                                _("no"), _("yes"), NULL);
            }
            else {
                fl_message_title("Recording");
                ret = fl_choice(_("butt is currently recording.\n"
                                  "Do you really want to close butt now?"),
                                _("no"), _("yes"), NULL);
            }

            if (ret == 0) {
                return;
            }
        }
    }

    stop_recording(false);
    button_disconnect_cb(false);

    command_stop_server();
    if (cfg.gui.remember_pos) {
        int frame_x = 0, frame_y = 0;
        window_outer_frame_offset(fl_g->window_main, &frame_x, &frame_y);
        cfg.gui.x_pos = fl_g->window_main->x_root() - frame_x;
        cfg.gui.y_pos = fl_g->window_main->y_root() - frame_y;
        cfg.gui.window_height = fl_g->window_main->h();
    }

    snd_close_streams();
    snd_close_portaudio();
    cfg_write_file(NULL);
    url_cleanup_curl();
    exit(0);
}

void check_cfg_use_app_cb(void)
{
    if (fl_g->check_cfg_use_app->value()) {
        int app = fl_g->choice_cfg_app->value();
        current_track_app = getCurrentTrackFunctionFromId(app);
        cfg.main.app_update = 1;
        cfg.main.app_update_service = app;

        static int reset = 1;
        Fl::remove_timeout(&app_timer);
        Fl::add_timeout(0.1, &app_timer, &reset);
    }
    else {
        cfg.main.app_update = 0;
        Fl::remove_timeout(&app_timer);

        if (cfg.main.song != NULL) {
            free(cfg.main.song);
            cfg.main.song = NULL;
        }
    }
}

void choice_cfg_app_cb(void)
{
    current_track_app = getCurrentTrackFunctionFromId(fl_g->choice_cfg_app->value());
    cfg.main.app_update_service = fl_g->choice_cfg_app->value();
}

void radio_cfg_artist_title_cb(void)
{
    cfg.main.app_artist_title_order = APP_ARTIST_FIRST;
}

void radio_cfg_title_artist_cb(void)
{
    cfg.main.app_artist_title_order = APP_TITLE_FIRST;
}

void input_cfg_song_url_cb(void)
{
    const char *http = "http://";
    const char *https = "https://";
    const char *url = fl_g->input_cfg_song_url->value();
    int len = strlen(url);

    // Check if the URL starts with either prefix
    if (len > 0 && strncmp(url, http, strlen(http)) != 0 && strncmp(url, https, strlen(https)) != 0) {
        fl_alert(_("The URL must start with either http:// or https://"));
        fl_g->input_cfg_song_url->value(cfg.main.song_update_url);
    }

    cfg.main.song_update_url = (char *)realloc(cfg.main.song_update_url, len + 1);
    strcpy(cfg.main.song_update_url, url);
    fl_g->input_cfg_song_url->tooltip(cfg.main.song_update_url);
}

void input_cfg_url_update_song_interval_cb(void)
{
    if (fl_g->input_cfg_url_update_song_interval->value() < 1 || fl_g->input_cfg_url_update_song_interval->value() > 1000) {
        fl_alert(_("Value must be a number between 1 and 1000"));
        fl_g->input_cfg_url_update_song_interval->value(cfg.main.song_update_url_interval);
        return;
    }

    cfg.main.song_update_url_interval = fl_g->input_cfg_url_update_song_interval->value();
}

void check_cfg_update_from_url_cb(void)
{
    cfg.main.song_update_url_active = fl_g->check_cfg_update_from_url->value();

    if (cfg.main.song_update_url_active) {
        Fl::remove_timeout(&song_url_timer);
        Fl::add_timeout(cfg.main.song_update_url_interval, &song_url_timer);
    }
    else {
        Fl::remove_timeout(&song_url_timer);
    }
}

void choice_cfg_song_delay_cb(void)
{
    cfg.main.song_delay = 2 * fl_g->choice_cfg_song_delay->value();
}

void slider_mixer_primary_device_cb(double val, void *called_by)
{
    if (called_by != (void *)CB_CALLED_BY_MIDI) {
        cfg.midi.commands[MIDI_CMD_PRIMARY_DEV_VOL].picked_up = 0;
    }

    char str[10];
    snprintf(str, 10, "%+.1f dB", val);
    fl_g->text_mixer_primary_device_volume->copy_label(str);
    fl_g->slider_mixer_primary_device->value_cb2("dB"); // updates the tooltip

    if (val > -0.5 && val < 0.5) {
        cfg.mixer.primary_device_gain = 1;
        fl_g->slider_mixer_primary_device->value(0);
    }
    else {
        cfg.mixer.primary_device_gain = util_db_to_factor(val);
    }
}

void slider_mixer_secondary_device_cb(double val, void *called_by)
{
    if (called_by != (void *)CB_CALLED_BY_MIDI) {
        cfg.midi.commands[MIDI_CMD_SECONDARY_DEV_VOL].picked_up = 0;
    }

    char str[10];
    snprintf(str, 10, "%+.1f dB", val);
    fl_g->text_mixer_secondary_device_volume->copy_label(str);
    fl_g->slider_mixer_secondary_device->value_cb2("dB");

    if (val > -0.5 && val < 0.5) {
        cfg.mixer.secondary_device_gain = 1;
        fl_g->slider_mixer_secondary_device->value(0);
    }
    else {
        cfg.mixer.secondary_device_gain = util_db_to_factor(val);
    }
}

void slider_mixer_streaming_gain_cb(double val, void *called_by)
{
    if (called_by != (void *)CB_CALLED_BY_MIDI) {
        cfg.midi.commands[MIDI_CMD_STREAMING_GAIN].picked_up = 0;
    }

    char str[10];
    snprintf(str, 10, "%+.1f dB", val);
    fl_g->text_mixer_streaming_volume->copy_label(str);
    fl_g->slider_mixer_streaming_gain->value_cb2("dB");

    if (val > -0.5 && val < 0.5) {
        cfg.mixer.streaming_gain = 1;
        fl_g->slider_mixer_streaming_gain->value(0);
    }
    else {
        cfg.mixer.streaming_gain = util_db_to_factor(val);
    }
}

void slider_mixer_recording_gain_cb(double val, void *called_by)
{
    if (called_by != (void *)CB_CALLED_BY_MIDI) {
        cfg.midi.commands[MIDI_CMD_RECORDING_GAIN].picked_up = 0;
    }

    char str[10];
    snprintf(str, 10, "%+.1f dB", val);
    fl_g->text_mixer_recording_volume->copy_label(str);
    fl_g->slider_mixer_recording_gain->value_cb2("dB");

    if (val > -0.5 && val < 0.5) {
        cfg.mixer.recording_gain = 1;
        fl_g->slider_mixer_recording_gain->value(0);
    }
    else {
        cfg.mixer.recording_gain = util_db_to_factor(val);
    }
}
void slider_mixer_master_gain_cb(double val, void *called_by)
{
    if (called_by != (void *)CB_CALLED_BY_MIDI) {
        cfg.midi.commands[MIDI_CMD_MASTER_GAIN].picked_up = 0;
    }

    char str[10];
    snprintf(str, 10, "%+.1f dB", val);
    fl_g->text_mixer_master_volume->copy_label(str);
    fl_g->slider_mixer_master_gain->value_cb2("dB");

    if (val > -0.5 && val < 0.5) {
        cfg.main.gain = 1;
        fl_g->slider_mixer_master_gain->value(0);
        fl_g->slider_gain->value(0);
    }
    else {
        cfg.main.gain = util_db_to_factor(val);
        fl_g->slider_gain->value(val);
    }
    // Without redrawing the main window the slider knob is not redrawn correctly
    fl_g->window_main->redraw();
}

void slider_mixer_cross_fader_cb(double val, void *called_by)
{
    if (called_by != (void *)CB_CALLED_BY_MIDI) {
        cfg.midi.commands[MIDI_CMD_CROSS_FADER].picked_up = 0;
        // TOOD: Check if soft takeover works for all sliders
    }

    fl_g->slider_mixer_cross_fader->value_cb2("");

    if (val > -3.0 && val < 3.0) {
        cfg.mixer.cross_fader = 0;
        fl_g->slider_mixer_cross_fader->value(0);
    }
    else {
        cfg.mixer.cross_fader = val;
    }

    if (cfg.mixer.cross_fader == 0) {
        cfg.mixer.primary_X_fader = 1.0;
        cfg.mixer.secondary_X_fader = 1.0;
    }
    else if (cfg.mixer.cross_fader < 0) {
        cfg.mixer.primary_X_fader = 1.0;
        cfg.mixer.secondary_X_fader = 1 + (val / 100.0);
    }
    else {
        cfg.mixer.primary_X_fader = 1 - (val / 100.0);
        cfg.mixer.secondary_X_fader = 1.0;
    }

    // Without redrawing the mixer window the slider knob is not redrawn correctly
    fl_g->window_mixer->redraw();
}

void button_mixer_mute_primary_device_cb(void)
{
    cfg.mixer.primary_device_muted = fl_g->button_mixer_mute_primary_device->value();
    if (cfg.mixer.primary_device_muted == 1) {
        fl_g->slider_mixer_primary_device->deactivate();
        fl_g->text_mixer_primary_device_volume->deactivate();
    }
    else {
        fl_g->slider_mixer_primary_device->activate();
        fl_g->text_mixer_primary_device_volume->activate();
    }
}

void button_mixer_mute_secondary_device_cb(void)
{
    cfg.mixer.secondary_device_muted = fl_g->button_mixer_mute_secondary_device->value();
    if (cfg.mixer.secondary_device_muted == 1) {
        fl_g->slider_mixer_secondary_device->deactivate();
        fl_g->text_mixer_secondary_device_volume->deactivate();
    }
    else {
        fl_g->slider_mixer_secondary_device->activate();
        fl_g->text_mixer_secondary_device_volume->activate();
    }
}

void button_mixer_reset_cb(void)
{
    slider_mixer_primary_device_cb(0, (void *)CB_CALLED_BY_CODE);
    fl_g->slider_mixer_primary_device->value(0);

    slider_mixer_secondary_device_cb(0, (void *)CB_CALLED_BY_CODE);
    fl_g->slider_mixer_secondary_device->value(0);

    slider_mixer_streaming_gain_cb(0, (void *)CB_CALLED_BY_CODE);
    fl_g->slider_mixer_streaming_gain->value(0);

    slider_mixer_recording_gain_cb(0, (void *)CB_CALLED_BY_CODE);
    fl_g->slider_mixer_recording_gain->value(0);

    slider_mixer_master_gain_cb(0, (void *)CB_CALLED_BY_CODE);
    fl_g->slider_mixer_master_gain->value(0);

    slider_mixer_cross_fader_cb(0, (void *)CB_CALLED_BY_CODE);
    fl_g->slider_mixer_cross_fader->value(0);

    if (cfg.mixer.primary_device_muted == 1) {
        fl_g->button_mixer_mute_primary_device->value(0);
        button_mixer_mute_primary_device_cb();
    }

    if (cfg.mixer.secondary_device_muted == 1) {
        fl_g->button_mixer_mute_secondary_device->value(0);
        button_mixer_mute_secondary_device_cb();
    }
}

void check_stream_eq_cb(void)
{
    cfg.dsp.equalizer_stream = fl_g->check_stream_eq->value();
}

void check_rec_eq_cb(void)
{
    cfg.dsp.equalizer_rec = fl_g->check_rec_eq->value();
}

void choice_eq_preset_cb(void)
{
    int preset_id = fl_g->choice_eq_preset->value();
    const char *preset = fl_g->choice_eq_preset->text(preset_id);

    if (preset_id == 0) { // The string "Manual" is localized, therefore we check the id which will always be the first menu item
        // dsp->loadEQPreset("Manual");
        slider_equalizer1_cb(cfg.dsp.eq_gain[0]);
        fl_g->equalizerSlider1->value(cfg.dsp.eq_gain[0]);

        slider_equalizer2_cb(cfg.dsp.eq_gain[1]);
        fl_g->equalizerSlider2->value(cfg.dsp.eq_gain[1]);

        slider_equalizer3_cb(cfg.dsp.eq_gain[2]);
        fl_g->equalizerSlider3->value(cfg.dsp.eq_gain[2]);

        slider_equalizer4_cb(cfg.dsp.eq_gain[3]);
        fl_g->equalizerSlider4->value(cfg.dsp.eq_gain[3]);

        slider_equalizer5_cb(cfg.dsp.eq_gain[4]);
        fl_g->equalizerSlider5->value(cfg.dsp.eq_gain[4]);

        slider_equalizer6_cb(cfg.dsp.eq_gain[5]);
        fl_g->equalizerSlider6->value(cfg.dsp.eq_gain[5]);

        slider_equalizer7_cb(cfg.dsp.eq_gain[6]);
        fl_g->equalizerSlider7->value(cfg.dsp.eq_gain[6]);

        slider_equalizer8_cb(cfg.dsp.eq_gain[7]);
        fl_g->equalizerSlider8->value(cfg.dsp.eq_gain[7]);

        slider_equalizer9_cb(cfg.dsp.eq_gain[8]);
        fl_g->equalizerSlider9->value(cfg.dsp.eq_gain[8]);

        slider_equalizer10_cb(cfg.dsp.eq_gain[9]);
        fl_g->equalizerSlider10->value(cfg.dsp.eq_gain[9]);

        slider_equalizer11_cb(cfg.dsp.eq_gain[10]);
        fl_g->equalizerSlider11->value(cfg.dsp.eq_gain[10]);

        slider_equalizer12_cb(cfg.dsp.eq_gain[11]);
        fl_g->equalizerSlider12->value(cfg.dsp.eq_gain[11]);

        slider_equalizer13_cb(cfg.dsp.eq_gain[12]);
        fl_g->equalizerSlider13->value(cfg.dsp.eq_gain[12]);

        cfg.dsp.eq_preset = (char *)realloc(cfg.dsp.eq_preset, strlen("Manual") + 1);
        strcpy(cfg.dsp.eq_preset, "Manual");
    }
    else {
        double val;
        char str[10];

        val = streaming_dsp->getEQbandFromPreset(0, preset);
        snprintf(str, sizeof(str), "%+.1f", val);
        fl_g->equalizerGain1->copy_label(str);
        fl_g->equalizerSlider1->value(val);
        fl_g->equalizerSlider1->value_cb2("dB"); // updates the tooltip
        streaming_dsp->setEQband(0, val);
        recording_dsp->setEQband(0, val);

        val = streaming_dsp->getEQbandFromPreset(1, preset);
        snprintf(str, sizeof(str), "%+.1f", val);
        fl_g->equalizerGain2->copy_label(str);
        fl_g->equalizerSlider2->value(val);
        fl_g->equalizerSlider2->value_cb2("dB");
        streaming_dsp->setEQband(1, val);
        recording_dsp->setEQband(1, val);

        val = streaming_dsp->getEQbandFromPreset(2, preset);
        snprintf(str, sizeof(str), "%+.1f", val);
        fl_g->equalizerGain3->copy_label(str);
        fl_g->equalizerSlider3->value(val);
        fl_g->equalizerSlider3->value_cb2("dB");
        streaming_dsp->setEQband(2, val);
        recording_dsp->setEQband(2, val);

        val = streaming_dsp->getEQbandFromPreset(3, preset);
        snprintf(str, sizeof(str), "%+.1f", val);
        fl_g->equalizerGain4->copy_label(str);
        fl_g->equalizerSlider4->value(val);
        fl_g->equalizerSlider4->value_cb2("dB");
        streaming_dsp->setEQband(3, val);
        recording_dsp->setEQband(3, val);

        val = streaming_dsp->getEQbandFromPreset(4, preset);
        snprintf(str, sizeof(str), "%+.1f", val);
        fl_g->equalizerGain5->copy_label(str);
        fl_g->equalizerSlider5->value(val);
        fl_g->equalizerSlider5->value_cb2("dB");
        streaming_dsp->setEQband(4, val);
        recording_dsp->setEQband(4, val);

        val = streaming_dsp->getEQbandFromPreset(5, preset);
        snprintf(str, sizeof(str), "%+.1f", val);
        fl_g->equalizerGain6->copy_label(str);
        fl_g->equalizerSlider6->value(val);
        fl_g->equalizerSlider6->value_cb2("dB");
        streaming_dsp->setEQband(5, val);
        recording_dsp->setEQband(5, val);

        val = streaming_dsp->getEQbandFromPreset(6, preset);
        snprintf(str, sizeof(str), "%+.1f", val);
        fl_g->equalizerGain7->copy_label(str);
        fl_g->equalizerSlider7->value(val);
        fl_g->equalizerSlider7->value_cb2("dB");
        streaming_dsp->setEQband(6, val);
        recording_dsp->setEQband(6, val);

        val = streaming_dsp->getEQbandFromPreset(7, preset);
        snprintf(str, sizeof(str), "%+.1f", val);
        fl_g->equalizerGain8->copy_label(str);
        fl_g->equalizerSlider8->value(val);
        fl_g->equalizerSlider8->value_cb2("dB");
        streaming_dsp->setEQband(7, val);
        recording_dsp->setEQband(7, val);

        val = streaming_dsp->getEQbandFromPreset(8, preset);
        snprintf(str, sizeof(str), "%+.1f", val);
        fl_g->equalizerGain9->copy_label(str);
        fl_g->equalizerSlider9->value(val);
        fl_g->equalizerSlider9->value_cb2("dB");
        streaming_dsp->setEQband(8, val);
        recording_dsp->setEQband(8, val);

        val = streaming_dsp->getEQbandFromPreset(9, preset);
        snprintf(str, sizeof(str), "%+.1f", val);
        fl_g->equalizerGain10->copy_label(str);
        fl_g->equalizerSlider10->value(val);
        fl_g->equalizerSlider10->value_cb2("dB");
        streaming_dsp->setEQband(9, val);
        recording_dsp->setEQband(9, val);

        val = streaming_dsp->getEQbandFromPreset(10, preset);
        snprintf(str, sizeof(str), "%+.1f", val);
        fl_g->equalizerGain11->copy_label(str);
        fl_g->equalizerSlider11->value(val);
        fl_g->equalizerSlider11->value_cb2("dB");
        streaming_dsp->setEQband(10, val);
        recording_dsp->setEQband(10, val);

        val = streaming_dsp->getEQbandFromPreset(11, preset);
        snprintf(str, sizeof(str), "%+.1f", val);
        fl_g->equalizerGain12->copy_label(str);
        fl_g->equalizerSlider12->value(val);
        fl_g->equalizerSlider12->value_cb2("dB");
        streaming_dsp->setEQband(11, val);
        recording_dsp->setEQband(11, val);

        val = streaming_dsp->getEQbandFromPreset(12, preset);
        snprintf(str, sizeof(str), "%+.1f", val);
        fl_g->equalizerGain13->copy_label(str);
        fl_g->equalizerSlider13->value(val);
        fl_g->equalizerSlider13->value_cb2("dB");
        streaming_dsp->setEQband(12, val);
        recording_dsp->setEQband(12, val);

        cfg.dsp.eq_preset = (char *)realloc(cfg.dsp.eq_preset, strlen(preset) + 1);
        strcpy(cfg.dsp.eq_preset, preset);
    }
}

void button_eq_reset_cb(void)
{
    fl_g->equalizerSlider1->value(0);
    fl_g->equalizerSlider2->value(0);
    fl_g->equalizerSlider3->value(0);
    fl_g->equalizerSlider4->value(0);
    fl_g->equalizerSlider5->value(0);
    fl_g->equalizerSlider6->value(0);
    fl_g->equalizerSlider7->value(0);
    fl_g->equalizerSlider8->value(0);
    fl_g->equalizerSlider9->value(0);
    fl_g->equalizerSlider10->value(0);
    fl_g->equalizerSlider11->value(0);
    fl_g->equalizerSlider12->value(0);
    fl_g->equalizerSlider13->value(0);
    slider_equalizer1_cb(0);
    slider_equalizer2_cb(0);
    slider_equalizer3_cb(0);
    slider_equalizer4_cb(0);
    slider_equalizer5_cb(0);
    slider_equalizer6_cb(0);
    slider_equalizer7_cb(0);
    slider_equalizer8_cb(0);
    slider_equalizer9_cb(0);
    slider_equalizer10_cb(0);
    slider_equalizer11_cb(0);
    slider_equalizer12_cb(0);
    slider_equalizer13_cb(0);
}

void slider_equalizer11_cb(double v)
{
    char str[10];

    cfg.dsp.eq_gain[10] = v;
    snprintf(str, 10, "%+.1f", v);
    fl_g->equalizerGain11->copy_label(str);
    fl_g->equalizerSlider11->value_cb2("dB");
    streaming_dsp->setEQband(10, v);
    recording_dsp->setEQband(10, v);

    if (fl_g->choice_eq_preset->value() != 0) {
        fl_g->choice_eq_preset->value(0);
        read_eq_slider_values();
        cfg.dsp.eq_preset = (char *)realloc(cfg.dsp.eq_preset, strlen("Manual") + 1);
        strcpy(cfg.dsp.eq_preset, "Manual");
    }
}

void slider_equalizer12_cb(double v)
{
    char str[10];

    cfg.dsp.eq_gain[11] = v;
    snprintf(str, 10, "%+.1f", v);
    fl_g->equalizerGain12->copy_label(str);
    fl_g->equalizerSlider12->value_cb2("dB");
    streaming_dsp->setEQband(11, v);
    recording_dsp->setEQband(11, v);

    if (fl_g->choice_eq_preset->value() != 0) {
        fl_g->choice_eq_preset->value(0);
        read_eq_slider_values();
        cfg.dsp.eq_preset = (char *)realloc(cfg.dsp.eq_preset, strlen("Manual") + 1);
        strcpy(cfg.dsp.eq_preset, "Manual");
    }
}

void slider_equalizer13_cb(double v)
{
    char str[10];

    cfg.dsp.eq_gain[12] = v;
    snprintf(str, 10, "%+.1f", v);
    fl_g->equalizerGain13->copy_label(str);
    fl_g->equalizerSlider13->value_cb2("dB");
    streaming_dsp->setEQband(12, v);
    recording_dsp->setEQband(12, v);

    if (fl_g->choice_eq_preset->value() != 0) {
        fl_g->choice_eq_preset->value(0);
        read_eq_slider_values();
        cfg.dsp.eq_preset = (char *)realloc(cfg.dsp.eq_preset, strlen("Manual") + 1);
        strcpy(cfg.dsp.eq_preset, "Manual");
    }
}

void slider_equalizer_generic_cb(Fl_Widget *o, void *v)
{
    Fl_My_Value_Slider *s = (Fl_My_Value_Slider *)o;
    if (s == fl_g->equalizerSlider11) {
        slider_equalizer11_cb(s->value());
    }
    else if (s == fl_g->equalizerSlider12) {
        slider_equalizer12_cb(s->value());
    }
    else if (s == fl_g->equalizerSlider13) {
        slider_equalizer13_cb(s->value());
    }
}

void choice_dsp_lowpass_widget_cb(Fl_Widget *, void *)
{
    choice_dsp_lowpass_cb();
}

void check_dsp_lowpass_enable_widget_cb(Fl_Widget *, void *)
{
    check_dsp_lowpass_enable_cb();
}

static const char *lowpass_trim_text(const char *txt, char *buf, size_t bufsize)
{
    char *p;
    char *end;

    if (txt == NULL) {
        txt = "";
    }
    snprintf(buf, bufsize, "%s", txt);
    p = buf;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    end = p + strlen(p);
    while (end > p && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) {
        *--end = 0;
    }
    return p;
}


/* Parse a lowpass cutoff in Hz.  A trailing "k"/"kHz"/"Hz" is accepted
   as a convenience (14k -> 14000 Hz, 16000 Hz -> 16000). */
static int lowpass_parse_hz(const char *p, double *hz_out)
{
    char *end = NULL;
    double hz;

    if (p == NULL || *p == 0) {
        return 0;
    }
    hz = strtod(p, &end);
    if (end == p || hz <= 0.0) {
        return 0;
    }
    while (*end == ' ' || *end == '\t') {
        end++;
    }
    if (*end == 'k' || *end == 'K') {
        hz *= 1000.0;
    }
    *hz_out = hz;
    return 1;
}

static double lowpass_clamp_hz(double hz)
{
    double max_hz = (double)cfg.audio.samplerate * 0.5 - 100.0;
    if (max_hz > 22000.0) {
        max_hz = 22000.0;
    }
    if (max_hz < 20.0) {
        max_hz = 20.0;
    }
    if (hz < 20.0) {
        hz = 20.0;
    }
    if (hz > max_hz) {
        hz = max_hz;
    }
    return hz;
}

static void lowpass_format_hz(double hz, char *buf, size_t bufsize)
{
    snprintf(buf, bufsize, "%g Hz", floor(hz + 0.5));
}

void choice_cfg_resampler_widget_cb(Fl_Widget *, void *)
{
    choice_cfg_resampler_cb();
}

void slider_stream_flac_compression_widget_cb(Fl_Widget *o, void *)
{
    slider_stream_flac_compression_cb((double)((Fl_Value_Slider *)o)->value());
}

void slider_rec_flac_compression_widget_cb(Fl_Widget *o, void *)
{
    slider_rec_flac_compression_cb((double)((Fl_Value_Slider *)o)->value());
}

static void lowpass_choice_enable(Fl_Input_Choice *ch, int enabled);

void choice_dsp_lowpass_cb(void)
{
    char buf[64];
    char txtbuf[64];
    char norm[64];
    const char *txt;
    double hz = 0.0;
    int enable = (fl_g->check_dsp_lowpass_enable != NULL) ? (fl_g->check_dsp_lowpass_enable->value() ? 1 : 0) : 1;

    if (stream_ui_locked() || recording) {
        hz = (cfg.dsp.lowpass_freq > 0.0f) ? (double)cfg.dsp.lowpass_freq : 16000.0;
        lowpass_format_hz(hz, buf, sizeof(buf));
        if (fl_g->choice_dsp_lowpass != NULL) {
            fl_g->choice_dsp_lowpass->value(buf);
            fl_g->choice_dsp_lowpass->redraw();
        }
        return;
    }

    txt = lowpass_trim_text(fl_g->choice_dsp_lowpass->value(), txtbuf, sizeof(txtbuf));

    if (*txt == 0 || !lowpass_parse_hz(txt, &hz)) {
        /* empty or invalid text: restore the last valid value */
        if (cfg.dsp.lowpass_freq > 0.0f) {
            lowpass_format_hz((double)cfg.dsp.lowpass_freq, buf, sizeof(buf));
        }
        else {
            snprintf(buf, sizeof(buf), "16000 Hz");
        }
        fl_g->choice_dsp_lowpass->value(buf);
        sync_filter_widgets();
        lowpass_choice_enable(fl_g->choice_dsp_lowpass, cfg.dsp.lowpass_active ? 1 : 0);
        return;
    }

    hz = lowpass_clamp_hz(hz);
    {
        cfg.dsp.lowpass_freq = (float)hz;
        cfg.dsp.lowpass_active = enable ? 1 : 0;

        lowpass_format_hz(hz, norm, sizeof(norm));
        fl_g->choice_dsp_lowpass->value(norm);
        sync_filter_widgets();
        lowpass_choice_enable(fl_g->choice_dsp_lowpass, cfg.dsp.lowpass_active ? 1 : 0);
    }
}

void check_dsp_lowpass_enable_cb(void)
{
    char txtbuf[64];
    double hz = 0.0;
    int was_active = cfg.dsp.lowpass_active ? 1 : 0;
    int val = (fl_g->check_dsp_lowpass_enable != NULL) ? (fl_g->check_dsp_lowpass_enable->value() ? 1 : 0) : 0;

    if (stream_ui_locked() || recording) {
        if (fl_g->check_dsp_lowpass_enable != NULL) {
            fl_g->check_dsp_lowpass_enable->value(cfg.dsp.lowpass_active ? 1 : 0);
            fl_g->check_dsp_lowpass_enable->redraw();
        }
        return;
    }

    if (!val) {
        cfg.dsp.lowpass_active = 0;
        sync_filter_widgets();
        lowpass_choice_enable(fl_g->choice_dsp_lowpass, 0);
        return;
    }

    const char *txt = lowpass_trim_text(fl_g->choice_dsp_lowpass != NULL ? fl_g->choice_dsp_lowpass->value() : "", txtbuf, sizeof(txtbuf));
    if (!lowpass_parse_hz(txt, &hz)) {
        hz = (cfg.dsp.lowpass_freq > 0.0f) ? (double)cfg.dsp.lowpass_freq : 16000.0;
    }
    hz = lowpass_clamp_hz(hz);
    cfg.dsp.lowpass_freq = (float)hz;
    cfg.dsp.lowpass_active = 1;
    if (fl_g->choice_dsp_lowpass != NULL) {
        char norm[64];
        lowpass_format_hz(hz, norm, sizeof(norm));
        fl_g->choice_dsp_lowpass->value(norm);
    }
    sync_filter_widgets();
    lowpass_choice_enable(fl_g->choice_dsp_lowpass, 1);
    if (!was_active) {
        guidance_lowpass_activated();
    }
}

static void apply_global_resampler_change(void)
{
    rebuild_resampler_choices();
    update_codec_samplerates();
    snd_reset_samplerate_conv(SND_STREAM);
    snd_reset_samplerate_conv(SND_REC);
    refresh_codec_bitrate_widgets();
    sync_filter_widgets();
}

void choice_cfg_resampler_cb(void)
{
    /* Legacy entry point; the Audio tab now uses per-direction resampler
       controls (check_cfg_resampler_stream/rec_cb). */
    if (fl_g == NULL) return;
}

void check_cfg_resampler_stream_widget_cb(Fl_Widget *, void *) { check_cfg_resampler_stream_cb(); }
void choice_cfg_resampler_stream_widget_cb(Fl_Widget *, void *) { choice_cfg_resampler_stream_cb(); }
void check_cfg_resampler_rec_widget_cb(Fl_Widget *, void *) { check_cfg_resampler_rec_cb(); }
void choice_cfg_resampler_rec_widget_cb(Fl_Widget *, void *) { choice_cfg_resampler_rec_cb(); }

void check_cfg_resampler_stream_cb(void) { if (fl_g && fl_g->check_cfg_resampler_stream) filter_check_resampler_cb(fl_g->check_cfg_resampler_stream, NULL); }
void check_cfg_resampler_rec_cb(void) { if (fl_g && fl_g->check_cfg_resampler_rec) filter_check_resampler_cb(fl_g->check_cfg_resampler_rec, NULL); }
void choice_cfg_resampler_stream_cb(void) { if (fl_g && fl_g->choice_cfg_resampler_stream) filter_choice_resampler_cb(fl_g->choice_cfg_resampler_stream, NULL); }
void choice_cfg_resampler_rec_cb(void) { if (fl_g && fl_g->choice_cfg_resampler_rec) filter_choice_resampler_cb(fl_g->choice_cfg_resampler_rec, NULL); }

/* --------------------------------------------------------------------------
   Shared "Filter" section on all codec pages
   (lowpass enable/cutoff, global output resampler, channel mode)
   -------------------------------------------------------------------------- */
static void lowpass_choice_enable(Fl_Input_Choice *ch, int enabled)
{
    if (ch == NULL) return;
    if (enabled) {
        ch->activate();
        if (ch->input()) ch->input()->activate();
    }
    else {
        ch->deactivate();
        if (ch->input()) ch->input()->deactivate();
    }
}

static void sync_global_lowpass_widgets(void)
{
    char buf[64];
    double hz = (cfg.dsp.lowpass_freq > 0.0f) ? (double)cfg.dsp.lowpass_freq : 16000.0;
    lowpass_format_hz(hz, buf, sizeof(buf));

    if (fl_g->check_dsp_lowpass_enable != NULL) {
        fl_g->check_dsp_lowpass_enable->value(cfg.dsp.lowpass_active ? 1 : 0);
    }
    if (fl_g->choice_dsp_lowpass != NULL) {
        fl_g->choice_dsp_lowpass->value(buf);
        lowpass_choice_enable(fl_g->choice_dsp_lowpass, cfg.dsp.lowpass_active ? 1 : 0);
    }
    sync_filter_widgets();
}

static CodecFilterWidgets *filter_struct_for_widget(Fl_Widget *o)
{
    if (fl_g == NULL || o == NULL) {
        return NULL;
    }
    for (int i = 0; i < 6; i++) {
        CodecFilterWidgets &f = fl_g->filter_stream[i];
        if (f.check_lowpass == o || (Fl_Widget *)f.choice_lowpass == o ||
            (Fl_Widget *)f.check_resampler == o || (Fl_Widget *)f.choice_resampler == o ||
            (Fl_Widget *)f.choice_channel == o) {
            return &f;
        }
    }
    for (int i = 0; i < 6; i++) {
        CodecFilterWidgets &f = fl_g->filter_rec[i];
        if (f.check_lowpass == o || (Fl_Widget *)f.choice_lowpass == o ||
            (Fl_Widget *)f.check_resampler == o || (Fl_Widget *)f.choice_resampler == o ||
            (Fl_Widget *)f.choice_channel == o) {
            return &f;
        }
    }
    return NULL;
}

static int filter_widget_is_rec(Fl_Widget *o)
{
    if (fl_g == NULL || o == NULL) return 0;
    for (int i = 0; i < 6; i++) {
        if ((Fl_Widget *)fl_g->filter_rec[i].check_lowpass == o ||
            (Fl_Widget *)fl_g->filter_rec[i].choice_lowpass == o ||
            (Fl_Widget *)fl_g->filter_rec[i].check_resampler == o ||
            (Fl_Widget *)fl_g->filter_rec[i].choice_resampler == o ||
            (Fl_Widget *)fl_g->filter_rec[i].choice_channel == o) {
            return 1;
        }
    }
    return 0;
}

void filter_check_lowpass_cb(Fl_Widget *o, void *)
{
    CodecFilterWidgets *f = filter_struct_for_widget(o);
    int was_active = cfg.dsp.lowpass_active ? 1 : 0;
    if (f == NULL || f->check_lowpass == NULL) {
        return;
    }
    if (stream_ui_locked() || recording) {
        f->check_lowpass->value(was_active ? 1 : 0);
        f->check_lowpass->redraw();
        return;
    }
    if (f->check_lowpass->value()) {
        if (!(cfg.dsp.lowpass_freq > 0.0f)) {
            cfg.dsp.lowpass_freq = 16000.0f;
        }
        cfg.dsp.lowpass_freq = (float)lowpass_clamp_hz((double)cfg.dsp.lowpass_freq);
        cfg.dsp.lowpass_active = 1;
    }
    else {
        cfg.dsp.lowpass_active = 0;
    }
    sync_global_lowpass_widgets();
    if (cfg.dsp.lowpass_active && !was_active) {
        guidance_lowpass_activated();
    }
}

void filter_choice_lowpass_cb(Fl_Widget *o, void *)
{
    CodecFilterWidgets *f = filter_struct_for_widget(o);
    if (f == NULL || f->choice_lowpass == NULL) {
        return;
    }
    Fl_Input_Choice *w = (Fl_Input_Choice *)o;
    char txtbuf[64];
    double hz = 0.0;
    int was_active = cfg.dsp.lowpass_active ? 1 : 0;

    if (stream_ui_locked() || recording) {
        char buf[32];
        double cur = (cfg.dsp.lowpass_freq > 0.0f) ? (double)cfg.dsp.lowpass_freq : 16000.0;
        snprintf(buf, sizeof(buf), "%g Hz", floor(cur + 0.5));
        w->value(buf);
        w->redraw();
        return;
    }
    const char *txt = lowpass_trim_text(w->value(), txtbuf, sizeof(txtbuf));

    if (lowpass_parse_hz(txt, &hz)) {
        hz = lowpass_clamp_hz(hz);
        cfg.dsp.lowpass_freq = (float)hz;
        int enable = (fl_g->check_dsp_lowpass_enable != NULL) ?
                     (fl_g->check_dsp_lowpass_enable->value() ? 1 : 0) :
                     (cfg.dsp.lowpass_active ? 1 : 0);
        cfg.dsp.lowpass_active = enable;
    }
    sync_global_lowpass_widgets();
    (void)was_active;
}

static int filter_is_rec_widget(Fl_Widget *o)
{
    if (fl_g == NULL || o == NULL) return 0;
    if ((Fl_Widget *)fl_g->check_cfg_resampler_rec == o ||
        (Fl_Widget *)fl_g->choice_cfg_resampler_rec == o) return 1;
    for (int i = 0; i < 6; i++) {
        if ((Fl_Widget *)fl_g->filter_rec[i].check_resampler == o ||
            (Fl_Widget *)fl_g->filter_rec[i].choice_resampler == o) {
            return 1;
        }
    }
    return 0;
}

static void resampler_apply_direction(int is_rec, int active, int freq, int do_announce)
{
    int was_active = is_rec ? cfg.audio.resampler_active_rec : cfg.audio.resampler_active;
    if (is_rec ? recording : stream_ui_locked()) {
        return;
    }
    if (active) {
        if (freq <= 0 || freq > 384000 || !resampler_rate_supported_dir(is_rec, freq)) {
            if (do_announce && freq > 0 && freq <= 384000) {
                print_info(_("Warning: Resampler rate is not supported by the codec; using 48000 Hz"), 1);
            }
            freq = 48000;
        }
        if (is_rec) {
            cfg.audio.resampler_active_rec = 1;
            cfg.audio.resampler_freq_rec = freq;
        }
        else {
            cfg.audio.resampler_active = 1;
            cfg.audio.resampler_freq = freq;
        }
    }
    else {
        if (is_rec) {
            cfg.audio.resampler_active_rec = 0;
            cfg.audio.resampler_freq_rec = 0;
        }
        else {
            cfg.audio.resampler_active = 0;
            cfg.audio.resampler_freq = 0;
        }
    }
    rebuild_resampler_choices();
    update_codec_samplerates();
    snd_reset_samplerate_conv(is_rec ? SND_REC : SND_STREAM);
    refresh_codec_bitrate_widgets();
    sync_filter_widgets();
    if (active && !was_active && do_announce) {
        guidance_resampler_activated(is_rec);
    }
}

void filter_check_resampler_cb(Fl_Widget *o, void *)
{
    int is_rec = filter_is_rec_widget(o);
    if (!is_rec && o != NULL) is_rec = filter_widget_is_rec(o);
    Fl_Check_Button *cb = dynamic_cast<Fl_Check_Button *>(o);
    if (cb == NULL) {
        CodecFilterWidgets *f = filter_struct_for_widget(o);
        if (f == NULL || f->check_resampler == NULL) return;
        cb = f->check_resampler;
    }
    if (is_rec ? recording : stream_ui_locked()) {
        cb->value(is_rec ? (cfg.audio.resampler_active_rec ? 1 : 0)
                         : (cfg.audio.resampler_active ? 1 : 0));
        cb->redraw();
        return;
    }
    if (cb->value()) {
        int freq = is_rec ? cfg.audio.resampler_freq_rec : cfg.audio.resampler_freq;
        if (freq <= 0) freq = 48000;
        resampler_apply_direction(is_rec, 1, freq, 1);
    }
    else {
        resampler_apply_direction(is_rec, 0, 0, 0);
    }
}

void filter_choice_resampler_cb(Fl_Widget *o, void *)
{
    if (o == NULL) return;
    Fl_Input_Choice *ch = (Fl_Input_Choice *)o;
    int is_rec = filter_is_rec_widget(o);
    if (!is_rec) is_rec = filter_widget_is_rec(o);
    CodecFilterWidgets *f = filter_struct_for_widget(o);
    Fl_Check_Button *cb = NULL;
    if (f != NULL) cb = f->check_resampler;
    else cb = is_rec ? fl_g->check_cfg_resampler_rec : fl_g->check_cfg_resampler_stream;
    int active = (cb != NULL) ? (cb->value() ? 1 : 0) : 1;
    int freq = 0;
    if (is_rec ? recording : stream_ui_locked()) {
        int cur_act = is_rec ? (cfg.audio.resampler_active_rec ? 1 : 0) : (cfg.audio.resampler_active ? 1 : 0);
        int cur_freq = is_rec ? cfg.audio.resampler_freq_rec : cfg.audio.resampler_freq;
        resampler_widget_set_dir(ch, cur_act, cur_freq > 0 ? cur_freq : 48000, is_rec);
        return;
    }
    int kind = resampler_parse_text(ch->value(), &freq);
    if (kind == 0 || kind == 1) {
        freq = 48000;
    }
    resampler_apply_direction(is_rec, active, freq, 0);
}

void filter_choice_channel_cb(Fl_Widget *o, void *)
{
    Fl_Choice *ch = (Fl_Choice *)o;
    if (stream_ui_locked() || recording) {
        ch->value(cfg.audio.channel == 1 ? 0 : 1);
        ch->redraw();
        return;
    }
    int channel = (ch->value() == 0) ? 1 : 2;
    set_global_channel_mode(channel);
}

void slider_stream_flac_compression_cb(double v)
{
    if (stream_ui_locked()) {
        if (fl_g->slider_stream_flac_compression != NULL) {
            fl_g->slider_stream_flac_compression->value(cfg.flac_codec_stream.compression);
            fl_g->slider_stream_flac_compression->redraw();
        }
        return;
    }
    int level = (int)(v + 0.5);
    if (level < 0) {
        level = 0;
    }
    if (level > 8) {
        level = 8;
    }
    cfg.flac_codec_stream.compression = level;
    flac_stream.compression = level;
    flac_enc_reinit(&flac_stream);
    if (fl_g->text_stream_flac_compression != NULL) {
        char str[8];
        snprintf(str, sizeof(str), "%d", level);
        fl_g->text_stream_flac_compression->copy_label(str);
    }
}

void slider_rec_flac_compression_cb(double v)
{
    if (recording) {
        if (fl_g->slider_rec_flac_compression != NULL) {
            fl_g->slider_rec_flac_compression->value(cfg.flac_codec_rec.compression);
            fl_g->slider_rec_flac_compression->redraw();
        }
        return;
    }
    int level = (int)(v + 0.5);
    if (level < 0) {
        level = 0;
    }
    if (level > 8) {
        level = 8;
    }
    cfg.flac_codec_rec.compression = level;
    flac_rec.compression = level;
    flac_enc_reinit(&flac_rec);
    if (fl_g->text_rec_flac_compression != NULL) {
        char str[8];
        snprintf(str, sizeof(str), "%d", level);
        fl_g->text_rec_flac_compression->copy_label(str);
    }
}

void flac_table_toggle_stream_widget_cb(Fl_Widget *, void *)
{
    flac_table_toggle(0);
}

void flac_table_toggle_rec_widget_cb(Fl_Widget *, void *)
{
    flac_table_toggle(1);
}

void flac_info_stream_widget_cb(Fl_Widget *, void *)
{
    flac_table_toggle(0);
}

void flac_info_rec_widget_cb(Fl_Widget *, void *)
{
    flac_table_toggle(1);
}

void slider_equalizer1_cb(double v)
{
    char str[10];

    cfg.dsp.eq_gain[0] = v;
    snprintf(str, 10, "%+.1f", v);
    fl_g->equalizerGain1->copy_label(str);
    fl_g->equalizerSlider1->value_cb2("dB"); // updates the tooltip
    streaming_dsp->setEQband(0, v);
    recording_dsp->setEQband(0, v);

    // If the an EQ slider is moved while a preset is selected we switch to manual mode
    // and set the manual EQ sliders to the values of the preset
    if (fl_g->choice_eq_preset->value() != 0) {
        fl_g->choice_eq_preset->value(0);
        read_eq_slider_values();
        cfg.dsp.eq_preset = (char *)realloc(cfg.dsp.eq_preset, strlen("Manual") + 1);
        strcpy(cfg.dsp.eq_preset, "Manual");
    }
}

void slider_equalizer2_cb(double v)
{
    char str[10];

    cfg.dsp.eq_gain[1] = v;
    snprintf(str, 10, "%+.1f", v);
    fl_g->equalizerGain2->copy_label(str);
    fl_g->equalizerSlider2->value_cb2("dB");
    streaming_dsp->setEQband(1, v);
    recording_dsp->setEQband(1, v);

    if (fl_g->choice_eq_preset->value() != 0) {
        fl_g->choice_eq_preset->value(0);
        read_eq_slider_values();
        cfg.dsp.eq_preset = (char *)realloc(cfg.dsp.eq_preset, strlen("Manual") + 1);
        strcpy(cfg.dsp.eq_preset, "Manual");
    }
}

void slider_equalizer3_cb(double v)
{
    char str[10];

    cfg.dsp.eq_gain[2] = v;
    snprintf(str, 10, "%+.1f", v);
    fl_g->equalizerGain3->copy_label(str);
    fl_g->equalizerSlider3->value_cb2("dB");
    streaming_dsp->setEQband(2, v);
    recording_dsp->setEQband(2, v);

    if (fl_g->choice_eq_preset->value() != 0) {
        fl_g->choice_eq_preset->value(0);
        read_eq_slider_values();
        cfg.dsp.eq_preset = (char *)realloc(cfg.dsp.eq_preset, strlen("Manual") + 1);
        strcpy(cfg.dsp.eq_preset, "Manual");
    }
}

void slider_equalizer4_cb(double v)
{
    char str[10];

    cfg.dsp.eq_gain[3] = v;
    snprintf(str, 10, "%+.1f", v);
    fl_g->equalizerGain4->copy_label(str);
    fl_g->equalizerSlider4->value_cb2("dB");
    streaming_dsp->setEQband(3, v);
    recording_dsp->setEQband(3, v);

    if (fl_g->choice_eq_preset->value() != 0) {
        fl_g->choice_eq_preset->value(0);
        read_eq_slider_values();
        cfg.dsp.eq_preset = (char *)realloc(cfg.dsp.eq_preset, strlen("Manual") + 1);
        strcpy(cfg.dsp.eq_preset, "Manual");
    }
}

void slider_equalizer5_cb(double v)
{
    char str[10];

    cfg.dsp.eq_gain[4] = v;
    snprintf(str, 10, "%+.1f", v);
    fl_g->equalizerGain5->copy_label(str);
    fl_g->equalizerSlider5->value_cb2("dB");
    streaming_dsp->setEQband(4, v);
    recording_dsp->setEQband(4, v);

    if (fl_g->choice_eq_preset->value() != 0) {
        fl_g->choice_eq_preset->value(0);
        read_eq_slider_values();
        cfg.dsp.eq_preset = (char *)realloc(cfg.dsp.eq_preset, strlen("Manual") + 1);
        strcpy(cfg.dsp.eq_preset, "Manual");
    }
}

void slider_equalizer6_cb(double v)
{
    char str[10];

    cfg.dsp.eq_gain[5] = v;
    snprintf(str, 10, "%+.1f", v);
    fl_g->equalizerGain6->copy_label(str);
    fl_g->equalizerSlider6->value_cb2("dB");
    streaming_dsp->setEQband(5, v);
    recording_dsp->setEQband(5, v);

    if (fl_g->choice_eq_preset->value() != 0) {
        fl_g->choice_eq_preset->value(0);
        read_eq_slider_values();
        cfg.dsp.eq_preset = (char *)realloc(cfg.dsp.eq_preset, strlen("Manual") + 1);
        strcpy(cfg.dsp.eq_preset, "Manual");
    }
}

void slider_equalizer7_cb(double v)
{
    char str[10];

    cfg.dsp.eq_gain[6] = v;
    snprintf(str, 10, "%+.1f", v);
    fl_g->equalizerGain7->copy_label(str);
    fl_g->equalizerSlider7->value_cb2("dB");
    streaming_dsp->setEQband(6, v);
    recording_dsp->setEQband(6, v);

    if (fl_g->choice_eq_preset->value() != 0) {
        fl_g->choice_eq_preset->value(0);
        read_eq_slider_values();
        cfg.dsp.eq_preset = (char *)realloc(cfg.dsp.eq_preset, strlen("Manual") + 1);
        strcpy(cfg.dsp.eq_preset, "Manual");
    }
}

void slider_equalizer8_cb(double v)
{
    char str[10];

    cfg.dsp.eq_gain[7] = v;
    snprintf(str, 10, "%+.1f", v);
    fl_g->equalizerGain8->copy_label(str);
    fl_g->equalizerSlider8->value_cb2("dB");
    streaming_dsp->setEQband(7, v);
    recording_dsp->setEQband(7, v);

    if (fl_g->choice_eq_preset->value() != 0) {
        fl_g->choice_eq_preset->value(0);
        read_eq_slider_values();
        cfg.dsp.eq_preset = (char *)realloc(cfg.dsp.eq_preset, strlen("Manual") + 1);
        strcpy(cfg.dsp.eq_preset, "Manual");
    }
}

void slider_equalizer9_cb(double v)
{
    char str[10];

    cfg.dsp.eq_gain[8] = v;
    snprintf(str, 10, "%+.1f", v);
    fl_g->equalizerGain9->copy_label(str);
    fl_g->equalizerSlider9->value_cb2("dB");
    streaming_dsp->setEQband(8, v);
    recording_dsp->setEQband(8, v);

    if (fl_g->choice_eq_preset->value() != 0) {
        fl_g->choice_eq_preset->value(0);
        read_eq_slider_values();
        cfg.dsp.eq_preset = (char *)realloc(cfg.dsp.eq_preset, strlen("Manual") + 1);
        strcpy(cfg.dsp.eq_preset, "Manual");
    }
}

void slider_equalizer10_cb(double v)
{
    char str[10];

    cfg.dsp.eq_gain[9] = v;
    snprintf(str, 10, "%+.1f", v);
    fl_g->equalizerGain10->copy_label(str);
    fl_g->equalizerSlider10->value_cb2("dB");
    streaming_dsp->setEQband(9, v);
    recording_dsp->setEQband(9, v);

    if (fl_g->choice_eq_preset->value() != 0) {
        fl_g->choice_eq_preset->value(0);
        read_eq_slider_values();
        cfg.dsp.eq_preset = (char *)realloc(cfg.dsp.eq_preset, strlen("Manual") + 1);
        strcpy(cfg.dsp.eq_preset, "Manual");
    }
}

void check_stream_drc_cb(void)
{
    cfg.dsp.compressor_stream = fl_g->check_stream_drc->value();

    if (cfg.dsp.compressor_stream == 0) {
        fl_g->LED_comp_threshold->set_state(LED::LED_OFF);
    }

    // Make sure compressor starts in a clean state
    snd_reset_streaming_compressor();
}

void check_rec_drc_cb(void)
{
    cfg.dsp.compressor_rec = fl_g->check_rec_drc->value();

    if (cfg.dsp.compressor_rec == 0) {
        fl_g->LED_comp_threshold->set_state(LED::LED_OFF);
    }

    snd_reset_recording_compressor();
}

void button_drc_reset_cb(void)
{
    fl_g->thresholdSlider->value(-20);
    fl_g->ratioSlider->value(5);
    fl_g->attackSlider->value(0.01);
    fl_g->releaseSlider->value(1);
    fl_g->makeupSlider->value(0);
    slider_threshold_cb(-20);
    slider_ratio_cb(5);
    slider_attack_cb(0.01);
    slider_release_cb(1);
    slider_makeup_cb(0);
}

void check_aggressive_mode_cb(void)
{
    cfg.dsp.aggressive_mode = fl_g->check_aggressive_mode->value();
    snd_reset_streaming_compressor();
    snd_reset_recording_compressor();
}

void slider_threshold_cb(double v)
{
    static char str[10];
    cfg.dsp.threshold = v;
    snprintf(str, 10, "%+.1f", v);
    fl_g->threshold->label(str);
    fl_g->thresholdSlider->value_cb2("dBFS"); // updates the tooltip

    snd_reset_streaming_compressor();
    snd_reset_recording_compressor();
}

void slider_ratio_cb(double v)
{
    static char str[10];
    cfg.dsp.ratio = v;
    snprintf(str, 10, "%.1f", v);
    fl_g->ratio->label(str);
    fl_g->ratioSlider->value_cb2(":1");

    snd_reset_streaming_compressor();
    snd_reset_recording_compressor();
}

void slider_attack_cb(double v)
{
    static char str[10];
    cfg.dsp.attack = v;
    snprintf(str, 10, "%.2fs", v);
    fl_g->attack->label(str);
    fl_g->attackSlider->value_cb2("s");

    snd_reset_streaming_compressor();
    snd_reset_recording_compressor();
}

void slider_release_cb(double v)
{
    static char str[10];
    cfg.dsp.release = v;
    snprintf(str, 10, "%.2fs", v);
    fl_g->release->label(str);
    fl_g->releaseSlider->value_cb2("s");

    snd_reset_streaming_compressor();
    snd_reset_recording_compressor();
}

void slider_makeup_cb(double v)
{
    static char str[10];
    cfg.dsp.makeup_gain = v;
    snprintf(str, 10, "%+.1f", v);
    fl_g->makeup->label(str);
    fl_g->makeupSlider->value_cb2("dB");
}

void choice_stream_mp3_enc_quality_cb(void)
{
    lame_enc test_enc;

    test_enc = lame_stream;
    test_enc.gfp = NULL;
    test_enc.enc_quality = fl_g->choice_stream_mp3_enc_quality->value();

    if (lame_enc_init(&test_enc) == 0) {
        cfg.mp3_codec_stream.enc_quality = fl_g->choice_stream_mp3_enc_quality->value();
        lame_stream.enc_quality = fl_g->choice_stream_mp3_enc_quality->value();

        lame_enc_reinit(&lame_stream);
        lame_enc_close(&test_enc);
    }
    else {
        printf("choice_stream_mp3_enc_quality_cb: Illegal value\n");
    }
}
void choice_stream_mp3_stereo_mode_cb(void)
{
    if (fl_g->choice_stream_mp3_stereo_mode == NULL) {
        return;
    }
    int val = fl_g->choice_stream_mp3_stereo_mode->value();
    if (val < 0 || val > 3) {
        return;
    }

    cfg.mp3_codec_stream.stereo_mode = val;
    lame_stream.stereo_mode = val;
    if (val == 0) {
        /* Auto is independent of the global channel mode */
        lame_enc_reinit(&lame_stream);
        return;
    }
    if (val == 3) {
        if (cfg.audio.channel != 1) {
            set_global_channel_mode(1);
        }
        else {
            lame_enc_reinit(&lame_stream);
        }
    }
    else if (cfg.audio.channel != 2) {
        set_global_channel_mode(2);
    }
    else {
        lame_enc_reinit(&lame_stream);
    }
    sync_mp3_channel_widgets(cfg.audio.channel);
}
void choice_stream_mp3_bitrate_mode_cb(void)
{
    lame_enc test_enc;
    int mode = mp3_mode_ui_to_cfg(fl_g->choice_stream_mp3_bitrate_mode->value());

    test_enc = lame_stream;
    test_enc.gfp = NULL;
    test_enc.bitrate_mode = mode;

    if (lame_enc_init(&test_enc) == 0) {
        cfg.mp3_codec_stream.bitrate_mode = mode;
        lame_stream.bitrate_mode = mode;

        lame_enc_reinit(&lame_stream);
        lame_enc_close(&test_enc);
        sync_mp3_vbr_bitrate_to_quality(0);
    }
    else {
        fl_g->choice_stream_mp3_bitrate_mode->value(mp3_mode_cfg_to_ui(cfg.mp3_codec_stream.bitrate_mode));
        printf("choice_stream_mp3_bitrate_mode_cb: Illegal value\n");
    }
}
/* Parse the MP3 VBR quality field. Accepted inputs are the menu labels
   ("128k(Q5, def.)"), a plain quality number ("5", "5.25") or the ABR switch
   entry ("320(ABR) *switch to ABR"). */
static int mp3_vbr_quality_parse_text(const char *txt, float *quality_out, int *switch_to_abr)
{
    *switch_to_abr = 0;
    if (txt == NULL) {
        return 0;
    }
    while (*txt == ' ' || *txt == '\t') {
        txt++;
    }
    if (*txt == 0) {
        return 0;
    }
    if (strstr(txt, "ABR") != NULL || strstr(txt, "switch to ABR") != NULL) {
        *switch_to_abr = 1;
        return 1;
    }
    const char *q = strchr(txt, 'Q');
    if (q != NULL) {
        q++;
        if (*q < '0' || *q > '9') {
            return 0;
        }
        int val = 0;
        while (*q >= '0' && *q <= '9') {
            val = val * 10 + (*q - '0');
            q++;
        }
        if (val < 0 || val > 9) {
            return 0;
        }
        *quality_out = (float)val;
        return 1;
    }

    char *end = NULL;
    float val = strtof(txt, &end);
    if (end == txt) {
        return 0;
    }
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') {
        end++;
    }
    if (*end != 0 || !(val >= 0.0f && val <= 9.999f)) {
        return 0;
    }
    *quality_out = val;
    return 1;
}

static void apply_mp3_vbr_quality_from_widget(int is_rec)
{
    Fl_Input_Choice *w = is_rec ? fl_g->choice_rec_mp3_vbr_quality : fl_g->choice_stream_mp3_vbr_quality;
    if (w == NULL) {
        return;
    }
    lame_enc *enc = is_rec ? &lame_rec : &lame_stream;
    int sr = mp3_effective_samplerate(is_rec);
    int channel = cfg.audio.channel;
    float cur_q = is_rec ? cfg.mp3_codec_rec.vbr_quality : cfg.mp3_codec_stream.vbr_quality;
    float quality = 5.0f;
    int switch_abr = 0;
    int menu_idx = mp3_vbr_quality_index_for_text(w->value(), channel, sr);
    int abr_menu = (menu_idx == 10);

    if (menu_idx < 0) {
        if (!mp3_vbr_quality_parse_text(w->value(), &quality, &switch_abr)) {
            set_mp3_vbr_quality_choice_value(w, cur_q, channel, sr);
            return;
        }
    }
    if (menu_idx >= 0 && menu_idx <= 9) {
        quality = (float)(9 - menu_idx);
    }

    if (switch_abr || abr_menu) {
        Fl_Choice *mode_widget = is_rec ? fl_g->choice_rec_mp3_bitrate_mode : fl_g->choice_stream_mp3_bitrate_mode;
        int min_b, max_b;
        get_mp3_bitrate_bounds_for_sr(sr, &min_b, &max_b);
        lame_enc test_enc;
        test_enc = *enc;
        test_enc.gfp = NULL;
        test_enc.bitrate_mode = 2;
        test_enc.vbr_min_bitrate = min_b;
        test_enc.vbr_max_bitrate = max_b;
        if (lame_enc_init(&test_enc) != 0) {
            set_mp3_vbr_quality_choice_value(w, cur_q, channel, sr);
            return;
        }
        lame_enc_close(&test_enc);
        if (is_rec) {
            cfg.mp3_codec_rec.bitrate_mode = 2;
            cfg.mp3_codec_rec.vbr_min_bitrate = min_b;
            cfg.mp3_codec_rec.vbr_max_bitrate = max_b;
        }
        else {
            cfg.mp3_codec_stream.bitrate_mode = 2;
            cfg.mp3_codec_stream.vbr_min_bitrate = min_b;
            cfg.mp3_codec_stream.vbr_max_bitrate = max_b;
        }
        enc->bitrate_mode = 2;
        enc->vbr_min_bitrate = min_b;
        enc->vbr_max_bitrate = max_b;
        int abr_b = mp3_vbr_quality_bitrate_for_index(channel, sr, 10);
        if (abr_b > 0) {
            if (is_rec) cfg.rec.bitrate = abr_b;
            else cfg.audio.bitrate = abr_b;
            enc->bitrate = abr_b;
        }
        lame_enc_reinit(enc);
        if (mode_widget != NULL) {
            mode_widget->value(2);
        }
        refresh_mp3_vbr_limits();
        sync_mp3_cbr_bitrate_display(is_rec, abr_b);
        set_mp3_vbr_quality_choice_value(w, cur_q, channel, sr);
        refresh_codec_bitrate_widgets();
        return;
    }

    int pre_idx = (menu_idx >= 0 && menu_idx <= 9) ? menu_idx : mp3_vbr_quality_nearest_index(quality);
    int pre_bitrate = mp3_vbr_quality_bitrate_for_index(channel, sr, pre_idx);
    lame_enc test_enc;
    test_enc = *enc;
    test_enc.gfp = NULL;
    test_enc.vbr_quality = quality;
    if (lame_enc_init(&test_enc) == 0) {
        if (is_rec) {
            cfg.mp3_codec_rec.vbr_quality = quality;
            if (pre_bitrate > 0) cfg.rec.bitrate = pre_bitrate;
        }
        else {
            cfg.mp3_codec_stream.vbr_quality = quality;
            if (pre_bitrate > 0) cfg.audio.bitrate = pre_bitrate;
        }
        enc->vbr_quality = quality;
        if (pre_bitrate > 0) enc->bitrate = pre_bitrate;
        lame_enc_reinit(enc);
        lame_enc_close(&test_enc);
    }
    else {
        printf("choice_%s_mp3_vbr_quality_cb: Illegal value\n", is_rec ? "rec" : "stream");
    }
    float q = is_rec ? cfg.mp3_codec_rec.vbr_quality : cfg.mp3_codec_stream.vbr_quality;
    int idx = (menu_idx >= 0 && menu_idx <= 9) ? menu_idx : mp3_vbr_quality_nearest_index(q);
    sync_mp3_cbr_bitrate_display(is_rec, mp3_vbr_quality_bitrate_for_index(channel, sr, idx));
    set_mp3_vbr_quality_choice_value(w, q, channel, sr);
    refresh_codec_bitrate_widgets();
}

void choice_stream_mp3_vbr_quality_cb(void)
{
    apply_mp3_vbr_quality_from_widget(0);
}

void check_stream_mp3_vbr_old_cb(void)
{
    if (fl_g->check_stream_mp3_vbr_old == NULL) {
        return;
    }
    int val = fl_g->check_stream_mp3_vbr_old->value() ? 1 : 0;
    cfg.mp3_codec_stream.vbr_old = val;
    lame_stream.vbr_old = val;
    lame_enc_reinit(&lame_stream);
}
void choice_stream_mp3_vbr_min_bitrate_cb(void)
{
    int sr = mp3_effective_samplerate(0);
    int requested = parse_bitrate_text(fl_g->choice_stream_mp3_vbr_min_bitrate->value());
    int selected = (requested > 0) ? normalize_mp3_bitrate_for_sr(sr, requested) : cfg.mp3_codec_stream.vbr_min_bitrate;

    lame_enc test_enc;
    test_enc = lame_stream;
    test_enc.gfp = NULL;
    test_enc.vbr_min_bitrate = selected;

    if (lame_enc_init(&test_enc) == 0) {
        cfg.mp3_codec_stream.vbr_min_bitrate = selected;
        lame_stream.vbr_min_bitrate = selected;
        lame_enc_reinit(&lame_stream);
        lame_enc_close(&test_enc);
    }
    else {
        printf("choice_stream_mp3_vbr_min_bitrate_cb: Illegal value\n");
    }
    refresh_mp3_vbr_limits();
}
void choice_stream_mp3_vbr_max_bitrate_cb(void)
{
    int sr = mp3_effective_samplerate(0);
    int requested = parse_bitrate_text(fl_g->choice_stream_mp3_vbr_max_bitrate->value());
    int selected = (requested > 0) ? normalize_mp3_bitrate_for_sr(sr, requested) : cfg.mp3_codec_stream.vbr_max_bitrate;

    lame_enc test_enc;
    test_enc = lame_stream;
    test_enc.gfp = NULL;
    test_enc.vbr_max_bitrate = selected;

    if (lame_enc_init(&test_enc) == 0) {
        cfg.mp3_codec_stream.vbr_max_bitrate = selected;
        lame_stream.vbr_max_bitrate = selected;
        lame_enc_reinit(&lame_stream);
        lame_enc_close(&test_enc);
    }
    else {
        printf("choice_stream_mp3_vbr_max_bitrate_cb: Illegal value\n");
    }
    refresh_mp3_vbr_limits();
}

void check_stream_mp3_force_min_bitrate_cb(void)
{
    cfg.mp3_codec_stream.vbr_force_min_bitrate = fl_g->check_stream_mp3_force_min_bitrate->value();
    lame_stream.vbr_force_min_bitrate = cfg.mp3_codec_stream.vbr_force_min_bitrate;
    lame_enc_reinit(&lame_stream);
}

void choice_stream_mp3_resampling_freq_cb(void)
{
    int val = fl_g->choice_stream_mp3_resampling_freq->value();

    lame_enc test_enc;
    test_enc = lame_stream;
    test_enc.gfp = NULL;

    switch (val) {
    case CHOICE_MP3_RESAMPLING_DISABLED:
        test_enc.samplerate_out = test_enc.samplerate_in;
        break;
    case CHOICE_MP3_RESAMPLING_8000:
        test_enc.samplerate_out = 8000;
        break;
    case CHOICE_MP3_RESAMPLING_11025:
        test_enc.samplerate_out = 11025;
        break;
    case CHOICE_MP3_RESAMPLING_12000:
        test_enc.samplerate_out = 12000;
        break;
    case CHOICE_MP3_RESAMPLING_16000:
        test_enc.samplerate_out = 16000;
        break;
    case CHOICE_MP3_RESAMPLING_22050:
        test_enc.samplerate_out = 22050;
        break;
    case CHOICE_MP3_RESAMPLING_24000:
        test_enc.samplerate_out = 24000;
        break;
    case CHOICE_MP3_RESAMPLING_32000:
        test_enc.samplerate_out = 32000;
        break;
    case CHOICE_MP3_RESAMPLING_44100:
        test_enc.samplerate_out = 44100;
        break;
    case CHOICE_MP3_RESAMPLING_48000:
        test_enc.samplerate_out = 48000;
        break;
    default:
        printf("illegal resampling frequency provdided\n");
        return;
    }

    if (lame_enc_init(&test_enc) == 0) {
        if (val == CHOICE_MP3_RESAMPLING_DISABLED) {
            cfg.mp3_codec_stream.resampling_freq = CHOICE_MP3_RESAMPLING_DISABLED;
        }
        else {
            cfg.mp3_codec_stream.resampling_freq = test_enc.samplerate_out;
        }

        lame_stream.samplerate_out = test_enc.samplerate_out;

        refresh_mp3_vbr_limits();
        refresh_codec_bitrate_widgets();
        lame_enc_reinit(&lame_stream);
        lame_enc_close(&test_enc);
    }
    else {
        fl_alert(_("The encoder could not be initialized with the provided parameters."));
    }
}

void check_stream_mp3_activate_lowpass_freq_cb(void)
{
    cfg.mp3_codec_stream.lowpass_freq_active = fl_g->check_stream_mp3_activate_lowpass_freq->value();
    cfg.mp3_codec_stream.lowpass_freq_active == 1 ? fl_g->input_stream_mp3_lowpass_freq->activate() : fl_g->input_stream_mp3_lowpass_freq->deactivate();

    lame_stream.lowpass_freq = cfg.mp3_codec_stream.lowpass_freq * cfg.mp3_codec_stream.lowpass_freq_active;
    lame_enc_reinit(&lame_stream);
}

void input_stream_mp3_lowpass_freq_cb(void)
{
    float val = fl_g->input_stream_mp3_lowpass_freq->value();

    if (val < 0.001 || val > 50.0) {
        fl_alert(_("The value must be between 0.001 kHz and 50 kHz"));
        fl_g->input_stream_mp3_lowpass_freq->value(cfg.mp3_codec_stream.lowpass_freq);
        return;
    }

    lame_enc test_enc;
    test_enc = lame_stream;
    test_enc.gfp = NULL;
    test_enc.lowpass_freq = val;
    if (lame_enc_init(&test_enc) == 0) {
        cfg.mp3_codec_stream.lowpass_freq = val;
        lame_stream.lowpass_freq = val;

        lame_enc_reinit(&lame_stream);
        lame_enc_close(&test_enc);
    }
    else {
        fl_alert(_("The encoder could not be initialized with the provided parameters."));
    }
}

void check_stream_mp3_activate_lowpass_width_cb(void)
{
    cfg.mp3_codec_stream.lowpass_width_active = fl_g->check_stream_mp3_activate_lowpass_width->value();
    cfg.mp3_codec_stream.lowpass_width_active == 1 ? fl_g->input_stream_mp3_lowpass_width->activate() : fl_g->input_stream_mp3_lowpass_width->deactivate();

    lame_stream.lowpass_width = cfg.mp3_codec_stream.lowpass_width * cfg.mp3_codec_stream.lowpass_width_active;
    lame_enc_reinit(&lame_stream);
}

void input_stream_mp3_lowpass_width_cb(void)
{
    float val = fl_g->input_stream_mp3_lowpass_width->value();

    if (val < 0.001 || val > 16.0) {
        fl_alert(_("The value must be between 0.001 kHz and 16 kHz"));
        fl_g->input_stream_mp3_lowpass_width->value(cfg.mp3_codec_stream.lowpass_width);
        return;
    }

    lame_enc test_enc;
    test_enc = lame_stream;
    test_enc.gfp = NULL;
    test_enc.lowpass_width = val;
    if (lame_enc_init(&test_enc) == 0) {
        cfg.mp3_codec_stream.lowpass_width = val;
        lame_stream.lowpass_width = val;

        lame_enc_reinit(&lame_stream);
        lame_enc_close(&test_enc);
    }
    else {
        fl_alert(_("The encoder could not be initialized with the provided parameters."));
    }
}

void check_stream_mp3_activate_highpass_freq_cb(void)
{
    cfg.mp3_codec_stream.highpass_freq_active = fl_g->check_stream_mp3_activate_highpass_freq->value();
    cfg.mp3_codec_stream.highpass_freq_active == 1 ? fl_g->input_stream_mp3_highpass_freq->activate() : fl_g->input_stream_mp3_highpass_freq->deactivate();

    lame_stream.highpass_freq = cfg.mp3_codec_stream.highpass_freq * cfg.mp3_codec_stream.highpass_freq_active;
    lame_enc_reinit(&lame_stream);
}

void input_stream_mp3_highpass_freq_cb(void)
{
    float val = fl_g->input_stream_mp3_highpass_freq->value();

    if (val < 0.001 || val > 16.0) {
        fl_alert(_("The value must be between 0.001 kHz and 16 kHz"));
        fl_g->input_stream_mp3_highpass_freq->value(cfg.mp3_codec_stream.highpass_freq);
        return;
    }

    lame_enc test_enc;
    test_enc = lame_stream;
    test_enc.gfp = NULL;
    test_enc.highpass_freq = val;
    if (lame_enc_init(&test_enc) == 0) {
        cfg.mp3_codec_stream.highpass_freq = val;
        lame_stream.highpass_freq = val;

        lame_enc_reinit(&lame_stream);
        lame_enc_close(&test_enc);
    }
    else {
        fl_alert(_("The encoder could not be initialized with the provided parameters."));
    }
}

void check_stream_mp3_activate_highpass_width_cb(void)
{
    cfg.mp3_codec_stream.highpass_width_active = fl_g->check_stream_mp3_activate_highpass_width->value();
    cfg.mp3_codec_stream.highpass_width_active == 1 ? fl_g->input_stream_mp3_highpass_width->activate() : fl_g->input_stream_mp3_highpass_width->deactivate();

    lame_stream.highpass_width = cfg.mp3_codec_stream.highpass_width * cfg.mp3_codec_stream.highpass_width_active;
    lame_enc_reinit(&lame_stream);
}

void input_stream_mp3_highpass_width_cb(void)
{
    float val = fl_g->input_stream_mp3_highpass_width->value();

    if (val < 0.001 || val > 16.0) {
        fl_alert(_("The value must be between 0.001 kHz and 16 kHz"));
        fl_g->input_stream_mp3_highpass_width->value(cfg.mp3_codec_stream.highpass_width);
        return;
    }

    lame_enc test_enc;
    test_enc = lame_stream;
    test_enc.gfp = NULL;
    test_enc.highpass_width = val;
    if (lame_enc_init(&test_enc) == 0) {
        cfg.mp3_codec_stream.highpass_width = val;
        lame_stream.highpass_width = val;

        lame_enc_reinit(&lame_stream);
        lame_enc_close(&test_enc);
    }
    else {
        fl_alert(_("The encoder could not be initialized with the provided parameters."));
    }
}

/* Parse the Vorbis quality field.  The menu labels combine the approximate
   bitrate with the Q value ("320k (Q9)", "48k (Q-1)"), free input uses the
   oggenc Q scale as well ("-1.000" .. "10.000", matching oggenc -q).
   Out-of-range values are clamped to the range supported by the loaded
   encoder; only non-numeric input is rejected.  The config/encoder value is
   the raw libvorbis quality (Q / 10). */
static int vorbis_vbr_quality_parse_text(const char *txt, float *quality_out)
{
    if (txt == NULL) {
        return 0;
    }
    while (*txt == ' ' || *txt == '\t') {
        txt++;
    }
    if (*txt == 0) {
        return 0;
    }
    float min_q = vorbis_enc_min_quality() * 10.0f;
    const char *q = strchr(txt, 'Q');
    if (q == NULL) {
        q = strchr(txt, 'q');
    }
    if (q != NULL) {
        q++;
        char *end = NULL;
        float qv = strtof(q, &end);
        if (end == q) {
            return 0;
        }
        if (qv < min_q) qv = min_q;
        if (qv > 10.0f) qv = 10.0f;
        *quality_out = qv / 10.0f;
        return 1;
    }
    char *end = NULL;
    float qv = strtof(txt, &end);
    if (end == txt) {
        return 0;
    }
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') {
        end++;
    }
    if (*end != 0) {
        return 0;
    }
    if (qv < min_q) qv = min_q;
    if (qv > 10.0f) qv = 10.0f;
    *quality_out = qv / 10.0f;
    return 1;
}

/* Approximate bitrate (kbps) of a libvorbis VBR quality value, matching the
   quality table labels. */
static int vorbis_quality_approx_bitrate(float q)
{
    if (q <= -0.15f) return 32;
    if (q <= -0.05f) return 48;
    if (q < 0.05f) return 64;
    if (q < 0.2f) return 80;
    if (q < 0.35f) return 112;
    if (q < 0.45f) return 128;
    if (q < 0.55f) return 160;
    if (q < 0.65f) return 192;
    if (q < 0.75f) return 224;
    if (q < 0.85f) return 256;
    if (q < 0.95f) return 320;
    return 500;
}

static void vorbis_refresh_after_adapt(int is_rec)
{
    if (fl_g == NULL) {
        return;
    }
    sync_vorbis_widgets(is_rec);
    refresh_codec_bitrate_widgets();
    int mode = is_rec ? cfg.vorbis_codec_rec.bitrate_mode : cfg.vorbis_codec_stream.bitrate_mode;
    float q = is_rec ? cfg.vorbis_codec_rec.vbr_quality : cfg.vorbis_codec_stream.vbr_quality;
    if (mode == 1) {
        sync_vorbis_cbr_bitrate_display(is_rec, vorbis_quality_approx_bitrate(q));
    }
}

void choice_stream_vorbis_bitrate_mode_cb(void)
{
    if (fl_g == NULL || fl_g->choice_stream_vorbis_bitrate_mode == NULL) {
        return;
    }
    int cfg_mode = vorbis_mode_to_cfg(fl_g->choice_stream_vorbis_bitrate_mode->value());
    cfg.vorbis_codec_stream.bitrate_mode = cfg_mode;
    prepare_bitrate_for_codec_switch(CHOICE_OGG, 0);
    vorbis_reinit_adapt(0);
    vorbis_refresh_after_adapt(0);
}

void choice_stream_vorbis_vbr_quality_cb(void)
{
    if (fl_g == NULL || fl_g->choice_stream_vorbis_vbr_quality == NULL) {
        return;
    }
    float quality = 0.0f;
    if (!vorbis_vbr_quality_parse_text(fl_g->choice_stream_vorbis_vbr_quality->value(), &quality)) {
        sync_vorbis_widgets(0);
        return;
    }
    cfg.vorbis_codec_stream.vbr_quality = quality;
    vorbis_reinit_adapt(0);
    vorbis_refresh_after_adapt(0);
}

void choice_stream_vorbis_vbr_min_bitrate_cb(void)
{
    if (fl_g == NULL || fl_g->choice_stream_vorbis_vbr_min_bitrate == NULL) {
        return;
    }
    int *br_list = NULL;
    int num_of_bitrates = get_bitrate_list_for_codec(CHOICE_OGG, &br_list);
    int sel = fl_g->choice_stream_vorbis_vbr_min_bitrate->value();
    int selected_bitrate = (sel > 0 && sel <= num_of_bitrates) ? br_list[sel - 1] : 0;
    cfg.vorbis_codec_stream.vbr_min_bitrate = selected_bitrate;
    vorbis_reinit_adapt(0);
    vorbis_refresh_after_adapt(0);
}

void choice_stream_vorbis_vbr_max_bitrate_cb(void)
{
    if (fl_g == NULL || fl_g->choice_stream_vorbis_vbr_max_bitrate == NULL) {
        return;
    }
    int *br_list = NULL;
    int num_of_bitrates = get_bitrate_list_for_codec(CHOICE_OGG, &br_list);
    int sel = fl_g->choice_stream_vorbis_vbr_max_bitrate->value();
    int selected_bitrate = (sel > 0 && sel <= num_of_bitrates) ? br_list[sel - 1] : 0;
    cfg.vorbis_codec_stream.vbr_max_bitrate = selected_bitrate;
    vorbis_reinit_adapt(0);
    vorbis_refresh_after_adapt(0);
}

void choice_stream_opus_bitrate_mode_cb(void)
{
    opus_enc test_enc;
    int mode = fl_g->choice_stream_opus_bitrate_mode->value();

    if (mode < 0 || mode > 2) {
        mode = 0;
    }
    test_enc = opus_stream;
    test_enc.encoder = NULL;
    test_enc.fmp4_mux = NULL;
    memset(&test_enc.os, 0, sizeof(test_enc.os));
    test_enc.bitrate_mode = mode;

    if (opus_enc_init(&test_enc) == 0) {
        cfg.opus_codec_stream.bitrate_mode = mode;
        opus_stream.bitrate_mode = mode;

        opus_enc_init(&opus_stream);
        opus_enc_close(&test_enc);
    }
    else {
        fl_g->choice_stream_opus_bitrate_mode->value(cfg.opus_codec_stream.bitrate_mode);
        opus_enc_close(&test_enc);
        printf("choice_stream_opus_bitrate_mode_cb: Illegal value\n");
    }
}

void choice_stream_opus_audio_type_cb(void)
{
    opus_enc test_enc;

    test_enc = opus_stream;
    test_enc.encoder = NULL;
    test_enc.fmp4_mux = NULL;
    memset(&test_enc.os, 0, sizeof(test_enc.os));
    test_enc.audio_type = fl_g->choice_stream_opus_audio_type->value();

    if (opus_enc_init(&test_enc) == 0) {
        cfg.opus_codec_stream.audio_type = fl_g->choice_stream_opus_audio_type->value();
        opus_stream.audio_type = fl_g->choice_stream_opus_audio_type->value();

        opus_enc_init(&opus_stream);
        opus_enc_close(&test_enc);
    }
    else {
        fl_g->choice_stream_opus_audio_type->value(cfg.opus_codec_stream.audio_type);
        opus_enc_close(&test_enc);
        printf("choice_stream_opus_audio_type_cb: Illegal value\n");
    }
}

void choice_stream_opus_quality_cb(void)
{
    opus_enc test_enc;

    test_enc = opus_stream;
    test_enc.encoder = NULL;
    test_enc.fmp4_mux = NULL;
    memset(&test_enc.os, 0, sizeof(test_enc.os));
    test_enc.quality = fl_g->choice_stream_opus_quality->value();

    if (opus_enc_init(&test_enc) == 0) {
        cfg.opus_codec_stream.quality = fl_g->choice_stream_opus_quality->value();
        opus_stream.quality = fl_g->choice_stream_opus_quality->value();

        opus_enc_init(&opus_stream);
        opus_enc_close(&test_enc);
    }
    else {
        if (fl_g->choice_stream_opus_quality != NULL) {
            fl_g->choice_stream_opus_quality->value(cfg.opus_codec_stream.quality);
        }
        opus_enc_close(&test_enc);
        printf("choice_stream_opus_quality_cb: Illegal value\n");
    }
}

void choice_stream_opus_bandwidth_cb(void)
{
    opus_enc test_enc;

    test_enc = opus_stream;
    test_enc.encoder = NULL;
    test_enc.fmp4_mux = NULL;
    memset(&test_enc.os, 0, sizeof(test_enc.os));
    test_enc.bandwidth = fl_g->choice_stream_opus_bandwidth->value();

    if (opus_enc_init(&test_enc) == 0) {
        cfg.opus_codec_stream.bandwidth = fl_g->choice_stream_opus_bandwidth->value();
        opus_stream.bandwidth = fl_g->choice_stream_opus_bandwidth->value();

        opus_enc_init(&opus_stream);
        opus_enc_close(&test_enc);
    }
    else {
        fl_g->choice_stream_opus_bandwidth->value(cfg.opus_codec_stream.bandwidth);
        opus_enc_close(&test_enc);
        printf("choice_stream_opus_bandwidth_cb: Illegal value\n");
    }
}

void choice_stream_aac_profile_cb(void)
{
#ifdef HAVE_LIBFDK_AAC
    int old_val = cfg.aac_codec_stream.profile;
    int old_channel = cfg.audio.channel;
    int val = fl_g->choice_stream_aac_profile->value();

    if (val < CHOICE_AAC_PROFILE_AUTO || val > CHOICE_AAC_PROFILE_XHE) {
        fl_g->choice_stream_aac_profile->value(old_val);
        return;
    }
    if (val == old_val) {
        update_aac_gui_state();
        return;
    }
    int old_rs_active = cfg.audio.resampler_active;
    int old_rs_freq = cfg.audio.resampler_freq;
    int old_rs_active_rec = cfg.audio.resampler_active_rec;
    int old_rs_freq_rec = cfg.audio.resampler_freq_rec;
    cfg.aac_codec_stream.profile = val;
    if (val == CHOICE_AAC_PROFILE_HE_AACv2 && cfg.audio.channel != 2) {
        set_global_channel_mode(2);
        print_info(_("HE-AAC v2 requires Stereo; channel mode set to Stereo."), 1);
    }
    else if (aac_profile_is_xhe(val) && cfg.aac_codec_stream.bitrate_mode == CHOICE_CBR &&
             cfg.audio.bitrate == 12 && cfg.audio.channel != 1) {
        set_global_channel_mode(1);
        print_info(_("xHE-AAC at 12 kbps CBR requires Mono; channel mode set to Mono."), 1);
    }
    resampler_ensure_supported(CHOICE_AAC, codec_cfg_from_name(cfg.rec.codec), 1);
    rebuild_resampler_choices();
    int reinit_rc = try_reinit_aac_stream();
    int recovered_failsafe = 0;
    if (reinit_rc != 0) {
        int old_b = cfg.audio.bitrate;
        int fb = 128;
        if (old_b != fb && bitrate_allowed_for_codec(CHOICE_AAC, 0, fb)) {
            cfg.audio.bitrate = fb;
            if (try_reinit_aac_stream() == 0) {
                log_bitrate_failsafe(old_b, fb, CHOICE_AAC);
                reinit_rc = 0;
                recovered_failsafe = 1;
            }
            else {
                cfg.audio.bitrate = old_b;
            }
        }
    }
    if (reinit_rc != 0) {
        cfg.aac_codec_stream.profile = old_val;
        cfg.audio.resampler_active = old_rs_active;
        cfg.audio.resampler_freq = old_rs_freq;
        cfg.audio.resampler_active_rec = old_rs_active_rec;
        cfg.audio.resampler_freq_rec = old_rs_freq_rec;
        rebuild_resampler_choices();
        if (cfg.audio.channel != old_channel) {
            set_global_channel_mode(old_channel);
        }
        fl_g->choice_stream_aac_profile->value(old_val);
        fl_g->choice_stream_aac_profile->redraw();
        printf("choice_stream_aac_profile_cb: Illegal value\n");
    }
    else {
        print_info(_("AAC profile changed"), 0);
        aac_emit_profile_hints(1);
    }
    update_aac_gui_state();
    if (recovered_failsafe) {
        sync_stream_bitrate_display(CHOICE_AAC, cfg.audio.bitrate);
    }
#endif
}

void choice_stream_aac_afterburner_cb(void)
{
#ifdef HAVE_LIBFDK_AAC
    int old_val = cfg.aac_codec_stream.afterburner;
    int val = fl_g->choice_stream_aac_afterburner->value();

    if (val < 0 || val > 1) {
        fl_g->choice_stream_aac_afterburner->value(old_val);
        return;
    }
    if (val == old_val) {
        return;
    }
    cfg.aac_codec_stream.afterburner = val;
    if (try_reinit_aac_stream() != 0) {
        cfg.aac_codec_stream.afterburner = old_val;
        fl_g->choice_stream_aac_afterburner->value(old_val);
        fl_g->choice_stream_aac_afterburner->redraw();
        printf("choice_stream_aac_afterburner_cb: Illegal value\n");
    }
#endif
}

void choice_stream_aac_bitrate_mode_cb(void)
{
#ifdef HAVE_LIBFDK_AAC
    int old_val = cfg.aac_codec_stream.bitrate_mode;
    int val = fl_g->choice_stream_aac_bitrate_mode->value();

    if (val != CHOICE_CBR && val != CHOICE_VBR) {
        fl_g->choice_stream_aac_bitrate_mode->value(old_val);
        return;
    }
    if (val == old_val) {
        update_aac_gui_state();
        return;
    }
    int old_channel = cfg.audio.channel;
    cfg.aac_codec_stream.bitrate_mode = val;
    if (val == CHOICE_CBR && cfg.audio.bitrate == 12 &&
        aac_profile_is_xhe(cfg.aac_codec_stream.profile) && cfg.audio.channel != 1) {
        set_global_channel_mode(1);
        print_info(_("xHE-AAC at 12 kbps CBR requires Mono; channel mode set to Mono."), 1);
    }
    if (try_reinit_aac_stream() != 0) {
        cfg.aac_codec_stream.bitrate_mode = old_val;
        if (cfg.audio.channel != old_channel) {
            set_global_channel_mode(old_channel);
        }
        fl_g->choice_stream_aac_bitrate_mode->value(old_val);
        fl_g->choice_stream_aac_bitrate_mode->redraw();
        printf("choice_stream_aac_bitrate_mode_cb: Illegal value\n");
    }
    update_aac_gui_state();
#endif
}

void choice_stream_aac_vbr_level_cb(void)
{
#ifdef HAVE_LIBFDK_AAC
    int old_val = cfg.aac_codec_stream.vbr_level;
    int val = fl_g->choice_stream_aac_vbr_level->value();

    if (val < 0 || val > 6) {
        fl_g->choice_stream_aac_vbr_level->value(old_val);
        return;
    }
    if (val == old_val) {
        update_aac_gui_state();
        return;
    }
    cfg.aac_codec_stream.vbr_level = val;
    if (try_reinit_aac_stream() != 0) {
        cfg.aac_codec_stream.vbr_level = old_val;
        fl_g->choice_stream_aac_vbr_level->value(old_val);
        fl_g->choice_stream_aac_vbr_level->redraw();
        printf("choice_stream_aac_vbr_level_cb: Illegal value\n");
    }
    else {
        print_info(_("AAC VBR level changed"), 0);
    }
    update_aac_gui_state();
#endif
}

void choice_stream_aac_bitrate_cb(void)
{
#ifdef HAVE_LIBFDK_AAC
    int new_bitrate = parse_bitrate_text(fl_g->choice_stream_aac_bitrate->value());
    apply_stream_aac_bitrate(new_bitrate);
#endif
}

void radio_stream_flac_bit_depth_16_cb(void)
{
    flac_enc test_enc;

    test_enc = flac_stream;
    test_enc.bit_depth = 16;

    if (flac_enc_init(&test_enc) == 0) {
        cfg.flac_codec_stream.bit_depth = test_enc.bit_depth;
        flac_stream.bit_depth = test_enc.bit_depth;

        flac_enc_init(&flac_stream);
        flac_enc_close(&test_enc);
    }
    else {
        fl_g->radio_stream_flac_bit_depth_24->setonly();
        printf("radio_stream_flac_bit_depth_16_cb: Illegal value\n");
    }
}
void radio_stream_flac_bit_depth_24_cb(void)
{
    flac_enc test_enc;

    test_enc = flac_stream;
    test_enc.bit_depth = 24;

    if (flac_enc_init(&test_enc) == 0) {
        cfg.flac_codec_stream.bit_depth = test_enc.bit_depth;
        flac_stream.bit_depth = test_enc.bit_depth;

        flac_enc_init(&flac_stream);
        flac_enc_close(&test_enc);
    }
    else {
        fl_g->radio_stream_flac_bit_depth_16->setonly();
        printf("radio_stream_flac_bit_depth_24: Illegal value\n");
    }
}

void choice_rec_mp3_enc_quality_cb(void)
{
    lame_enc test_enc;

    test_enc = lame_rec;
    test_enc.gfp = NULL;
    test_enc.enc_quality = fl_g->choice_rec_mp3_enc_quality->value();

    if (lame_enc_init(&test_enc) == 0) {
        cfg.mp3_codec_rec.enc_quality = fl_g->choice_rec_mp3_enc_quality->value();
        lame_rec.enc_quality = fl_g->choice_rec_mp3_enc_quality->value();

        lame_enc_reinit(&lame_rec);
        lame_enc_close(&test_enc);
    }
    else {
        printf("choice_rec_mp3_enc_quality_cb: Illegal value\n");
    }
}
void choice_rec_mp3_stereo_mode_cb(void)
{
    if (fl_g->choice_rec_mp3_stereo_mode == NULL) {
        return;
    }
    int val = fl_g->choice_rec_mp3_stereo_mode->value();
    if (val < 0 || val > 3) {
        return;
    }

    cfg.mp3_codec_rec.stereo_mode = val;
    lame_rec.stereo_mode = val;
    if (val == 0) {
        /* Auto is independent of the global channel mode */
        lame_enc_reinit(&lame_rec);
        return;
    }
    if (val == 3) {
        if (cfg.audio.channel != 1) {
            set_global_channel_mode(1);
        }
        else {
            lame_enc_reinit(&lame_rec);
        }
    }
    else if (cfg.audio.channel != 2) {
        set_global_channel_mode(2);
    }
    else {
        lame_enc_reinit(&lame_rec);
    }
    sync_mp3_channel_widgets(cfg.audio.channel);
}
void choice_rec_mp3_bitrate_mode_cb(void)
{
    lame_enc test_enc;
    int mode = mp3_mode_ui_to_cfg(fl_g->choice_rec_mp3_bitrate_mode->value());

    test_enc = lame_rec;
    test_enc.gfp = NULL;
    test_enc.bitrate_mode = mode;

    if (lame_enc_init(&test_enc) == 0) {
        cfg.mp3_codec_rec.bitrate_mode = mode;
        lame_rec.bitrate_mode = mode;

        lame_enc_reinit(&lame_rec);
        lame_enc_close(&test_enc);
        sync_mp3_vbr_bitrate_to_quality(1);
    }
    else {
        fl_g->choice_rec_mp3_bitrate_mode->value(mp3_mode_cfg_to_ui(cfg.mp3_codec_rec.bitrate_mode));
        printf("choice_rec_mp3_bitrate_mode_cb: Illegal value\n");
    }
}
void choice_rec_mp3_vbr_quality_cb(void)
{
    apply_mp3_vbr_quality_from_widget(1);
}

void check_rec_mp3_vbr_old_cb(void)
{
    if (fl_g->check_rec_mp3_vbr_old == NULL) {
        return;
    }
    int val = fl_g->check_rec_mp3_vbr_old->value() ? 1 : 0;
    cfg.mp3_codec_rec.vbr_old = val;
    lame_rec.vbr_old = val;
    lame_enc_reinit(&lame_rec);
}
void choice_rec_mp3_vbr_min_bitrate_cb(void)
{
    int sr = mp3_effective_samplerate(1);
    int requested = parse_bitrate_text(fl_g->choice_rec_mp3_vbr_min_bitrate->value());
    int selected = (requested > 0) ? normalize_mp3_bitrate_for_sr(sr, requested) : cfg.mp3_codec_rec.vbr_min_bitrate;

    lame_enc test_enc;
    test_enc = lame_rec;
    test_enc.gfp = NULL;
    test_enc.vbr_min_bitrate = selected;

    if (lame_enc_init(&test_enc) == 0) {
        cfg.mp3_codec_rec.vbr_min_bitrate = selected;
        lame_rec.vbr_min_bitrate = selected;
        lame_enc_reinit(&lame_rec);
        lame_enc_close(&test_enc);
    }
    else {
        printf("choice_rec_mp3_vbr_min_bitrate_cb: Illegal value\n");
    }
    refresh_mp3_vbr_limits();
}
void choice_rec_mp3_vbr_max_bitrate_cb(void)
{
    int sr = mp3_effective_samplerate(1);
    int requested = parse_bitrate_text(fl_g->choice_rec_mp3_vbr_max_bitrate->value());
    int selected = (requested > 0) ? normalize_mp3_bitrate_for_sr(sr, requested) : cfg.mp3_codec_rec.vbr_max_bitrate;

    lame_enc test_enc;
    test_enc = lame_rec;
    test_enc.gfp = NULL;
    test_enc.vbr_max_bitrate = selected;

    if (lame_enc_init(&test_enc) == 0) {
        cfg.mp3_codec_rec.vbr_max_bitrate = selected;
        lame_rec.vbr_max_bitrate = selected;
        lame_enc_reinit(&lame_rec);
        lame_enc_close(&test_enc);
    }
    else {
        printf("choice_rec_mp3_vbr_max_bitrate_cb: Illegal value\n");
    }
    refresh_mp3_vbr_limits();
}

void check_rec_mp3_force_min_bitrate_cb(void)
{
    cfg.mp3_codec_rec.vbr_force_min_bitrate = fl_g->check_rec_mp3_force_min_bitrate->value();
    lame_rec.vbr_force_min_bitrate = cfg.mp3_codec_rec.vbr_force_min_bitrate;
    lame_enc_reinit(&lame_rec);
}

void choice_rec_mp3_resampling_freq_cb(void)
{
    int val = fl_g->choice_rec_mp3_resampling_freq->value();

    lame_enc test_enc;
    test_enc = lame_rec;
    test_enc.gfp = NULL;

    switch (val) {
    case CHOICE_MP3_RESAMPLING_DISABLED:
        test_enc.samplerate_out = test_enc.samplerate_in;
        break;
    case CHOICE_MP3_RESAMPLING_8000:
        test_enc.samplerate_out = 8000;
        break;
    case CHOICE_MP3_RESAMPLING_11025:
        test_enc.samplerate_out = 11025;
        break;
    case CHOICE_MP3_RESAMPLING_12000:
        test_enc.samplerate_out = 12000;
        break;
    case CHOICE_MP3_RESAMPLING_16000:
        test_enc.samplerate_out = 16000;
        break;
    case CHOICE_MP3_RESAMPLING_22050:
        test_enc.samplerate_out = 22050;
        break;
    case CHOICE_MP3_RESAMPLING_24000:
        test_enc.samplerate_out = 24000;
        break;
    case CHOICE_MP3_RESAMPLING_32000:
        test_enc.samplerate_out = 32000;
        break;
    case CHOICE_MP3_RESAMPLING_44100:
        test_enc.samplerate_out = 44100;
        break;
    case CHOICE_MP3_RESAMPLING_48000:
        test_enc.samplerate_out = 48000;
        break;
    default:
        printf("illegal resampling frequency provdided\n");
        return;
    }

    if (lame_enc_init(&test_enc) == 0) {
        if (val == CHOICE_MP3_RESAMPLING_DISABLED) {
            cfg.mp3_codec_rec.resampling_freq = CHOICE_MP3_RESAMPLING_DISABLED;
        }
        else {
            cfg.mp3_codec_rec.resampling_freq = test_enc.samplerate_out;
        }

        lame_rec.samplerate_out = test_enc.samplerate_out;

        refresh_mp3_vbr_limits();
        refresh_codec_bitrate_widgets();
        lame_enc_reinit(&lame_rec);
        lame_enc_close(&test_enc);
    }
    else {
        fl_alert(_("The encoder could not be initialized with the provided parameters."));
    }
}

void check_rec_mp3_activate_lowpass_freq_cb(void)
{
    cfg.mp3_codec_rec.lowpass_freq_active = fl_g->check_rec_mp3_activate_lowpass_freq->value();
    cfg.mp3_codec_rec.lowpass_freq_active == 1 ? fl_g->input_rec_mp3_lowpass_freq->activate() : fl_g->input_rec_mp3_lowpass_freq->deactivate();

    lame_rec.lowpass_freq = cfg.mp3_codec_rec.lowpass_freq * cfg.mp3_codec_rec.lowpass_freq_active;
    lame_enc_reinit(&lame_rec);
}

void input_rec_mp3_lowpass_freq_cb(void)
{
    float val = fl_g->input_rec_mp3_lowpass_freq->value();

    if (val < 0.001 || val > 50.0) {
        fl_alert(_("The value must be between 0.001 kHz and 50 kHz"));
        fl_g->input_rec_mp3_lowpass_freq->value(cfg.mp3_codec_rec.lowpass_freq);
        return;
    }

    lame_enc test_enc;
    test_enc = lame_rec;
    test_enc.gfp = NULL;
    test_enc.lowpass_freq = val;
    if (lame_enc_init(&test_enc) == 0) {
        cfg.mp3_codec_rec.lowpass_freq = val;
        lame_rec.lowpass_freq = val;

        lame_enc_reinit(&lame_rec);
        lame_enc_close(&test_enc);
    }
    else {
        fl_alert(_("The encoder could not be initialized with the provided parameters."));
    }
}

void check_rec_mp3_activate_lowpass_width_cb(void)
{
    cfg.mp3_codec_rec.lowpass_width_active = fl_g->check_rec_mp3_activate_lowpass_width->value();
    cfg.mp3_codec_rec.lowpass_width_active == 1 ? fl_g->input_rec_mp3_lowpass_width->activate() : fl_g->input_rec_mp3_lowpass_width->deactivate();

    lame_rec.lowpass_width = cfg.mp3_codec_rec.lowpass_width * cfg.mp3_codec_rec.lowpass_width_active;
    lame_enc_reinit(&lame_rec);
}

void input_rec_mp3_lowpass_width_cb(void)
{
    float val = fl_g->input_rec_mp3_lowpass_width->value();

    if (val < 0.001 || val > 16.0) {
        fl_alert(_("The value must be between 0.001 kHz and 16 kHz"));
        fl_g->input_rec_mp3_lowpass_width->value(cfg.mp3_codec_rec.lowpass_width);
        return;
    }

    lame_enc test_enc;
    test_enc = lame_rec;
    test_enc.gfp = NULL;
    test_enc.lowpass_width = val;
    if (lame_enc_init(&test_enc) == 0) {
        cfg.mp3_codec_rec.lowpass_width = val;
        lame_rec.lowpass_width = val;

        lame_enc_reinit(&lame_rec);
        lame_enc_close(&test_enc);
    }
    else {
        fl_alert(_("The encoder could not be initialized with the provided parameters."));
    }
}

void check_rec_mp3_activate_highpass_freq_cb(void)
{
    cfg.mp3_codec_rec.highpass_freq_active = fl_g->check_rec_mp3_activate_highpass_freq->value();
    cfg.mp3_codec_rec.highpass_freq_active == 1 ? fl_g->input_rec_mp3_highpass_freq->activate() : fl_g->input_rec_mp3_highpass_freq->deactivate();

    lame_rec.highpass_freq = cfg.mp3_codec_rec.highpass_freq * cfg.mp3_codec_rec.highpass_freq_active;
    lame_enc_reinit(&lame_rec);
}

void input_rec_mp3_highpass_freq_cb(void)
{
    float val = fl_g->input_rec_mp3_highpass_freq->value();

    if (val < 0.001 || val > 16.0) {
        fl_alert(_("The value must be between 0.001 kHz and 16 kHz"));
        fl_g->input_rec_mp3_highpass_freq->value(cfg.mp3_codec_rec.highpass_freq);
        return;
    }

    lame_enc test_enc;
    test_enc = lame_rec;
    test_enc.gfp = NULL;
    test_enc.highpass_freq = val;
    if (lame_enc_init(&test_enc) == 0) {
        cfg.mp3_codec_rec.highpass_freq = val;
        lame_rec.highpass_freq = val;

        lame_enc_reinit(&lame_rec);
        lame_enc_close(&test_enc);
    }
    else {
        fl_alert(_("The encoder could not be initialized with the provided parameters."));
    }
}

void check_rec_mp3_activate_highpass_width_cb(void)
{
    cfg.mp3_codec_rec.highpass_width_active = fl_g->check_rec_mp3_activate_highpass_width->value();
    cfg.mp3_codec_rec.highpass_width_active == 1 ? fl_g->input_rec_mp3_highpass_width->activate() : fl_g->input_rec_mp3_highpass_width->deactivate();

    lame_rec.highpass_width = cfg.mp3_codec_rec.highpass_width * cfg.mp3_codec_rec.highpass_width_active;
    lame_enc_reinit(&lame_rec);
}

void input_rec_mp3_highpass_width_cb(void)
{
    float val = fl_g->input_rec_mp3_highpass_width->value();

    if (val < 0.001 || val > 16.0) {
        fl_alert(_("The value must be between 0.001 kHz and 16 kHz"));
        fl_g->input_rec_mp3_highpass_width->value(cfg.mp3_codec_rec.highpass_width);
        return;
    }

    lame_enc test_enc;
    test_enc = lame_rec;
    test_enc.gfp = NULL;
    test_enc.highpass_width = val;
    if (lame_enc_init(&test_enc) == 0) {
        cfg.mp3_codec_rec.highpass_width = val;
        lame_rec.highpass_width = val;

        lame_enc_reinit(&lame_rec);
        lame_enc_close(&test_enc);
    }
    else {
        fl_alert(_("The encoder could not be initialized with the provided parameters."));
    }
}

void choice_rec_vorbis_bitrate_mode_cb(void)
{
    if (fl_g == NULL || fl_g->choice_rec_vorbis_bitrate_mode == NULL) {
        return;
    }
    int cfg_mode = vorbis_mode_to_cfg(fl_g->choice_rec_vorbis_bitrate_mode->value());
    cfg.vorbis_codec_rec.bitrate_mode = cfg_mode;
    prepare_bitrate_for_codec_switch(CHOICE_OGG, 1);
    vorbis_reinit_adapt(1);
    vorbis_refresh_after_adapt(1);
}

void choice_rec_vorbis_vbr_quality_cb(void)
{
    if (fl_g == NULL || fl_g->choice_rec_vorbis_vbr_quality == NULL) {
        return;
    }
    float quality = 0.0f;
    if (!vorbis_vbr_quality_parse_text(fl_g->choice_rec_vorbis_vbr_quality->value(), &quality)) {
        sync_vorbis_widgets(1);
        return;
    }
    cfg.vorbis_codec_rec.vbr_quality = quality;
    vorbis_reinit_adapt(1);
    vorbis_refresh_after_adapt(1);
}

void choice_rec_vorbis_vbr_min_bitrate_cb(void)
{
    if (fl_g == NULL || fl_g->choice_rec_vorbis_vbr_min_bitrate == NULL) {
        return;
    }
    int *br_list = NULL;
    int num_of_bitrates = get_bitrate_list_for_codec(CHOICE_OGG, &br_list);
    int sel = fl_g->choice_rec_vorbis_vbr_min_bitrate->value();
    int selected_bitrate = (sel > 0 && sel <= num_of_bitrates) ? br_list[sel - 1] : 0;
    cfg.vorbis_codec_rec.vbr_min_bitrate = selected_bitrate;
    vorbis_reinit_adapt(1);
    vorbis_refresh_after_adapt(1);
}

void choice_rec_vorbis_vbr_max_bitrate_cb(void)
{
    if (fl_g == NULL || fl_g->choice_rec_vorbis_vbr_max_bitrate == NULL) {
        return;
    }
    int *br_list = NULL;
    int num_of_bitrates = get_bitrate_list_for_codec(CHOICE_OGG, &br_list);
    int sel = fl_g->choice_rec_vorbis_vbr_max_bitrate->value();
    int selected_bitrate = (sel > 0 && sel <= num_of_bitrates) ? br_list[sel - 1] : 0;
    cfg.vorbis_codec_rec.vbr_max_bitrate = selected_bitrate;
    vorbis_reinit_adapt(1);
    vorbis_refresh_after_adapt(1);
}

void choice_rec_opus_bitrate_mode_cb(void)
{
    opus_enc test_enc;
    int mode = fl_g->choice_rec_opus_bitrate_mode->value();

    if (mode < 0 || mode > 2) {
        mode = 0;
    }
    test_enc = opus_rec;
    test_enc.encoder = NULL;
    test_enc.fmp4_mux = NULL;
    memset(&test_enc.os, 0, sizeof(test_enc.os));
    test_enc.bitrate_mode = mode;

    if (opus_enc_init(&test_enc) == 0) {
        cfg.opus_codec_rec.bitrate_mode = mode;
        opus_rec.bitrate_mode = mode;

        opus_enc_init(&opus_rec);
        opus_enc_close(&test_enc);
    }
    else {
        fl_g->choice_rec_opus_bitrate_mode->value(cfg.opus_codec_rec.bitrate_mode);
        opus_enc_close(&test_enc);
        printf("choice_rec_opus_bitrate_mode_cb: Illegal value\n");
    }
}

void choice_rec_opus_audio_type_cb(void)
{
    opus_enc test_enc;

    test_enc = opus_rec;
    test_enc.encoder = NULL;
    test_enc.fmp4_mux = NULL;
    memset(&test_enc.os, 0, sizeof(test_enc.os));
    test_enc.audio_type = fl_g->choice_rec_opus_audio_type->value();

    if (opus_enc_init(&test_enc) == 0) {
        cfg.opus_codec_rec.audio_type = fl_g->choice_rec_opus_audio_type->value();
        opus_rec.audio_type = fl_g->choice_rec_opus_audio_type->value();

        opus_enc_init(&opus_rec);
        opus_enc_close(&test_enc);
    }
    else {
        fl_g->choice_rec_opus_audio_type->value(cfg.opus_codec_rec.audio_type);
        opus_enc_close(&test_enc);
        printf("choice_rec_opus_audio_type_cb: Illegal value\n");
    }
}

void choice_rec_opus_quality_cb(void)
{
    opus_enc test_enc;

    test_enc = opus_rec;
    test_enc.encoder = NULL;
    test_enc.fmp4_mux = NULL;
    memset(&test_enc.os, 0, sizeof(test_enc.os));
    test_enc.quality = fl_g->choice_rec_opus_quality->value();

    if (opus_enc_init(&test_enc) == 0) {
        cfg.opus_codec_rec.quality = fl_g->choice_rec_opus_quality->value();
        opus_rec.quality = fl_g->choice_rec_opus_quality->value();

        opus_enc_init(&opus_rec);
        opus_enc_close(&test_enc);
    }
    else {
        fl_g->choice_rec_opus_quality->value(cfg.opus_codec_rec.quality);
        opus_enc_close(&test_enc);
        printf("choice_rec_opus_quality_cb: Illegal value\n");
    }
}

void choice_rec_opus_bandwidth_cb(void)
{
    opus_enc test_enc;

    test_enc = opus_rec;
    test_enc.encoder = NULL;
    test_enc.fmp4_mux = NULL;
    memset(&test_enc.os, 0, sizeof(test_enc.os));
    test_enc.bandwidth = fl_g->choice_rec_opus_bandwidth->value();

    if (opus_enc_init(&test_enc) == 0) {
        cfg.opus_codec_rec.bandwidth = fl_g->choice_rec_opus_bandwidth->value();
        opus_rec.bandwidth = fl_g->choice_rec_opus_bandwidth->value();

        opus_enc_init(&opus_rec);
        opus_enc_close(&test_enc);
    }
    else {
        fl_g->choice_rec_opus_bandwidth->value(cfg.opus_codec_rec.bandwidth);
        opus_enc_close(&test_enc);
        printf("choice_rec_opus_bandwidth_cb: Illegal value\n");
    }
}

void choice_rec_aac_profile_cb(void)
{
#ifdef HAVE_LIBFDK_AAC
    int old_val = cfg.aac_codec_rec.profile;
    int old_mp4 = cfg.rec.mp4_container;
    int old_channel = cfg.audio.channel;
    int val = fl_g->choice_rec_aac_profile->value();

    if (val < CHOICE_AAC_PROFILE_AUTO || val > CHOICE_AAC_PROFILE_XHE) {
        fl_g->choice_rec_aac_profile->value(old_val);
        return;
    }
    if (val == old_val) {
        update_aac_gui_state();
        return;
    }
    int old_rs_active = cfg.audio.resampler_active;
    int old_rs_freq = cfg.audio.resampler_freq;
    int old_rs_active_rec = cfg.audio.resampler_active_rec;
    int old_rs_freq_rec = cfg.audio.resampler_freq_rec;
    cfg.aac_codec_rec.profile = val;
    /* xHE-AAC (and Auto while the xHE encoder is available) selects the
       fragmented MP4 container automatically; the checkbox stays enabled so
       the user can switch back to a raw stream at any time. */
    if (aac_profile_is_xhe(val)) {
        cfg.rec.mp4_container = 1;
        cfg.aac_codec_rec.container = 1;
    }
    if (val == CHOICE_AAC_PROFILE_HE_AACv2 && cfg.audio.channel != 2) {
        set_global_channel_mode(2);
        print_info(_("HE-AAC v2 requires Stereo; channel mode set to Stereo."), 1);
    }
    else if (aac_profile_is_xhe(val) && cfg.aac_codec_rec.bitrate_mode == CHOICE_CBR &&
             cfg.rec.bitrate == 12 && cfg.audio.channel != 1) {
        set_global_channel_mode(1);
        print_info(_("xHE-AAC at 12 kbps CBR requires Mono; channel mode set to Mono."), 1);
    }
    resampler_ensure_supported(codec_cfg_from_name(cfg.audio.codec), CHOICE_AAC, 1);
    rebuild_resampler_choices();
    int reinit_rc = try_reinit_aac_rec();
    int recovered_failsafe = 0;
    if (reinit_rc != 0) {
        int old_b = cfg.rec.bitrate;
        int fb = 128;
        if (old_b != fb && bitrate_allowed_for_codec(CHOICE_AAC, 1, fb)) {
            cfg.rec.bitrate = fb;
            if (try_reinit_aac_rec() == 0) {
                log_bitrate_failsafe(old_b, fb, CHOICE_AAC);
                reinit_rc = 0;
                recovered_failsafe = 1;
            }
            else {
                cfg.rec.bitrate = old_b;
            }
        }
    }
    if (reinit_rc != 0) {
        cfg.aac_codec_rec.profile = old_val;
        cfg.rec.mp4_container = old_mp4;
        cfg.audio.resampler_active = old_rs_active;
        cfg.audio.resampler_freq = old_rs_freq;
        cfg.audio.resampler_active_rec = old_rs_active_rec;
        cfg.audio.resampler_freq_rec = old_rs_freq_rec;
        rebuild_resampler_choices();
        if (cfg.audio.channel != old_channel) {
            set_global_channel_mode(old_channel);
        }
        fl_g->choice_rec_aac_profile->value(old_val);
        fl_g->choice_rec_aac_profile->redraw();
        printf("choice_rec_aac_profile_cb: Illegal value\n");
    }
    else {
        fl_g->check_rec_aac_mp4->value(cfg.rec.mp4_container);
        sync_container_widgets();
        if (!strcmp(cfg.rec.codec, "aac")) {
            test_file_extension();
        }
        print_info(_("AAC profile changed"), 0);
        aac_emit_profile_hints(0);
    }
    update_aac_gui_state();
    if (recovered_failsafe) {
        sync_rec_bitrate_display(CHOICE_AAC, cfg.rec.bitrate);
    }
#endif
}

void choice_rec_aac_afterburner_cb(void)
{
#ifdef HAVE_LIBFDK_AAC
    int old_val = cfg.aac_codec_rec.afterburner;
    int val = fl_g->choice_rec_aac_afterburner->value();

    if (val < 0 || val > 1) {
        fl_g->choice_rec_aac_afterburner->value(old_val);
        return;
    }
    if (val == old_val) {
        return;
    }
    cfg.aac_codec_rec.afterburner = val;
    if (try_reinit_aac_rec() != 0) {
        cfg.aac_codec_rec.afterburner = old_val;
        fl_g->choice_rec_aac_afterburner->value(old_val);
        fl_g->choice_rec_aac_afterburner->redraw();
        printf("choice_rec_aac_afterburner_cb: Illegal value\n");
    }
#endif
}

void choice_rec_aac_bitrate_mode_cb(void)
{
#ifdef HAVE_LIBFDK_AAC
    int old_val = cfg.aac_codec_rec.bitrate_mode;
    int val = fl_g->choice_rec_aac_bitrate_mode->value();

    if (val != CHOICE_CBR && val != CHOICE_VBR) {
        fl_g->choice_rec_aac_bitrate_mode->value(old_val);
        return;
    }
    if (val == old_val) {
        update_aac_gui_state();
        return;
    }
    int old_channel = cfg.audio.channel;
    cfg.aac_codec_rec.bitrate_mode = val;
    if (val == CHOICE_CBR && cfg.rec.bitrate == 12 &&
        aac_profile_is_xhe(cfg.aac_codec_rec.profile) && cfg.audio.channel != 1) {
        set_global_channel_mode(1);
        print_info(_("xHE-AAC at 12 kbps CBR requires Mono; channel mode set to Mono."), 1);
    }
    if (try_reinit_aac_rec() != 0) {
        cfg.aac_codec_rec.bitrate_mode = old_val;
        if (cfg.audio.channel != old_channel) {
            set_global_channel_mode(old_channel);
        }
        fl_g->choice_rec_aac_bitrate_mode->value(old_val);
        fl_g->choice_rec_aac_bitrate_mode->redraw();
        printf("choice_rec_aac_bitrate_mode_cb: Illegal value\n");
    }
    update_aac_gui_state();
#endif
}

void choice_rec_aac_vbr_level_cb(void)
{
#ifdef HAVE_LIBFDK_AAC
    int old_val = cfg.aac_codec_rec.vbr_level;
    int val = fl_g->choice_rec_aac_vbr_level->value();

    if (val < 0 || val > 6) {
        fl_g->choice_rec_aac_vbr_level->value(old_val);
        return;
    }
    if (val == old_val) {
        update_aac_gui_state();
        return;
    }
    cfg.aac_codec_rec.vbr_level = val;
    if (try_reinit_aac_rec() != 0) {
        cfg.aac_codec_rec.vbr_level = old_val;
        fl_g->choice_rec_aac_vbr_level->value(old_val);
        fl_g->choice_rec_aac_vbr_level->redraw();
        printf("choice_rec_aac_vbr_level_cb: Illegal value\n");
    }
    else {
        print_info(_("AAC VBR level changed"), 0);
    }
    update_aac_gui_state();
#endif
}

void choice_rec_aac_bitrate_cb(void)
{
#ifdef HAVE_LIBFDK_AAC
    int new_bitrate = parse_bitrate_text(fl_g->choice_rec_aac_bitrate->value());
    apply_rec_aac_bitrate(new_bitrate);
#endif
}

void check_rec_aac_mp4_cb(void)
{
#ifdef HAVE_LIBFDK_AAC
    int old_val = cfg.rec.mp4_container;
    int old_cont = cfg.aac_codec_rec.container;
    int val = fl_g->check_rec_aac_mp4->value() ? 1 : 0;

    if (recording) {
        fl_g->check_rec_aac_mp4->value(old_val ? 1 : 0);
        fl_g->check_rec_aac_mp4->redraw();
        return;
    }
    if (val == old_val) {
        return;
    }
    cfg.rec.mp4_container = val;
    cfg.aac_codec_rec.container = val ? 1 : 0;
    sync_container_widgets();
    if (try_reinit_aac_rec() != 0) {
        cfg.rec.mp4_container = old_val;
        cfg.aac_codec_rec.container = old_cont;
        sync_container_widgets();
        fl_g->check_rec_aac_mp4->value(old_val);
        fl_g->check_rec_aac_mp4->redraw();
        print_info(_("Warning:\nUnable to initialize the AAC encoder for MP4/M4A recordings"), 1);
    }
    else {
        print_info(cfg.rec.mp4_container ? _("AAC recordings use the fragmented MP4/M4A container") : _("AAC recordings use the raw ADTS/LOAS stream"), 0);
    }
    test_file_extension();
#endif
}

void check_stream_aac_mp4_cb(void)
{
    if (fl_g == NULL || fl_g->check_stream_aac_mp4 == NULL) return;
    if (stream_ui_locked()) {
        sync_stream_protocol_container_widgets();
        return;
    }
    if (aac_profile_is_xhe(cfg.aac_codec_stream.profile)) {
        /* xHE-AAC always streams fragmented MP4; the checkbox is read-only. */
        sync_stream_protocol_container_widgets();
        print_info(_("xHE-AAC streaming always uses the fragmented MP4 container"), 0);
        return;
    }
    int val = fl_g->check_stream_aac_mp4->value() ? 1 : 0;
    int old = cfg.aac_codec_stream.classic_fmp4 ? 1 : 0;
    if (val == old) {
        sync_stream_protocol_container_widgets();
        return;
    }
    cfg.aac_codec_stream.classic_fmp4 = val;
    if (try_reinit_aac_stream() != 0) {
        cfg.aac_codec_stream.classic_fmp4 = old;
        sync_stream_protocol_container_widgets();
        print_info(_("Warning:\nUnable to initialize the AAC encoder for the selected streaming container"), 1);
        return;
    }
    sync_stream_protocol_container_widgets();
    print_info(val ? _("Classic AAC streaming uses the fragmented MP4/CMAF container")
                   : _("Classic AAC streaming uses the raw ADTS/LOAS transport stream"), 0);
}

void check_stream_aac_proto_apply(Fl_Check_Button *widget, int *field, int is_classic,
                                  int is_hls, int is_dash)
{
    int old_val = *field;
    int val = widget->value() ? 1 : 0;

    if (stream_ui_locked()) {
        widget->value(old_val);
        widget->redraw();
        return;
    }
    if (val == old_val)
        return;

    if (!is_classic && !is_hls && !is_dash) {
        widget->value(old_val);
        widget->redraw();
        print_info(_("At least one streaming protocol must stay enabled"), 1);
        return;
    }

    cfg.aac_codec_stream.proto_classic = is_classic;
    cfg.aac_codec_stream.proto_hls = is_hls;
    cfg.aac_codec_stream.proto_dash = is_dash;
    update_aac_gui_state();
    print_protocol_changed_throttled();
}

void check_stream_aac_classic_cb(void)
{
    int val = fl_g->check_stream_aac_classic->value() ? 1 : 0;
    check_stream_aac_proto_apply(fl_g->check_stream_aac_classic, &cfg.aac_codec_stream.proto_classic,
                                 val, cfg.aac_codec_stream.proto_hls, cfg.aac_codec_stream.proto_dash);
}

void check_stream_aac_hls_cb(void)
{
    int val = fl_g->check_stream_aac_hls->value() ? 1 : 0;
    check_stream_aac_proto_apply(fl_g->check_stream_aac_hls, &cfg.aac_codec_stream.proto_hls,
                                 cfg.aac_codec_stream.proto_classic, val, cfg.aac_codec_stream.proto_dash);
}

void check_stream_aac_dash_cb(void)
{
    int val = fl_g->check_stream_aac_dash->value() ? 1 : 0;
    check_stream_aac_proto_apply(fl_g->check_stream_aac_dash, &cfg.aac_codec_stream.proto_dash,
                                 cfg.aac_codec_stream.proto_classic, cfg.aac_codec_stream.proto_hls, val);
}

void update_stream_protocol_widgets(void)
{
    if (fl_g == NULL) {
        return;
    }
    if (fl_g->check_stream_opus_classic != NULL) {
        fl_g->check_stream_opus_classic->value(cfg.opus_codec_stream.proto_classic ? 1 : 0);
        fl_g->check_stream_opus_hls->value(cfg.opus_codec_stream.proto_hls ? 1 : 0);
        fl_g->check_stream_opus_dash->value(cfg.opus_codec_stream.proto_dash ? 1 : 0);
    }
    if (fl_g->check_stream_vorbis_classic != NULL) {
        fl_g->check_stream_vorbis_classic->value(cfg.vorbis_codec_stream.proto_classic ? 1 : 0);
        if (fl_g->check_stream_vorbis_hls != NULL) {
            fl_g->check_stream_vorbis_hls->value(cfg.vorbis_codec_stream.proto_hls ? 1 : 0);
        }
        fl_g->check_stream_vorbis_dash->value(cfg.vorbis_codec_stream.proto_dash ? 1 : 0);
    }
    if (fl_g->check_stream_flac_classic != NULL) {
        fl_g->check_stream_flac_classic->value(cfg.flac_codec_stream.proto_classic ? 1 : 0);
        fl_g->check_stream_flac_hls->value(cfg.flac_codec_stream.proto_hls ? 1 : 0);
        fl_g->check_stream_flac_dash->value(cfg.flac_codec_stream.proto_dash ? 1 : 0);
    }
    if (fl_g->check_stream_mp3_classic != NULL) {
        fl_g->check_stream_mp3_classic->value(cfg.mp3_codec_stream.proto_classic ? 1 : 0);
        fl_g->check_stream_mp3_hls->value(cfg.mp3_codec_stream.proto_hls ? 1 : 0);
        fl_g->check_stream_mp3_dash->value(cfg.mp3_codec_stream.proto_dash ? 1 : 0);
    }
    if (fl_g->check_stream_wav_classic != NULL) {
        update_wav_streaming_gui();
    }
    if (fl_g->check_stream_aac_classic != NULL) {
        fl_g->check_stream_aac_classic->value(cfg.aac_codec_stream.proto_classic ? 1 : 0);
        fl_g->check_stream_aac_hls->value(cfg.aac_codec_stream.proto_hls ? 1 : 0);
        fl_g->check_stream_aac_dash->value(cfg.aac_codec_stream.proto_dash ? 1 : 0);
    }
    sync_stream_protocol_container_widgets();
}

static void stream_protocol_changed_info(void)
{
    print_protocol_changed_throttled();
}

static void apply_mp4_proto_toggle(Fl_Check_Button *widget, int *field,
                                   int proto_classic, int proto_hls, int proto_dash)
{
    int old_val = *field;
    int val = widget->value() ? 1 : 0;
    int is_classic = proto_classic, is_hls = proto_hls, is_dash = proto_dash;

    if (stream_ui_locked()) {
        widget->value(old_val);
        widget->redraw();
        return;
    }
    if (val == old_val) {
        return;
    }
    if (!is_classic && !is_hls && !is_dash) {
        widget->value(old_val);
        widget->redraw();
        print_info(_("At least one streaming protocol must stay enabled"), 1);
        return;
    }
    if (field == &cfg.opus_codec_stream.proto_classic || field == &cfg.opus_codec_stream.proto_hls ||
        field == &cfg.opus_codec_stream.proto_dash) {
        cfg.opus_codec_stream.proto_classic = is_classic;
        cfg.opus_codec_stream.proto_hls = is_hls;
        cfg.opus_codec_stream.proto_dash = is_dash;
    }
    else if (field == &cfg.flac_codec_stream.proto_classic || field == &cfg.flac_codec_stream.proto_hls ||
             field == &cfg.flac_codec_stream.proto_dash) {
        cfg.flac_codec_stream.proto_classic = is_classic;
        cfg.flac_codec_stream.proto_hls = is_hls;
        cfg.flac_codec_stream.proto_dash = is_dash;
    }
    else if (field == &cfg.mp3_codec_stream.proto_classic || field == &cfg.mp3_codec_stream.proto_hls ||
             field == &cfg.mp3_codec_stream.proto_dash) {
        cfg.mp3_codec_stream.proto_classic = is_classic;
        cfg.mp3_codec_stream.proto_hls = is_hls;
        cfg.mp3_codec_stream.proto_dash = is_dash;
    }
    else if (field == &cfg.wav_codec_stream.proto_classic || field == &cfg.wav_codec_stream.proto_hls ||
             field == &cfg.wav_codec_stream.proto_dash) {
        cfg.wav_codec_stream.proto_classic = is_classic;
        cfg.wav_codec_stream.proto_hls = is_hls;
        cfg.wav_codec_stream.proto_dash = is_dash;
    }
    else if (field == &cfg.vorbis_codec_stream.proto_classic || field == &cfg.vorbis_codec_stream.proto_hls ||
             field == &cfg.vorbis_codec_stream.proto_dash) {
        cfg.vorbis_codec_stream.proto_classic = is_classic;
        cfg.vorbis_codec_stream.proto_hls = is_hls;
        cfg.vorbis_codec_stream.proto_dash = is_dash;
    }
    update_stream_protocol_widgets();
    stream_protocol_changed_info();
}

void choice_stream_opus_container_cb(void)
{
    if (fl_g == NULL || fl_g->choice_stream_opus_container == NULL) return;
    if (stream_ui_locked() || cfg.opus_codec_stream.classic_container != 0) {
        /* While classic uses fMP4/WebM, Icecast serves HLS/DASH in that same
           container; the HLS/DASH choice is read-only then. */
        sync_stream_protocol_container_widgets();
        return;
    }
    cfg.opus_codec_stream.container = fl_g->choice_stream_opus_container->value() ? 1 : 0;
    sync_stream_container_from_cfg();
    update_stream_protocol_widgets();
    print_info(cfg.opus_codec_stream.container
               ? _("Opus HLS/DASH container: WebM")
               : _("Opus HLS/DASH container: fMP4"), 0);
}

void choice_stream_opus_classic_container_cb(void)
{
    if (fl_g == NULL || fl_g->choice_stream_opus_classic_container == NULL) return;
    if (stream_ui_locked()) {
        sync_stream_protocol_container_widgets();
        return;
    }
    int val = fl_g->choice_stream_opus_classic_container->value();
    if (val < 0 || val > 2) val = 0;
    int old_cc = cfg.opus_codec_stream.classic_container;
    int old_target = cfg.opus_codec_stream.container;
    if (val == old_cc) {
        sync_stream_protocol_container_widgets();
        return;
    }
    cfg.opus_codec_stream.classic_container = val;
    if (val == 1) cfg.opus_codec_stream.container = 0;        /* fMP4 classic -> fMP4 HLS/DASH */
    else if (val == 2) cfg.opus_codec_stream.container = 1;   /* WebM classic -> WebM HLS/DASH */
    sync_stream_container_from_cfg();
    if (opus_enc_reinit(&opus_stream) != 0) {
        cfg.opus_codec_stream.classic_container = old_cc;
        cfg.opus_codec_stream.container = old_target;
        sync_stream_container_from_cfg();
        opus_enc_reinit(&opus_stream);
        sync_stream_protocol_container_widgets();
        print_info(_("Warning:\nUnable to initialize the Opus encoder for the selected classic container"), 1);
        return;
    }
    update_stream_protocol_widgets();
    print_info(val == 1 ? _("Classic Opus streaming container: fMP4")
               : val == 2 ? _("Classic Opus streaming container: WebM")
               : _("Classic Opus streaming container: Ogg"), 0);
}

void check_stream_opus_classic_cb(void)
{
    int val = fl_g->check_stream_opus_classic->value() ? 1 : 0;
    apply_mp4_proto_toggle(fl_g->check_stream_opus_classic, &cfg.opus_codec_stream.proto_classic,
                           val, cfg.opus_codec_stream.proto_hls, cfg.opus_codec_stream.proto_dash);
}

void check_stream_opus_hls_cb(void)
{
    int val = fl_g->check_stream_opus_hls->value() ? 1 : 0;
    apply_mp4_proto_toggle(fl_g->check_stream_opus_hls, &cfg.opus_codec_stream.proto_hls,
                           cfg.opus_codec_stream.proto_classic, val, cfg.opus_codec_stream.proto_dash);
}

void check_stream_opus_dash_cb(void)
{
    int val = fl_g->check_stream_opus_dash->value() ? 1 : 0;
    apply_mp4_proto_toggle(fl_g->check_stream_opus_dash, &cfg.opus_codec_stream.proto_dash,
                           cfg.opus_codec_stream.proto_classic, cfg.opus_codec_stream.proto_hls, val);
}

void check_stream_flac_classic_cb(void)
{
    int val = fl_g->check_stream_flac_classic->value() ? 1 : 0;
    apply_mp4_proto_toggle(fl_g->check_stream_flac_classic, &cfg.flac_codec_stream.proto_classic,
                           val, cfg.flac_codec_stream.proto_hls, cfg.flac_codec_stream.proto_dash);
}

void check_stream_flac_hls_cb(void)
{
    int val = fl_g->check_stream_flac_hls->value() ? 1 : 0;
    apply_mp4_proto_toggle(fl_g->check_stream_flac_hls, &cfg.flac_codec_stream.proto_hls,
                           cfg.flac_codec_stream.proto_classic, val, cfg.flac_codec_stream.proto_dash);
}

void check_stream_flac_dash_cb(void)
{
    int val = fl_g->check_stream_flac_dash->value() ? 1 : 0;
    apply_mp4_proto_toggle(fl_g->check_stream_flac_dash, &cfg.flac_codec_stream.proto_dash,
                           cfg.flac_codec_stream.proto_classic, cfg.flac_codec_stream.proto_hls, val);
}

/* Vorbis: classic, WebM HLS and WebM DASH can all be enabled together.
   At least one protocol stays on.  When HLS/DASH is active the live container
   is WebM; classic then serves the progressive WebM stream. */
void check_stream_vorbis_classic_cb(void)
{
    int val = fl_g->check_stream_vorbis_classic->value() ? 1 : 0;
    apply_mp4_proto_toggle(fl_g->check_stream_vorbis_classic, &cfg.vorbis_codec_stream.proto_classic,
                           val, cfg.vorbis_codec_stream.proto_hls, cfg.vorbis_codec_stream.proto_dash);
}

void check_stream_vorbis_hls_cb(void)
{
    int val = fl_g->check_stream_vorbis_hls->value() ? 1 : 0;
    apply_mp4_proto_toggle(fl_g->check_stream_vorbis_hls, &cfg.vorbis_codec_stream.proto_hls,
                           cfg.vorbis_codec_stream.proto_classic, val, cfg.vorbis_codec_stream.proto_dash);
}

void check_stream_vorbis_dash_cb(void)
{
    int val = fl_g->check_stream_vorbis_dash->value() ? 1 : 0;
    apply_mp4_proto_toggle(fl_g->check_stream_vorbis_dash, &cfg.vorbis_codec_stream.proto_dash,
                           cfg.vorbis_codec_stream.proto_classic, cfg.vorbis_codec_stream.proto_hls, val);
}

void check_stream_vorbis_webm_cb(void)
{
    if (fl_g == NULL || fl_g->check_stream_vorbis_webm == NULL) return;
    if (stream_ui_locked()) {
        sync_stream_protocol_container_widgets();
        return;
    }
    int val = fl_g->check_stream_vorbis_webm->value() ? 1 : 0;
    int old = cfg.vorbis_codec_stream.classic_webm ? 1 : 0;
    if (val == old) {
        sync_stream_protocol_container_widgets();
        return;
    }
    cfg.vorbis_codec_stream.classic_webm = val;
    sync_stream_container_from_cfg();
    if (vorbis_enc_reinit(&vorbis_stream) != 0) {
        cfg.vorbis_codec_stream.classic_webm = old;
        sync_stream_container_from_cfg();
        vorbis_enc_reinit(&vorbis_stream);
        sync_stream_protocol_container_widgets();
        print_info(_("Warning:\nUnable to initialize the Vorbis encoder for the selected streaming container"), 1);
        return;
    }
    commit_vorbis_from_enc(&vorbis_stream, 0);
    sync_stream_protocol_container_widgets();
    print_info(val ? _("Classic Vorbis streaming uses the WebM container")
                   : _("Classic Vorbis streaming uses the Ogg container"), 0);
}

void check_stream_flac_fmp4_cb(void)
{
    if (fl_g == NULL || fl_g->check_stream_flac_fmp4 == NULL) return;
    if (stream_ui_locked()) {
        sync_stream_protocol_container_widgets();
        return;
    }
    int val = fl_g->check_stream_flac_fmp4->value() ? 1 : 0;
    int old = cfg.flac_codec_stream.classic_fmp4 ? 1 : 0;
    if (val == old) {
        sync_stream_protocol_container_widgets();
        return;
    }
    cfg.flac_codec_stream.classic_fmp4 = val;
    sync_stream_container_from_cfg();
    if (flac_enc_reinit(&flac_stream) != 0) {
        cfg.flac_codec_stream.classic_fmp4 = old;
        sync_stream_container_from_cfg();
        flac_enc_reinit(&flac_stream);
        sync_stream_protocol_container_widgets();
        print_info(_("Warning:\nUnable to initialize the FLAC encoder for the selected streaming container"), 1);
        return;
    }
    sync_stream_protocol_container_widgets();
    print_info(val ? _("Classic FLAC streaming uses the fragmented MP4/CMAF container")
                   : _("Classic FLAC streaming uses the Ogg FLAC container"), 0);
}

void check_stream_mp3_classic_cb(void)
{
    int val = fl_g->check_stream_mp3_classic->value() ? 1 : 0;
    apply_mp4_proto_toggle(fl_g->check_stream_mp3_classic, &cfg.mp3_codec_stream.proto_classic,
                           val, cfg.mp3_codec_stream.proto_hls, cfg.mp3_codec_stream.proto_dash);
}

void check_stream_mp3_hls_cb(void)
{
    int val = fl_g->check_stream_mp3_hls->value() ? 1 : 0;
    apply_mp4_proto_toggle(fl_g->check_stream_mp3_hls, &cfg.mp3_codec_stream.proto_hls,
                           cfg.mp3_codec_stream.proto_classic, val, cfg.mp3_codec_stream.proto_dash);
}

void check_stream_mp3_dash_cb(void)
{
    int val = fl_g->check_stream_mp3_dash->value() ? 1 : 0;
    apply_mp4_proto_toggle(fl_g->check_stream_mp3_dash, &cfg.mp3_codec_stream.proto_dash,
                           cfg.mp3_codec_stream.proto_classic, cfg.mp3_codec_stream.proto_hls, val);
}

void check_stream_mp3_classic_fmp4_cb(void)
{
    if (fl_g == NULL || fl_g->check_stream_mp3_classic_fmp4 == NULL) return;
    if (stream_ui_locked()) {
        sync_stream_protocol_container_widgets();
        return;
    }
    int val = fl_g->check_stream_mp3_classic_fmp4->value() ? 1 : 0;
    int old = cfg.mp3_codec_stream.classic_fmp4 ? 1 : 0;
    if (val == old) {
        sync_stream_protocol_container_widgets();
        return;
    }
    cfg.mp3_codec_stream.classic_fmp4 = val;
    if (val) cfg.mp3_codec_stream.hls_fmp4 = 1;  /* fMP4 classic -> fMP4 HLS/DASH */
    sync_stream_protocol_container_widgets();
    print_info(val ? _("Classic MP3 streaming uses the fragmented MP4/CMAF container")
                   : _("Classic MP3 streaming uses the raw MPEG audio stream"), 0);
}

void check_stream_mp3_hls_fmp4_cb(void)
{
    if (fl_g == NULL || fl_g->check_stream_mp3_hls_fmp4 == NULL) return;
    if (stream_ui_locked() || cfg.mp3_codec_stream.classic_fmp4) {
        /* An fMP4 classic ingest is always published as fMP4 for HLS/DASH;
           the HLS/DASH container switch is read-only then. */
        sync_stream_protocol_container_widgets();
        return;
    }
    int val = fl_g->check_stream_mp3_hls_fmp4->value() ? 1 : 0;
    int old = cfg.mp3_codec_stream.hls_fmp4 ? 1 : 0;
    if (val == old) {
        sync_stream_protocol_container_widgets();
        return;
    }
    cfg.mp3_codec_stream.hls_fmp4 = val;
    sync_stream_protocol_container_widgets();
    print_info(val ? _("MP3 HLS/DASH container: fMP4")
                   : _("MP3 HLS/DASH container: MPEG audio (ES)"), 0);
}

/* HLS/DASH for WAV streaming is experimental and only valid for PCM
   16/24/32 bit or float32 (ISO/IEC 23003-5 ipcm/fpcm). */
static int wav_stream_hls_dash_allowed(void)
{
    if (!cfg.gui.option03) return 0;
    if (cfg.wav_codec_stream.codec != 0) return 0;
    if (!cfg.wav_codec_stream.float32 && cfg.wav_codec_stream.bit_depth == 8) return 0;
    return 1;
}

void check_stream_wav_classic_cb(void)
{
    if (fl_g == NULL || fl_g->check_stream_wav_classic == NULL) return;
    int val = fl_g->check_stream_wav_classic->value() ? 1 : 0;
    int allow = wav_stream_hls_dash_allowed();
    apply_mp4_proto_toggle(fl_g->check_stream_wav_classic, &cfg.wav_codec_stream.proto_classic,
                           val, allow ? cfg.wav_codec_stream.proto_hls : 0,
                           allow ? cfg.wav_codec_stream.proto_dash : 0);
}

void check_stream_wav_hls_cb(void)
{
    if (fl_g == NULL || fl_g->check_stream_wav_hls == NULL) return;
    int val = fl_g->check_stream_wav_hls->value() ? 1 : 0;
    if (!wav_stream_hls_dash_allowed()) {
        fl_g->check_stream_wav_hls->value(0);
        fl_g->check_stream_wav_hls->redraw();
        cfg.wav_codec_stream.proto_hls = 0;
        update_stream_protocol_widgets();
        return;
    }
    apply_mp4_proto_toggle(fl_g->check_stream_wav_hls, &cfg.wav_codec_stream.proto_hls,
                           cfg.wav_codec_stream.proto_classic, val,
                           cfg.wav_codec_stream.proto_dash);
}

void check_stream_wav_dash_cb(void)
{
    if (fl_g == NULL || fl_g->check_stream_wav_dash == NULL) return;
    int val = fl_g->check_stream_wav_dash->value() ? 1 : 0;
    if (!wav_stream_hls_dash_allowed()) {
        fl_g->check_stream_wav_dash->value(0);
        fl_g->check_stream_wav_dash->redraw();
        cfg.wav_codec_stream.proto_dash = 0;
        update_stream_protocol_widgets();
        return;
    }
    apply_mp4_proto_toggle(fl_g->check_stream_wav_dash, &cfg.wav_codec_stream.proto_dash,
                           cfg.wav_codec_stream.proto_classic, cfg.wav_codec_stream.proto_hls,
                           val);
}

void choice_stream_wav_endianness_cb(void)
{
    if (fl_g == NULL || fl_g->choice_stream_wav_endianness == NULL) return;
    if (stream_ui_locked()) {
        fl_g->choice_stream_wav_endianness->value(cfg.wav_codec_stream.pcm_endianness ? 1 : 0);
        fl_g->choice_stream_wav_endianness->redraw();
        return;
    }
    cfg.wav_codec_stream.pcm_endianness = fl_g->choice_stream_wav_endianness->value() ? 1 : 0;
    update_wav_streaming_gui();
}

void radio_rec_flac_bit_depth_16_cb(void)
{
    flac_enc test_enc;

    test_enc = flac_rec;
    test_enc.bit_depth = 16;

    if (flac_enc_init(&test_enc) == 0) {
        cfg.flac_codec_rec.bit_depth = test_enc.bit_depth;
        flac_rec.bit_depth = test_enc.bit_depth;

        flac_enc_init(&flac_rec);
        flac_enc_close(&test_enc);
    }
    else {
        fl_g->radio_rec_flac_bit_depth_24->setonly();
        printf("radio_rec_flac_bit_depth_16_cb: Illegal value\n");
    }
}

void radio_rec_flac_bit_depth_24_cb(void)
{
    flac_enc test_enc;

    test_enc = flac_rec;
    test_enc.bit_depth = 24;

    if (flac_enc_init(&test_enc) == 0) {
        cfg.flac_codec_rec.bit_depth = test_enc.bit_depth;
        flac_rec.bit_depth = test_enc.bit_depth;

        flac_enc_init(&flac_rec);
        flac_enc_close(&test_enc);
    }
    else {
        fl_g->radio_rec_flac_bit_depth_16->setonly();
        printf("radio_rec_flac_bit_depth_24: Illegal value\n");
    }
}

static void wav_rec_bit_depth_changed(void)
{
    if (!rec_wav_fmp4_supported() && cfg.wav_codec_rec.container == 1) {
        cfg.wav_codec_rec.container = 0;
    }
    sync_container_widgets();
    if (!strcmp(cfg.rec.codec, "wav")) {
        test_file_extension();
    }
}

void radio_rec_wav_bit_depth_16_cb(void)
{
    cfg.wav_codec_rec.bit_depth = 16;
    cfg.wav_codec_rec.float32 = 0;
    wav_rec_bit_depth_changed();
}
void radio_rec_wav_bit_depth_24_cb(void)
{
    cfg.wav_codec_rec.bit_depth = 24;
    cfg.wav_codec_rec.float32 = 0;
    wav_rec_bit_depth_changed();
}
void radio_rec_wav_bit_depth_32_cb(void)
{
    cfg.wav_codec_rec.bit_depth = 32;
    cfg.wav_codec_rec.float32 = 0;
    wav_rec_bit_depth_changed();
}
void radio_rec_wav_bit_depth_u8_cb(void)
{
    cfg.wav_codec_rec.bit_depth = 8;
    cfg.wav_codec_rec.float32 = 0;
    wav_rec_bit_depth_changed();
}
void radio_rec_wav_bit_depth_f32_cb(void)
{
    cfg.wav_codec_rec.bit_depth = 32;
    cfg.wav_codec_rec.float32 = 1;
    wav_rec_bit_depth_changed();
}

void choice_rec_vorbis_ogg_ext_widget_cb(Fl_Widget *, void *)
{
    choice_rec_vorbis_ogg_ext_cb();
}

void container_radio_cb(Fl_Widget *o, void *v)
{
    if (o == NULL) return;
    if (recording) {
        sync_container_widgets();
        return;
    }
    int code = (int)(intptr_t)v;
    int idx = code / 10;
    int opt = code % 10;
    if (!((Fl_Round_Button *)o)->value()) {
        return;
    }
    if (idx == 5 && opt == 1 && !rec_wav_fmp4_supported()) {
        sync_container_widgets();
        return;
    }
    switch (idx) {
    case 0: cfg.mp3_codec_rec.container = opt; break;
    case 1: cfg.aac_codec_rec.container = opt; cfg.rec.mp4_container = (opt == 1) ? 1 : 0; break;
    case 2: cfg.opus_codec_rec.container = opt; break;
    case 3: cfg.vorbis_codec_rec.container = opt; break;
    case 4: cfg.flac_codec_rec.container = opt; break;
    case 5: cfg.wav_codec_rec.container = opt; break;
    default: break;
    }
    sync_container_widgets();
    sync_stream_container_from_cfg();
    test_file_extension();
    if (idx == 0) {
        lame_enc_reinit(&lame_rec);
    }
    else if (idx == 2) {
        opus_enc_reinit(&opus_rec);
    }
    else if (idx == 3) {
        vorbis_enc_reinit(&vorbis_rec);
    }
    else if (idx == 1 && !strcmp(cfg.rec.codec, "aac")) {
        try_reinit_aac_rec();
    }
}

void choice_rec_vorbis_ogg_ext_cb(void)
{
    if (fl_g == NULL || fl_g->choice_rec_vorbis_ogg_ext == NULL) {
        return;
    }
    if (recording) {
        fl_g->choice_rec_vorbis_ogg_ext->value(cfg.vorbis_codec_rec.ogg_ext ? 1 : 0);
        fl_g->choice_rec_vorbis_ogg_ext->redraw();
        return;
    }
    cfg.vorbis_codec_rec.ogg_ext = fl_g->choice_rec_vorbis_ogg_ext->value() ? 1 : 0;
    if (!strcmp(cfg.rec.codec, "ogg")) {
        test_file_extension();
    }
    print_info(cfg.vorbis_codec_rec.ogg_ext ? _("Ogg Vorbis recording extension: .oga")
                                            : _("Ogg Vorbis recording extension: .ogg"), 0);
}

void check_rec_wav_adpcm_cb(void)
{
    /* Legacy callback kept for ABI compatibility; the UI uses the payload
       codec choice below. */
}

void choice_rec_wav_codec_widget_cb(Fl_Widget *, void *)
{
    choice_rec_wav_codec_cb();
}

void choice_stream_wav_codec_widget_cb(Fl_Widget *, void *)
{
    choice_stream_wav_codec_cb();
}

void choice_rec_wav_codec_cb(void)
{
    if (fl_g == NULL || fl_g->choice_rec_wav_codec == NULL) {
        return;
    }
    if (recording) {
        sync_container_widgets();
        return;
    }
    int idx = fl_g->choice_rec_wav_codec->value();
    if (idx < 0) idx = 0;
    if (idx > 5) idx = 5;
    cfg.wav_codec_rec.codec = idx;
    cfg.wav_codec_rec.adpcm = (idx == WAV_CODEC_IMA_ADPCM) ? 1 : 0;
    sync_wav_bitdepth_widgets(1, idx == WAV_CODEC_PCM);
    sync_container_widgets();
    if (!strcmp(cfg.rec.codec, "wav")) {
        test_file_extension();
    }
}

void choice_stream_wav_codec_cb(void)
{
    if (fl_g == NULL || fl_g->choice_stream_wav_codec == NULL) {
        return;
    }
    static const int map[] = {0, 1, 3, 4, 5};
    int idx = fl_g->choice_stream_wav_codec->value();
    if (idx < 0) idx = 0;
    if (idx > 4) idx = 4;
    if (!cfg.wav_codec_stream.enable_extra_codecs) {
        idx = 0;
        fl_g->choice_stream_wav_codec->value(0);
    }
    cfg.wav_codec_stream.codec = map[idx];
    sync_wav_bitdepth_widgets(0, idx == 0);
    update_wav_streaming_gui();
}

void choice_midi_dev_cb(void)
{
    char info_buf[256];
    int dev_id = fl_g->choice_midi_dev->value() - 1;
    const char *dev_name = fl_g->choice_midi_dev->text();

    midi_close();
    if (dev_id > -1) {
        if (midi_open_device((char *)dev_name) != 0) {
            fl_alert(_("MIDI device could not be opened."));
            goto set_disabled_device;
        }
        if (midi_start_polling() == 0) {
            cfg.midi.dev_name = (char *)realloc(cfg.midi.dev_name, strlen(dev_name) + 1);
            strcpy(cfg.midi.dev_name, dev_name);
            snprintf(info_buf, sizeof(info_buf), _("MIDI device:\n%s\n"), cfg.midi.dev_name);
            print_info(info_buf, 1);
            return;
        }
        else {
            fl_alert(_("MIDI device could not be started."));
            goto set_disabled_device;
        }
    }
    else {
        print_info(_("MIDI support disabled\n"), 1);
        goto set_disabled_device;
    }

set_disabled_device:
    fl_g->choice_midi_dev->value(0);
    cfg.midi.dev_name = (char *)realloc(cfg.midi.dev_name, strlen("Disabled") + 1);
    strcpy(cfg.midi.dev_name, "Disabled");
}

void button_midi_rescan_devices_cb(void)
{
    // PortMidi needs a complete new initialization to detect device changes
    midi_close();
    midi_terminate();
    midi_init();

    // Populate MIDI device list and select the device from config file in case it was found
    populate_midi_dev_list();

    // Initialize the MIDI device in case it was found
    if (fl_g->choice_midi_dev->value() > 0) {
        choice_midi_dev_cb();
    }
}

void browser_midi_command_cb(void)
{
    int selected_line = fl_g->browser_midi_command->value() - 1;

    // Select last line when user clicks on any empty space in the command browser
    if (selected_line == -1) {
        selected_line = fl_g->browser_midi_command->size() - 1;
        fl_g->browser_midi_command->value(selected_line + 1);
    }

    fl_g->choice_midi_channel->value(cfg.midi.commands[selected_line].channel);
    fl_g->input_midi_msg_num->value(cfg.midi.commands[selected_line].msg_num);
    fl_g->choice_midi_cc_mode->value(cfg.midi.commands[selected_line].mode);
    fl_g->check_midi_soft_takeover->value(cfg.midi.commands[selected_line].soft_takeover);
    fl_g->check_midi_command_enable->value(cfg.midi.commands[selected_line].enabled);

    // Update accessibility of UI elements that depend on the CC mode
    fl_g->choice_midi_cc_mode->do_callback();
    fl_g->check_midi_command_enable->do_callback();

    if (get_midi_ctrl_type(selected_line) == MIDI_CTRL_TYPE_KNOB) {
        fl_g->choice_midi_cc_mode->activate();
        fl_g->check_midi_soft_takeover->activate();
    }
    else {
        fl_g->choice_midi_cc_mode->deactivate();
        fl_g->check_midi_soft_takeover->deactivate();
    }
}

void input_midi_msg_num_cb(void)
{
    int selected_line = fl_g->browser_midi_command->value() - 1;
    int msg_num = fl_g->input_midi_msg_num->value();

    if (msg_num < 0 || msg_num > 127) {
        fl_alert(_("The CC value must be between 0 and 127"));
        fl_g->input_midi_msg_num->value(cfg.midi.commands[selected_line].msg_num);
        return;
    }

    cfg.midi.commands[selected_line].msg_num = fl_g->input_midi_msg_num->value();
}

void choice_midi_channel_cb(void)
{
    int selected_line = fl_g->browser_midi_command->value() - 1;
    cfg.midi.commands[selected_line].channel = fl_g->choice_midi_channel->value();
}

void button_midi_learn_cb(void)
{
    int pushed_down = fl_g->button_midi_learn->value();

    if (pushed_down == 0) {
        fl_g->button_midi_learn->label(_("Learn"));
        midi_set_learning(0);
    }
    else {
        fl_g->button_midi_learn->label(_("Waiting..."));
        midi_set_learning(1);
    }
}

void choice_midi_cc_mode_cb(void)
{
    int selected_line = fl_g->browser_midi_command->value() - 1;
    cfg.midi.commands[selected_line].mode = fl_g->choice_midi_cc_mode->value();

    if (fl_g->choice_midi_cc_mode->value() == MIDI_MODE_ABSOLUTE) {
        fl_g->check_midi_soft_takeover->activate();
    }
    else { // MIDI_MODE_RELATIVE_*
        fl_g->check_midi_soft_takeover->deactivate();
    }
}

void check_midi_soft_takeover_cb(void)
{
    int selected_line = fl_g->browser_midi_command->value() - 1;
    cfg.midi.commands[selected_line].soft_takeover = fl_g->check_midi_soft_takeover->value();
}

void check_midi_command_enable_cb(void)
{
    int enabled = fl_g->check_midi_command_enable->value();
    int selected_line = fl_g->browser_midi_command->value() - 1;

    cfg.midi.commands[selected_line].enabled = enabled;

    if (enabled == 1) {
        fl_g->group_midi_command_settings->activate();
    }
    else {
        fl_g->group_midi_command_settings->deactivate();
    }
}


/* Change hovered choice boxes with the mouse wheel.  Covers Fl_Choice and
   Fl_Input_Choice (including their inner input / menu button). */
int choice_mousewheel_handler(int event)
{
    if (event != FL_MOUSEWHEEL) {
        return 0;
    }
    int dy = Fl::event_dy();
    if (dy == 0) {
        return 0;
    }
    /* Scroll up = smaller entry, scroll down = larger entry. */
    int step = (dy < 0) ? -1 : 1;
    Fl_Widget *w = Fl::belowmouse();
    while (w != NULL) {
        if (w->active()) {
            if (Fl_Input_Choice *ic = dynamic_cast<Fl_Input_Choice *>(w)) {
                Fl_Menu_Button *mb = ic->menubutton();
                if (mb != NULL) {
                    int n = mb->size();
                    if (n > 0) {
                        int cur = mb->value();
                        const Fl_Menu_Item *mi = mb->menu();
                        const char *txt = ic->value();
                        if (mi != NULL && txt != NULL) {
                            for (int i = 0; i < n; i++) {
                                if (!mi[i].label()) break;
                                if (strcmp(mi[i].label(), txt) == 0) { cur = i; break; }
                            }
                        }
                        if (cur < 0) cur = 0;
                        int nxt = cur + step;
                        if (nxt < 0) nxt = 0;
                        if (nxt >= n) nxt = n - 1;
                        if (nxt != cur) {
                            ic->value(nxt);
                            ic->do_callback();
                            ic->redraw();
                        }
                        return 1;
                    }
                }
            }
            else if (Fl_Choice *ch = dynamic_cast<Fl_Choice *>(w)) {
                int n = ch->size();
                if (n > 0) {
                    int cur = ch->value();
                    if (cur < 0) cur = 0;
                    int nxt = cur + step;
                    if (nxt < 0) nxt = 0;
                    if (nxt >= n) nxt = n - 1;
                    if (nxt != cur) {
                        ch->value(nxt);
                        ch->do_callback();
                        ch->redraw();
                    }
                    return 1;
                }
            }
        }
        w = w->parent();
    }
    return 0;
}
