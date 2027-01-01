/* Tools for Y2Linux: stopwatch, alarm and calendar in one small program.
 * SPDX-License-Identifier: MIT
 *
 * Short Back goes to the menu; hold Back leaves the app (the player owns
 * that). The alarm rings while Tools is open; it cannot wake the player
 * by itself while the app is closed. */
#include "y2program.h"
#include "y2ui.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32) /* for host syntax checks; the player is Linux (glibc declares these) */
int setenv(const char *name, const char *value, int overwrite);
int unsetenv(const char *name);
void tzset(void);
#endif

enum { C_BG = 0x0a0d12, C_PANEL = 0x171e29, C_PANEL2 = 0x232a31, C_TEXT = 0xf2f5f9,
       C_DIM = 0x8b98a9, C_TEAL = 0x2dd4bf, C_VIOLET = 0x818cf8, C_ON = 0x04211c,
       C_RED = 0xff5f57 };

enum { PAGE_MENU, PAGE_STOPWATCH, PAGE_ALARM, PAGE_CALENDAR, PAGE_WORLD };

/* The first `max` letters of `text` into `out`, never half a letter. */
static void first_letters(const char *text, char *out, size_t out_size, int max) {
    int shown = 0;
    size_t bytes = 0;
    for (const unsigned char *s = (const unsigned char *)text; *s && shown < max; s++) {
        if ((*s & 0xc0) != 0x80) shown++;
        if (bytes + 1 >= out_size) break;
        out[bytes++] = (char)*s;
    }
    out[bytes] = 0;
    while (bytes > 0) { /* drop a letter split by the cut */
        size_t lead = bytes - 1;
        while (lead > 0 && ((unsigned char)out[lead] & 0xc0) == 0x80) lead--;
        unsigned char first = (unsigned char)out[lead];
        size_t want = first >= 0xf0 ? 4 : first >= 0xe0 ? 3 : first >= 0xc0 ? 2 : 1;
        if (lead + want <= bytes) break;
        bytes = lead;
        out[bytes] = 0;
    }
}

static char *copy_text(const char *text, size_t size) {
    char *copy = malloc(size + 1);
    if (!copy) return NULL;
    memcpy(copy, text, size);
    copy[size] = 0;
    return copy;
}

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

/* ---------- alarms (saved on the player) ---------- */

#define MAX_ALARMS 8

typedef struct { int hour, min, enabled, repeat, fired; } alarm_t; /* repeat: Mon..Sun bitmask, 0 = once */

static alarm_t alarms[MAX_ALARMS];
static int alarm_count;
static int ringing_idx = -1;
static int al_cursor;
static bool al_editing;
static int al_index;          /* alarm being edited; == alarm_count when new */
static alarm_t editing;
static int al_field;          /* 0 = hour, 1 = minute, 2 = repeat */

static const char *const REPEAT_NAMES[] = {"Once", "Daily", "Weekdays", "Weekends"};
static const int REPEAT_MASKS[] = {0, 127, 31, 96};

static const char *repeat_name(int mask) {
    for (size_t i = 0; i < sizeof(REPEAT_MASKS) / sizeof(*REPEAT_MASKS); i++)
        if (REPEAT_MASKS[i] == mask) return REPEAT_NAMES[i];
    return "Custom";
}

static int repeat_preset(int mask) {
    for (size_t i = 0; i < sizeof(REPEAT_MASKS) / sizeof(*REPEAT_MASKS); i++)
        if (REPEAT_MASKS[i] == mask) return (int)i;
    return 1;
}

static int today_key_of(const struct tm *now) { return (now->tm_year + 1900) * 1000 + now->tm_yday; }

static bool any_alarm_enabled(void) {
    for (int i = 0; i < alarm_count; i++) if (alarms[i].enabled) return true;
    return false;
}

static void save_alarms(y2_program *p) {
    char text[512] = "";
    int used = 0;
    for (int i = 0; i < alarm_count; i++)
        used += snprintf(text + used, sizeof(text) - (size_t)used, "%02d %02d %d %d\n",
                         alarms[i].hour, alarms[i].min, alarms[i].enabled, alarms[i].repeat);
    y2_save(p, "alarms.txt", text, (size_t)used);
}

