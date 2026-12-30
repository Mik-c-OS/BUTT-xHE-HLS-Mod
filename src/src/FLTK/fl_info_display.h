#ifndef FL_INFO_DISPLAY_H
#define FL_INFO_DISPLAY_H

#include <stdio.h>
#include <string.h>
#include <FL/Fl.H>
#include <FL/Fl_Text_Display.H>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

/*
 * Log window with clickable path lines. Every line printed via
 * print_info_path()/print_recording_path() - "Recording to: <path>",
 * "Config file: <path>", "Log file: <path>", "Recording folder: <path>" -
 * carries the path as a blue underlined link. A click opens the file
 * manager at the folder that contains the target - never the file itself.
 */
class Fl_Info_Text_Display : public Fl_Text_Display {
public:
    Fl_Info_Text_Display(int X, int Y, int W, int H, const char *l = 0)
        : Fl_Text_Display(X, Y, W, H, l) {}

    int handle(int event) override {
        if (event == FL_PUSH && Fl::event_button() == 1 && buffer() != NULL) {
            int pos = xy_to_position(Fl::event_x(), Fl::event_y());
            if (pos >= 0) {
                int line_start = buffer()->line_start(pos);
                int line_end = buffer()->line_end(pos);
                char *line = buffer()->text_range(line_start, line_end);
                if (line != NULL) {
                    const char *path = extract_path(line);
                    if (path != NULL) {
                        open_target_folder(path);
                    }
                    free(line);
                }
            }
        }
        return Fl_Text_Display::handle(event);
    }

private:
    /* Returns the path part of a clickable line, or NULL for other lines. */
    static const char *extract_path(const char *line) {
        static const char *labels[] = {
            "Recording to: ",
            "Config file: ",
            "Log file: ",
            "Recording folder: ",
        };
        for (size_t i = 0; i < sizeof(labels) / sizeof(labels[0]); i++) {
            if (strncmp(line, labels[i], strlen(labels[i])) == 0) {
                return line + strlen(labels[i]);
            }
        }
        return NULL;
    }

    /* Opens the file manager at the folder of [target]:
       - a file path opens its containing folder,
       - a folder path (no separator after the last one / trailing
         separators stripped) opens itself. The file itself is never opened. */
    static void open_target_folder(const char *target) {
        if (target == NULL || target[0] == '\0') {
            return;
        }
        char seg[2048];
        snprintf(seg, sizeof(seg), "%s", target);
        size_t n = strlen(seg);
        while (n > 0 && (seg[n - 1] == '\\' || seg[n - 1] == '/')) {
            seg[--n] = '\0';
        }
        if (n == 0) {
            return;
        }
        char *cut = strrchr(seg, '\\');
        if (cut == NULL) {
            cut = strrchr(seg, '/');
        }
        if (cut != NULL && cut != seg) {
            *cut = '\0';
        }
#ifdef _WIN32
        ShellExecuteA(NULL, "open", seg, NULL, NULL, SW_SHOWNORMAL);
#endif
    }
};

#endif
