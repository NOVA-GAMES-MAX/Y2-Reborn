/* Tools for Y2Linux: stopwatch, alarm and calendar in one small program.
 * SPDX-License-Identifier: MIT
 *
 * Short Back goes to the menu; hold Back leaves the app (the player owns
 * that). The alarm rings while Tools is open; it cannot wake the player
 * by itself while the app is closed. */
#include "y2program.h"
#include "y2ui.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { C_BG = 0x0a0d12, C_PANEL = 0x171e29, C_PANEL2 = 0x232a31, C_TEXT = 0xf2f5f9,
       C_DIM = 0x8b98a9, C_TEAL = 0x2dd4bf, C_VIOLET = 0x818cf8, C_ON = 0x04211c,
       C_RED = 0xff5f57 };

enum { PAGE_MENU, PAGE_STOPWATCH, PAGE_ALARM, PAGE_CALENDAR };

/* The app's own font (assets/font.ttf, OFL), with the built-in font as fallback. */
static y2_font *font_text, *font_bold;
static char *font_data, *font_bold_data;

static void load_fonts(void) {
    size_t size = 0;
    font_data = y2_asset("font.ttf", &size);
    if (font_data) font_text = y2_font_open(font_data, size, 21);
    size = 0;
    font_bold_data = y2_asset("font-bold.ttf", &size);
    if (font_bold_data) font_bold = y2_font_open(font_bold_data, size, 24);
    if (!font_bold) font_bold = font_text;
}

static void free_fonts(void) {
    if (font_text) y2_font_close(font_text);
    if (font_bold && font_bold != font_text) y2_font_close(font_bold);
    free(font_data);
    free(font_bold_data);
}

static int measure(const char *text, bool bold) {
    if (bold && font_bold) return y2_font_width(font_bold, text);
    if (font_text) return y2_font_width(font_text, text);
    return y2_text_width(text, bold ? Y2_LARGE : Y2_NORMAL);
}

static int draw_text(y2_program *p, int x, int y, const char *text, uint32_t colour, bool bold) {
    if (bold && font_bold) return y2_font_text(p, font_bold, x, y, text, colour);
    if (font_text) return y2_font_text(p, font_text, x, y, text, colour);
    return y2_text(p, x, y, text, colour);
}

/* A rectangle with rounded corners, one solid colour. */
static void round_rect(y2_program *p, int x, int y, int w, int h, int r, uint32_t colour) {
    if (w <= 0 || h <= 0) return;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    for (int dy = 0; dy < h; dy++) {
        int edge = dy < h - 1 - dy ? dy : h - 1 - dy;
        int inset = 0;
        if (edge < r) {
            int d = r - edge;
            inset = r - (int)sqrt((double)(r * r - d * d));
        }
        y2_fill(p, x + inset, y + dy, w - 2 * inset, 1, colour);
    }
}

static void screen_bg(y2_program *p, const char *title) {
    y2_fill(p, 0, 0, y2_width(p), y2_height(p), C_BG);
    round_rect(p, 0, 0, y2_width(p), 58, 0, C_PANEL);
    draw_text(p, 24, 16, title, C_TEXT, true);
    y2_fill(p, 24, 54, y2_width(p) - 48, 2, C_TEAL);
}

static void footer(y2_program *p, const char *hint) {
    y2_text_sized(p, 24, y2_height(p) - 26, hint, C_DIM, Y2_SMALL);
}

static bool went_back_event(y2_event e) {
    return e.kind == Y2_MENU || (e.kind == Y2_RELEASED && e.button == Y2_BACK);
}

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ---------- stopwatch ---------- */
static bool sw_running;
static long long sw_start, sw_elapsed;
static long long sw_laps[8];
static int sw_lap_count;

static long long sw_current(void) {
    return sw_elapsed + (sw_running ? now_ms() - sw_start : 0);
}

static void sw_format(char *buf, size_t size, long long ms) {
    long long tenths = ms / 100;
    int t = (int)(tenths % 10);
    long long s = tenths / 10;
    if (s >= 3600)
        snprintf(buf, size, "%lld:%02lld:%02lld.%d", s / 3600, (s / 60) % 60, s % 60, t);
    else
        snprintf(buf, size, "%02lld:%02lld.%d", s / 60, s % 60, t);
}

static void draw_stopwatch(y2_program *p) {
    char buf[32];
    screen_bg(p, "Stopwatch");
    sw_format(buf, sizeof(buf), sw_current());
    draw_text(p, 24, 96, buf, C_TEAL, true);
    draw_text(p, 24, 150, sw_running ? "running" : "paused", C_DIM, false);
    int y = 200;
    for (int i = sw_lap_count - 1; i >= 0 && y < y2_height(p) - 80; i--) {
        char lap[64];
        sw_format(buf, sizeof(buf), sw_laps[i]);
        snprintf(lap, sizeof(lap), "Lap %d   %s", i + 1, buf);
        round_rect(p, 16, y - 6, y2_width(p) - 32, 40, 12, C_PANEL);
        draw_text(p, 24, y + 2, lap, C_TEXT, false);
        y += 46;
    }
    footer(p, "Select start/stop   Next lap   Prev reset   Back menu");
    y2_present(p);
}