static void load_alarms(y2_program *p) {
    char *text = y2_load(p, "alarms.txt", NULL);
    if (!text) return;
    for (char *line = text; *line && alarm_count < MAX_ALARMS;) {
        char *end = strchr(line, '\n');
        if (end) *end = 0;
        int h, m, e, r;
        if (sscanf(line, "%d %d %d %d", &h, &m, &e, &r) == 4 &&
            h >= 0 && h < 24 && m >= 0 && m < 60 && r >= 0 && r < 128)
            alarms[alarm_count++] = (alarm_t){h, m, e != 0, r, -1};
        if (!end) break;
        line = end + 1;
    }
    free(text);
}

static void stop_alarm(y2_program *p) {
    if (ringing_idx < 0) return;
    if (alarms[ringing_idx].repeat == 0) { /* once: switch it off for good */
        alarms[ringing_idx].enabled = 0;
        save_alarms(p);
    }
    ringing_idx = -1;
    y2_keep_awake(p, any_alarm_enabled());
}

static bool alarm_tick(y2_program *p) {
    if (ringing_idx >= 0) return false;
    time_t t = time(NULL);
    struct tm *now = localtime(&t);
    int weekday = (now->tm_wday + 6) % 7; /* Monday = 0 */
    for (int i = 0; i < alarm_count; i++) {
        alarm_t *a = &alarms[i];
        if (!a->enabled || a->hour != now->tm_hour || a->min != now->tm_min) continue;
        if (a->repeat && !(a->repeat & (1 << weekday))) continue;
        if (a->fired == today_key_of(now)) continue;
        a->fired = today_key_of(now);
        ringing_idx = i;
        y2_vibrate(p, 400);
        y2_keep_awake(p, true);
        return true;
    }
    return false;
}

static void draw_alarm_ringing(y2_program *p, int flash) {
    char buf[64];
    y2_fill(p, 0, 0, y2_width(p), y2_height(p), flash ? C_RED : C_BG);
    draw_text(p, 24, 96, "ALARM!", flash ? C_BG : C_RED, true);
    snprintf(buf, sizeof(buf), "%02d:%02d", alarms[ringing_idx].hour, alarms[ringing_idx].min);
    draw_text(p, 24, 150, buf, flash ? C_BG : C_TEXT, true);
    footer(p, "Select to stop   Back menu");
    y2_present(p);
}

static void draw_alarm_list(y2_program *p, int flash) {
    if (ringing_idx >= 0) { draw_alarm_ringing(p, flash); return; }
    screen_bg(p, "Alarms");
    int y = 84;
    if (!alarm_count) draw_text(p, 24, y + 8, "No alarms yet.", C_DIM, false);
    for (int i = 0; i < alarm_count; i++) {
        char left[40], right[40];
        snprintf(left, sizeof(left), "%02d:%02d", alarms[i].hour, alarms[i].min);
        snprintf(right, sizeof(right), "%s%s", repeat_name(alarms[i].repeat), alarms[i].enabled ? "" : "  off");
        if (i == al_cursor) round_rect(p, 12, y, y2_width(p) - 24, 44, 14, C_TEAL);
        else round_rect(p, 12, y, y2_width(p) - 24, 44, 14, C_PANEL);
        draw_text(p, 28, y + 11, left, i == al_cursor ? C_ON : C_TEXT, true);
        draw_text(p, y2_width(p) - 28 - measure(right, false), y + 11, right, i == al_cursor ? C_ON : C_DIM, false);
        y += 52;
    }
    if (alarm_count < MAX_ALARMS) {
        bool on = al_cursor == alarm_count;
        if (on) round_rect(p, 12, y, y2_width(p) - 24, 44, 14, C_TEAL);
        else round_rect(p, 12, y, y2_width(p) - 24, 44, 14, C_PANEL);
        draw_text(p, 28, y + 11, "Add alarm", on ? C_ON : C_TEXT, false);
    }
    footer(p, "Select edit   Prev delete   Back menu");
    y2_present(p);
}