/* ---------- alarm ---------- */
static int al_hour, al_min, al_field; /* field: 0 = hour, 1 = minute */
static bool al_enabled, al_ringing;
static int al_fired_key = -1;

static int today_key(const struct tm *now) { return (now->tm_year + 1900) * 1000 + now->tm_yday; }

static bool alarm_tick(y2_program *p) {
    if (!al_enabled || al_ringing) return false;
    time_t t = time(NULL);
    struct tm *now = localtime(&t);
    if (now->tm_hour == al_hour && now->tm_min == al_min && al_fired_key != today_key(now)) {
        al_ringing = true;
        al_fired_key = today_key(now);
        y2_vibrate(p, 400);
        y2_keep_awake(p, true);
        return true;
    }
    return false;
}

static void draw_alarm(y2_program *p, int flash) {
    char buf[64];
    if (al_ringing) {
        y2_fill(p, 0, 0, y2_width(p), y2_height(p), flash ? C_RED : C_BG);
        draw_text(p, 24, 96, "ALARM!", flash ? C_BG : C_RED, true);
        snprintf(buf, sizeof(buf), "%02d:%02d", al_hour, al_min);
        draw_text(p, 24, 150, buf, flash ? C_BG : C_TEXT, true);
        footer(p, "Select to stop   Back menu");
        y2_present(p);
        return;
    }
    screen_bg(p, "Alarm");
    snprintf(buf, sizeof(buf), "%02d:%02d", al_hour, al_min);
    draw_text(p, 24, 96, buf, C_TEAL, true);
    int ux = al_field == 0 ? 24 : 24 + measure("00", true) + 14;
    round_rect(p, ux, 96 + 32, measure(al_field == 0 ? "00" : "00", true), 4, 2, C_TEAL);
    draw_text(p, 24, 170, al_enabled ? "on (rings while Tools is open)" : "off", al_enabled ? C_TEAL : C_DIM, false);
    footer(p, "Wheel H/M   Next/Prev field   Select on/off   Back menu");
    y2_present(p);
}

/* ---------- calendar ---------- */
static const char *MONTHS[12] = {"January", "February", "March", "April", "May", "June",
                                 "July", "August", "September", "October", "November", "December"};

static int month_delta;

static bool leap(int y) { return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0); }

static int days_in_month(int y, int m) {
    static const int days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return days[m] + (m == 1 && leap(y));
}

static long long days_from_civil(long long y, int m, int d) {
    y -= m <= 2;
    long long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long long)doe - 719468;
}

static void view_month(int *year, int *month) {
    time_t t = time(NULL);
    struct tm *now = localtime(&t);
    long long total = (long long)(now->tm_year + 1900) * 12 + now->tm_mon + month_delta;
    *year = (int)(total / 12);
    *month = (int)(total % 12);
    if (*month < 0) { *month += 12; (*year)--; }
}

static void draw_calendar(y2_program *p) {
    int year, month;
    view_month(&year, &month);
    time_t t = time(NULL);
    struct tm *now = localtime(&t);
    screen_bg(p, "Calendar");
    char title[40];
    snprintf(title, sizeof(title), "%s %d", MONTHS[month], year);
    draw_text(p, 24, 72, title, C_TEAL, true);
    int left = 24, top = 126;
    int cw = (y2_width(p) - left * 2) / 7;
    int rh = 36;
    static const char *wd[7] = {"Mo", "Tu", "We", "Th", "Fr", "Sa", "Su"};
    for (int i = 0; i < 7; i++) draw_text(p, left + i * cw + 6, top, wd[i], C_DIM, false);
    long long first = days_from_civil(year, month + 1, 1);
    int weekday = (int)(((first % 7) + 7 + 4) % 7);
    int col0 = (weekday + 6) % 7;
    int dim = days_in_month(year, month);
    bool is_current = year == now->tm_year + 1900 && month == now->tm_mon;
    for (int d = 1; d <= dim; d++) {
        int pos = col0 + d - 1;
        int x = left + (pos % 7) * cw, y = top + rh + (pos / 7) * rh;
        if (is_current && d == now->tm_mday) round_rect(p, x + 2, y - 3, cw - 4, rh - 2, 10, C_TEAL);
        char num[12];
        snprintf(num, sizeof(num), "%d", d);
        draw_text(p, x + 8, y + 2, num, is_current && d == now->tm_mday ? C_ON : C_DIM, false);
    }
    footer(p, "Wheel month   Back menu");
    y2_present(p);
}