static void draw_alarm_edit(y2_program *p) {
    char buf[64];
    screen_bg(p, al_index < alarm_count ? "Edit alarm" : "New alarm");
    snprintf(buf, sizeof(buf), "%02d:%02d", editing.hour, editing.min);
    draw_text(p, 24, 96, buf, C_TEAL, true);
    int ux = al_field == 0 ? 24 : al_field == 1 ? 24 + measure("00", true) + 14 : 24;
    int uw = al_field == 2 ? measure(buf, true) : measure("00", true);
    round_rect(p, ux, 132, uw, 4, 2, C_TEAL);
    char rep[64];
    snprintf(rep, sizeof(rep), "Repeat: %s", REPEAT_NAMES[repeat_preset(editing.repeat)]);
    draw_text(p, 24, 176, rep, al_field == 2 ? C_TEAL : C_TEXT, al_field == 2);
    draw_text(p, 24, 220, editing.enabled ? "on" : "off", editing.enabled ? C_TEAL : C_DIM, false);
    footer(p, "Wheel H/M/repeat   Next/Prev field   Select on/off   Play save   Back cancel");
    y2_present(p);
}

static void draw_alarm(y2_program *p, int flash) {
    if (ringing_idx >= 0) draw_alarm_ringing(p, flash);
    else if (al_editing) draw_alarm_edit(p);
    else draw_alarm_list(p, flash);
}

/* ---------- calendar (with .ics events) ---------- */
static const char *MONTHS[12] = {"January", "February", "March", "April", "May", "June",
                                 "July", "August", "September", "October", "November", "December"};
static const char *WEEKDAYS[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};

static int sel_y, sel_m, sel_d; /* the day the owner is looking at; month 0..11 */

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

static int weekday_sun0(int y, int m, int d) { /* m: 0..11; 0 = Sunday */
    long long days = days_from_civil(y, m + 1, d);
    int w = (int)(days % 7);
    if (w < 0) w += 7;
    return (w + 4) % 7;
}

static void clamp_sel_day(void) {
    int dim = days_in_month(sel_y, sel_m);
    if (sel_d < 1) sel_d = 1;
    if (sel_d > dim) sel_d = dim;
}

static void shift_month(int delta) {
    long long total = (long long)sel_y * 12 + sel_m + delta;
    sel_y = (int)(total / 12);
    sel_m = (int)(total % 12);
    if (sel_m < 0) { sel_m += 12; sel_y--; }
    clamp_sel_day();
}

static void move_day(int delta) {
    sel_d += delta;
    if (sel_d > days_in_month(sel_y, sel_m)) { sel_d = 1; shift_month(1); }
    if (sel_d < 1) { shift_month(-1); sel_d = days_in_month(sel_y, sel_m); }
}

/* Events from an .ics file, cached in the app's own files so they stay
 * available (and the file's place is remembered) between launches. */
typedef struct { int y, m, d; char *summary; } cal_event;

static cal_event *cal_events;
static int cal_count;

static void clear_events(void) {
    for (int i = 0; i < cal_count; i++) free(cal_events[i].summary);
    free(cal_events);
    cal_events = NULL;
    cal_count = 0;
}

static void add_event(int y, int m, int d, const char *summary) {
    if (y < 1900 || m < 0 || m > 11 || d < 1 || d > days_in_month(y, m)) return;
    cal_event *grown = realloc(cal_events, (size_t)(cal_count + 1) * sizeof(*cal_events));
    if (!grown) return;
    cal_events = grown;
    char *copy = copy_text(summary, strlen(summary));
    if (!copy) return;
    cal_events[cal_count++] = (cal_event){y, m, d, copy};
}

static bool has_event(int y, int m, int d) {
    for (int i = 0; i < cal_count; i++)
        if (cal_events[i].y == y && cal_events[i].m == m && cal_events[i].d == d) return true;
    return false;
}

static const char *first_event(int y, int m, int d) {
    for (int i = 0; i < cal_count; i++)
        if (cal_events[i].y == y && cal_events[i].m == m && cal_events[i].d == d) return cal_events[i].summary;
    return NULL;
}

static void save_events_cache(y2_program *p) {
    size_t cap = 1;
    for (int i = 0; i < cal_count; i++) cap += strlen(cal_events[i].summary) + 16;
    char *text = malloc(cap);
    if (!text) return;
    size_t at = 0;
    for (int i = 0; i < cal_count; i++) {
        char clean[256];
        size_t w = 0;
        for (const char *s = cal_events[i].summary; *s && w + 1 < sizeof(clean); s++)
            clean[w++] = (*s == '\n' || *s == '\r' || *s == '|' || *s == '\t') ? ' ' : *s;
        clean[w] = 0;
        at += (size_t)snprintf(text + at, cap - at, "%04d%02d%02d|%s\n",
                               cal_events[i].y, cal_events[i].m + 1, cal_events[i].d, clean);
    }
    y2_save(p, "events.txt", text, at);
    free(text);
}

static void load_events_cache(y2_program *p) {
    char *text = y2_load(p, "events.txt", NULL);
    if (!text) return;
    for (char *line = text; *line;) {
        char *end = strchr(line, '\n');
        if (end) *end = 0;
        char *bar = strchr(line, '|');
        if (bar && (size_t)(bar - line) == 8) {
            add_event(atoi(line) / 10000, (atoi(line) / 100) % 100 - 1, atoi(line) % 100, bar + 1);
        }
        if (!end) break;
        line = end + 1;
    }
    free(text);
}

/* Parse one .ics text in place: DTSTART date + SUMMARY per VEVENT.
 * Recurrence rules are not followed; the first date is the event's day. */
static void parse_ics(char *text) {
    /* Folded lines (continuation starts with a space) join the previous one. */
    char *r = text, *w = text;
    while (*r) {
        /* Unfolding removes the line break and its one following space. */
        if (r[0] == '\r' && r[1] == '\n' && (r[2] == ' ' || r[2] == '\t')) { r += 3; continue; }
        if ((r[0] == '\n' || r[0] == '\r') && (r[1] == ' ' || r[1] == '\t')) { r += 2; continue; }
        *w++ = *r++;
    }
    *w = 0;
    int year = 0, month = 0, day = 0;
    char summary[256] = "";
    bool in_event = false, have_date = false;
    for (const char *line = text; *line;) {
        const char *end = strchr(line, '\n');
        size_t len = end ? (size_t)(end - line) : strlen(line);
        while (len && (line[len - 1] == '\r' || line[len - 1] == '\n')) len--;
        if (len >= 11 && !strncmp(line, "BEGIN:VEVENT", 11)) {
            in_event = true; have_date = false; summary[0] = 0;
        } else if (in_event && len >= 10 && !strncmp(line, "END:VEVENT", 10)) {
            if (have_date) add_event(year, month, day, summary[0] ? summary : "(no title)");
            in_event = false;
        } else if (in_event && len > 7 && !strncmp(line, "DTSTART", 7)) {
            const char *colon = memchr(line, ':', len);
            if (colon && (size_t)(line + len - colon) >= 9) {
                const char *v = colon + 1;
                if (isdigit((unsigned char)v[0]) && isdigit((unsigned char)v[1]) &&
                    isdigit((unsigned char)v[2]) && isdigit((unsigned char)v[3]) &&
                    isdigit((unsigned char)v[4]) && isdigit((unsigned char)v[5]) &&
                    isdigit((unsigned char)v[6]) && isdigit((unsigned char)v[7])) {
                    year = (v[0] - '0') * 1000 + (v[1] - '0') * 100 + (v[2] - '0') * 10 + (v[3] - '0');
                    month = (v[4] - '0') * 10 + (v[5] - '0') - 1;
                    day = (v[6] - '0') * 10 + (v[7] - '0');
                    have_date = true;
                }
            }
        } else if (in_event && len > 7 && !strncmp(line, "SUMMARY", 7)) {
            const char *colon = memchr(line, ':', len);
            if (colon) {
                size_t n = len - (size_t)(colon + 1 - line);
                if (n >= sizeof(summary)) n = sizeof(summary) - 1;
                memcpy(summary, colon + 1, n);
                summary[n] = 0;
                for (char *s = summary; *s; s++)
                    if (*s == '\\' && (s[1] == 'n' || s[1] == 'N')) { *s = ' '; memmove(s + 1, s + 2, strlen(s + 2) + 1); }
            }
        }
        if (!end) break;
        line = end + 1;
    }
}