/* ---------- menu ---------- */

static void draw_menu(y2_program *p, int chosen) {
    static const char *items[3] = {"Stopwatch", "Alarm", "Calendar"};
    screen_bg(p, "Tools");
    int row_h = 52;
    for (int i = 0; i < 3; i++) {
        int y = 84 + i * row_h;
        if (i == chosen) round_rect(p, 12, y, y2_width(p) - 24, row_h - 4, 16, C_TEAL);
        else round_rect(p, 12, y, y2_width(p) - 24, row_h - 4, 16, C_PANEL);
        draw_text(p, 28, y + 13, items[i], i == chosen ? C_ON : C_TEXT, false);
    }
    footer(p, "Wheel to choose   Select to open   Hold Back leaves");
    y2_present(p);
}

static void draw_page(y2_program *p, int page, int chosen, int flash) {
    if (page == PAGE_MENU) draw_menu(p, chosen);
    else if (page == PAGE_STOPWATCH) draw_stopwatch(p);
    else if (page == PAGE_ALARM) draw_alarm(p, flash);
    else draw_calendar(p);
}

int main(void) {
    y2_program *p = y2_open();
    if (!p) { perror("y2_open"); return 1; }
    y2_style.background = C_BG;
    y2_style.text = C_TEXT;
    y2_style.dim = C_DIM;
    y2_style.accent = C_TEAL;
    y2_style.on_accent = C_ON;
    load_fonts();

    int page = PAGE_MENU, chosen = 0, flash = 0;
    time_t t = time(NULL);
    struct tm *now0 = localtime(&t);
    al_hour = (now0->tm_hour + 1) % 24;
    al_min = 0;
    alarm_tick(p);
    draw_page(p, page, chosen, flash);
    for (;;) {
        bool ticking = (page == PAGE_STOPWATCH && sw_running) || al_enabled || al_ringing;
        y2_event e = y2_wait(p, ticking ? 100 : -1);
        if (e.kind == Y2_END) break;
        bool rang = alarm_tick(p);
        if (rang && page != PAGE_ALARM) page = PAGE_ALARM;
        if (e.kind == Y2_NOTHING) {
            flash ^= 1;
            if (page == PAGE_STOPWATCH) draw_stopwatch(p);
            else if (page == PAGE_ALARM) draw_alarm(p, flash);
            continue;
        }
        if (went_back_event(e)) {
            if (al_ringing) {
                al_ringing = false;
                y2_keep_awake(p, false);
            }
            if (page != PAGE_MENU) page = PAGE_MENU;
            draw_page(p, page, chosen, flash);
            continue;
        }
        if (e.kind == Y2_REDRAW) { draw_page(p, page, chosen, flash); continue; }
        if (e.kind != Y2_PRESSED) continue;
        if (page == PAGE_MENU) {
            if (e.button == Y2_WHEEL_ON && chosen < 2) chosen++;
            if (e.button == Y2_WHEEL_BACK && chosen > 0) chosen--;
            if (e.button == Y2_SELECT) page = chosen + 1;
            draw_page(p, page, chosen, flash);
        } else if (page == PAGE_STOPWATCH) {
            if (e.button == Y2_SELECT) {
                if (sw_running) { sw_elapsed += now_ms() - sw_start; sw_running = false; }
                else { sw_start = now_ms(); sw_running = true; }
            } else if (e.button == Y2_NEXT && sw_running && sw_lap_count < 8) {
                sw_laps[sw_lap_count++] = sw_current();
            } else if (e.button == Y2_PREVIOUS) {
                sw_running = false; sw_elapsed = 0; sw_lap_count = 0;
            }
            draw_stopwatch(p);
        } else if (page == PAGE_ALARM) {
            if (al_ringing) {
                if (e.button == Y2_SELECT) { al_ringing = false; y2_keep_awake(p, false); }
            } else if (e.button == Y2_SELECT) {
                al_enabled = !al_enabled;
                y2_keep_awake(p, al_enabled);
                alarm_tick(p);
            } else if (e.button == Y2_NEXT) {
                al_field = 1;
            } else if (e.button == Y2_PREVIOUS) {
                al_field = 0;
            } else if (e.button == Y2_WHEEL_ON || e.button == Y2_WHEEL_BACK) {
                int delta = e.button == Y2_WHEEL_ON ? 1 : -1;
                if (al_field == 0) al_hour = (al_hour + delta + 24) % 24;
                else al_min = (al_min + delta + 60) % 60;
            }
            draw_alarm(p, flash);
        } else {
            if (e.button == Y2_WHEEL_ON || e.button == Y2_NEXT) month_delta++;
            if (e.button == Y2_WHEEL_BACK || e.button == Y2_PREVIOUS) month_delta--;
            draw_calendar(p);
        }
    }
    y2_keep_awake(p, false);
    free_fonts();
    y2_close(p);
    return 0;
}