static void load_ics_events(y2_program *p) {
    static const char *const defaults[] = {
        "sd/calendar.ics", "sd/Calendar.ics", "sd/events.ics", "sd/Events.ics",
        "internal/calendar.ics", "internal/Calendar.ics", "internal/events.ics",
    };
    char remembered[160] = "";
    char *saved = y2_load(p, "ics-path.txt", NULL);
    if (saved) {
        snprintf(remembered, sizeof(remembered), "%s", saved);
        free(saved);
    }
    const char *tried[8];
    int tried_count = 0;
    if (remembered[0]) tried[tried_count++] = remembered;
    for (size_t i = 0; i < sizeof(defaults) / sizeof(*defaults); i++) {
        bool dup = false;
        for (int j = 0; j < tried_count; j++) if (!strcmp(tried[j], defaults[i])) dup = true;
        if (!dup) tried[tried_count++] = defaults[i];
    }
    for (int i = 0; i < tried_count; i++) {
        int fd = y2_open_file(p, tried[i]);
        if (fd < 0) continue;
        size_t size = 0;
        char *text = y2_read(fd, &size); /* y2_read closes the descriptor */
        if (!text) continue;
        clear_events();
        parse_ics(text);
        free(text);
        y2_save(p, "ics-path.txt", tried[i], strlen(tried[i]));
        save_events_cache(p);
        return;
    }
    load_events_cache(p);
}

static void draw_calendar(y2_program *p) {
    time_t t = time(NULL);
    struct tm *now = localtime(&t);
    clamp_sel_day();
    screen_bg(p, "Calendar");
    char title[48];
    snprintf(title, sizeof(title), "%s %d", MONTHS[sel_m], sel_y);
    draw_text(p, 24, 72, title, C_TEAL, true);
    int left = 24, top = 118;
    int cw = (y2_width(p) - left * 2) / 7;
    int rh = 34;
    static const char *wd[7] = {"Mo", "Tu", "We", "Th", "Fr", "Sa", "Su"};
    for (int i = 0; i < 7; i++) draw_text(p, left + i * cw + 6, top, wd[i], C_DIM, false);
    int col0 = (weekday_sun0(sel_y, sel_m, 1) + 6) % 7;
    int dim = days_in_month(sel_y, sel_m);
    bool is_current = sel_y == now->tm_year + 1900 && sel_m == now->tm_mon;
    for (int d = 1; d <= dim; d++) {
        int pos = col0 + d - 1;
        int x = left + (pos % 7) * cw, y = top + rh + (pos / 7) * rh;
        bool today = is_current && d == now->tm_mday;
        bool selected = d == sel_d;
        if (today) round_rect(p, x + 2, y - 3, cw - 4, rh - 2, 10, C_TEAL);
        else if (selected) round_rect(p, x + 2, y - 3, cw - 4, rh - 2, 10, C_PANEL2);
        char num[12];
        snprintf(num, sizeof(num), "%d", d);
        draw_text(p, x + 8, y + 2, num, today ? C_ON : selected ? C_TEXT : C_DIM, false);
        if (has_event(sel_y, sel_m, d)) y2_disc(p, (float)(x + cw / 2), (float)(y + rh - 6), 3.0f, C_VIOLET);
    }
    char foot[160];
    const char *summary = first_event(sel_y, sel_m, sel_d);
    if (summary) {
        char short_sum[64];
        first_letters(summary, short_sum, sizeof(short_sum), 36);
        snprintf(foot, sizeof(foot), "%s %d %s: %s", WEEKDAYS[weekday_sun0(sel_y, sel_m, sel_d)],
                 sel_d, MONTHS[sel_m], short_sum);
    } else {
        snprintf(foot, sizeof(foot), "%s %d %s", WEEKDAYS[weekday_sun0(sel_y, sel_m, sel_d)], sel_d, MONTHS[sel_m]);
    }
    /* Trim the footer so it fits one line. */
    while (foot[0] && measure(foot, false) > y2_width(p) - 48) {
        size_t len = strlen(foot);
        foot[len - 1] = 0;
        while (len > 1 && ((unsigned char)foot[len - 1] & 0xc0) == 0x80) foot[--len - 1] = 0;
    }
    draw_text(p, 24, y2_height(p) - 58, foot, C_TEXT, false);
    footer(p, "Wheel month   Next/Prev day   Back menu");
    y2_present(p);
}

/* ---------- world clock ---------- */

typedef struct { const char *city; const char *tz; } zone_t;

static const zone_t ZONES[] = {
    {"New York", "EST5EDT,M3.2.0/2,M11.1.0/2"},
    {"Los Angeles", "PST8PDT,M3.2.0/2,M11.1.0/2"},
    {"London", "GMT0BST,M3.5.0/1,M10.5.0/2"},
    {"Paris", "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Dubai", "GST-4"},
    {"Kolkata", "IST-5:30"},
    {"Singapore", "SGT-8"},
    {"Tokyo", "JST-9"},
    {"Sydney", "AEST-10AEDT,M10.1.0,M4.1.0/3"},
};

static void draw_world(y2_program *p) {
    screen_bg(p, "World clock");
    const char *saved_tz = getenv("TZ");
    char saved_copy[128] = "";
    if (saved_tz) snprintf(saved_copy, sizeof(saved_copy), "%s", saved_tz);
    int y = 84;
    time_t now = time(NULL);
    struct tm *local = localtime(&now);
    char when[24];
    strftime(when, sizeof(when), "%a %H:%M:%S", local);
    round_rect(p, 12, y, y2_width(p) - 24, 44, 14, C_TEAL);
    draw_text(p, 28, y + 11, "Here", C_ON, true);
    draw_text(p, y2_width(p) - 28 - measure(when, true), y + 11, when, C_ON, true);
    y += 52;
    for (size_t i = 0; i < sizeof(ZONES) / sizeof(*ZONES); i++) {
        setenv("TZ", ZONES[i].tz, 1);
        tzset();
        struct tm *there = localtime(&now);
        strftime(when, sizeof(when), "%a %H:%M:%S", there);
        round_rect(p, 12, y, y2_width(p) - 24, 44, 14, C_PANEL);
        draw_text(p, 28, y + 11, ZONES[i].city, C_TEXT, false);
        draw_text(p, y2_width(p) - 28 - measure(when, false), y + 11, when, C_TEXT, false);
        y += 52;
        if (y > y2_height(p) - 70) break;
    }
    if (saved_tz) setenv("TZ", saved_copy, 1);
    else unsetenv("TZ");
    tzset();
    footer(p, "Back menu");
    y2_present(p);
}

/* ---------- menu ---------- */

static void draw_menu(y2_program *p, int chosen) {
    static const char *items[4] = {"Stopwatch", "Alarms", "Calendar", "World clock"};
    screen_bg(p, "Tools");
    int row_h = 52;
    for (int i = 0; i < 4; i++) {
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
    else if (page == PAGE_WORLD) draw_world(p);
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
    sel_y = now0->tm_year + 1900;
    sel_m = now0->tm_mon;
    sel_d = now0->tm_mday;
    load_alarms(p);
    load_ics_events(p);
    alarm_tick(p);
    draw_page(p, page, chosen, flash);
    for (;;) {
        bool ticking = (page == PAGE_STOPWATCH && sw_running) || page == PAGE_WORLD || any_alarm_enabled() || ringing_idx >= 0;
        y2_event e = y2_wait(p, ticking ? 100 : -1);
        if (e.kind == Y2_END) break;
        bool rang = alarm_tick(p);
        if (rang && page != PAGE_ALARM) page = PAGE_ALARM;
        if (e.kind == Y2_NOTHING) {
            flash ^= 1;
            if (page == PAGE_STOPWATCH) draw_stopwatch(p);
            else if (page == PAGE_ALARM) draw_alarm(p, flash);
            else if (page == PAGE_WORLD) draw_world(p);
            continue;
        }
        if (went_back_event(e)) {
            if (ringing_idx >= 0) stop_alarm(p);
            if (page == PAGE_ALARM && al_editing) al_editing = false; /* cancel the edit, keep the list */
            else if (page != PAGE_MENU) page = PAGE_MENU;
            draw_page(p, page, chosen, flash);
            continue;
        }
        if (e.kind == Y2_REDRAW) { draw_page(p, page, chosen, flash); continue; }
        if (e.kind != Y2_PRESSED) continue;
        if (page == PAGE_MENU) {
            if (e.button == Y2_WHEEL_ON && chosen < 3) chosen++;
            if (e.button == Y2_WHEEL_BACK && chosen > 0) chosen--;
            if (e.button == Y2_SELECT) page = chosen + 1;
            draw_page(p, page, chosen, flash);
        } else if (page == PAGE_WORLD) {
            draw_world(p);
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
            if (ringing_idx >= 0) {
                if (e.button == Y2_SELECT) stop_alarm(p);
            } else if (al_editing) {
                if (e.button == Y2_SELECT) {
                    editing.enabled = !editing.enabled;
                } else if (e.button == Y2_PLAY) { /* save */
                    if (al_index < alarm_count) alarms[al_index] = editing;
                    else if (alarm_count < MAX_ALARMS) alarms[alarm_count++] = editing;
                    if (al_index == alarm_count - 1) al_cursor = al_index;
                    al_editing = false;
                    save_alarms(p);
                    y2_keep_awake(p, any_alarm_enabled());
                    alarm_tick(p);
                } else if (e.button == Y2_NEXT) {
                    al_field = (al_field + 1) % 3;
                } else if (e.button == Y2_PREVIOUS) {
                    al_field = (al_field + 2) % 3;
                } else if (e.button == Y2_WHEEL_ON || e.button == Y2_WHEEL_BACK) {
                    int delta = e.button == Y2_WHEEL_ON ? 1 : -1;
                    if (al_field == 0) editing.hour = (editing.hour + delta + 24) % 24;
                    else if (al_field == 1) editing.min = (editing.min + delta + 60) % 60;
                    else {
                        int preset = (repeat_preset(editing.repeat) + delta + 4) % 4;
                        editing.repeat = REPEAT_MASKS[preset];
                    }
                }
            } else if (e.button == Y2_WHEEL_ON) {
                int last_row = alarm_count < MAX_ALARMS ? alarm_count : alarm_count - 1;
                if (al_cursor < last_row) al_cursor++;
            } else if (e.button == Y2_WHEEL_BACK) {
                if (al_cursor > 0) al_cursor--;
            } else if (e.button == Y2_PREVIOUS && al_cursor < alarm_count) {
                int yes = y2_confirm(p, "Delete alarm", "Delete this alarm?", "Delete");
                if (yes == Y2_MUST_END) break;
                if (yes == 1) {
                    memmove(alarms + al_cursor, alarms + al_cursor + 1,
                            (size_t)(alarm_count - al_cursor - 1) * sizeof(*alarms));
                    alarm_count--;
                    if (al_cursor >= alarm_count && al_cursor > 0) al_cursor--;
                    save_alarms(p);
                    y2_keep_awake(p, any_alarm_enabled());
                }
            } else if (e.button == Y2_SELECT) {
                time_t now = time(NULL);
                struct tm *lt = localtime(&now);
                if (al_cursor < alarm_count) {
                    editing = alarms[al_cursor];
                    al_index = al_cursor;
                } else {
                    editing = (alarm_t){(lt->tm_hour + 1) % 24, 0, 1, 127, -1};
                    al_index = alarm_count;
                }
                al_field = 0;
                al_editing = true;
            }
            draw_alarm(p, flash);
        } else {
            if (e.button == Y2_WHEEL_ON) shift_month(1);
            if (e.button == Y2_WHEEL_BACK) shift_month(-1);
            if (e.button == Y2_NEXT) move_day(1);
            if (e.button == Y2_PREVIOUS) move_day(-1);
            draw_calendar(p);
        }
    }
    y2_keep_awake(p, false);
    clear_events();
    free_fonts();
    y2_close(p);
    return 0;
}
