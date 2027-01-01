/* Reborn AI: a small chat page for Gemini. SPDX-License-Identifier: MIT
 *
 * One menu: write a message, read the conversation, start again. The chat
 * history lives only in memory (the last 10 turns) and is gone when the
 * app ends. Every page hands Y2_MUST_END straight back to main. */
#include "gemini.h"
#include "y2ui.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Dark palette shared by every page (the SDK pages take it from y2_style). */
enum {
    C_BG = 0x0a0d12, C_PANEL = 0x171e29, C_PANEL2 = 0x232a31, C_TEXT = 0xf2f5f9,
    C_DIM = 0x8b98a9, C_TEAL = 0x2dd4bf, C_VIOLET = 0x818cf8, C_ON = 0x04211c,
    C_HEAD1 = 0x0b2e2c, C_HEAD2 = 0x1b2340,
};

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

static uint32_t lerp_colour(uint32_t a, uint32_t b, int num, int den) {
    if (den <= 0) return a;
    uint32_t out = 0;
    for (int shift = 16; shift >= 0; shift -= 8) {
        int va = (int)((a >> shift) & 0xff), vb = (int)((b >> shift) & 0xff);
        out |= (uint32_t)(va + (vb - va) * num / den) << shift;
    }
    return out;
}

/* A rectangle with rounded corners and a top-to-bottom gradient. */
static void round_rect(y2_program *p, int x, int y, int w, int h, int r, uint32_t top, uint32_t bottom) {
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
        y2_fill(p, x + inset, y + dy, w - 2 * inset, 1, lerp_colour(top, bottom, dy, h - 1));
    }
}

static void gradient_band(y2_program *p, int x, int y, int w, int h, uint32_t top, uint32_t bottom) {
    for (int dy = 0; dy < h; dy++)
        y2_fill(p, x, y + dy, w, 1, lerp_colour(top, bottom, dy, h - 1));
}

#define MAX_TURNS 20    /* ten questions and answers */
#define MAX_REPLY 250000 /* characters of one answer kept for the chat (20 turns ≈ 5 MB) */

typedef struct { gemini_turn *at; int count; } history;

static char *copy_text(const char *text, size_t size) {
    char *copy = malloc(size + 1);
    if (!copy) return NULL;
    memcpy(copy, text, size);
    copy[size] = 0;
    return copy;
}

static void history_push(history *h, const char *role, const char *text) {
    if (h->count == MAX_TURNS) { /* forget the oldest turn */
        free(h->at[0].text);
        memmove(h->at, h->at + 1, (size_t)(MAX_TURNS - 1) * sizeof(*h->at));
        h->count--;
    }
    char *copy = copy_text(text, strlen(text));
    if (!copy) return;
    gemini_turn *grown = realloc(h->at, (size_t)(h->count + 1) * sizeof(*h->at));
    if (!grown) { free(copy); return; }
    h->at = grown;
    h->at[h->count] = (gemini_turn){role, copy};
    h->count++;
}

static void history_clear(history *h) {
    for (int i = 0; i < h->count; i++) free(h->at[i].text);
    free(h->at);
    h->at = NULL;
    h->count = 0;
}

static const char *last_reply(const history *h) {
    for (int i = h->count - 1; i >= 0; i--)
        if (!strcmp(h->at[i].role, "model")) return h->at[i].text;
    return NULL;
}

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

/* The conversation as one text, "You: ...\n\nAssistant: ...", newest turns
 * first within a size cap so a long chat still opens quickly. To free(). */
static char *transcript(const history *h) {
    int first = h->count;
    size_t size = 1; /* the closing 0 */
    for (int i = h->count - 1; i >= 0; i--) {
        size_t turn = 2 + strlen(!strcmp(h->at[i].role, "model") ? "Assistant" : "You") + 2 +
                      strlen(h->at[i].text);
        if (i != h->count - 1 && size + turn > 5000000) break;
        size += turn;
        first = i;
    }
    char *text = malloc(size);
    if (!text) return NULL;
    size_t at = 0;
    for (int i = first; i < h->count; i++) {
        const char *who = !strcmp(h->at[i].role, "model") ? "Assistant" : "You";
        int written = snprintf(text + at, size - at, "%s%s: %s", i > first ? "\n\n" : "", who, h->at[i].text);
        if (written < 0 || (size_t)written >= size - at) {
            free(text);
            return NULL;
        }
        at += (size_t)written;
    }
    text[at] = 0;
    return text;
}

static void scrollbar(y2_program *p, int first, int shown, int count, int top, int room) {
    if (count <= shown) return;
    int size = room * shown / count;
    if (size < 12) size = 12;
    y2_fill(p, y2_width(p) - 8, top + (room - size) * first / (count - shown), 4, size, C_DIM);
}

static void header_band(y2_program *p, const char *title) {
    gradient_band(p, 0, 0, y2_width(p), 58, C_HEAD1, C_HEAD2);
    draw_text(p, 24, 16, title, C_TEXT, true);
}

/* A menu in this app's look: gradient header, rounded selection pill. */
static int menu_page(y2_program *p, const char *title, const y2_item *items, int count, int start) {
    enum { EDGE = 24, TOP = 74 };
    int row_h = 48, shown = (y2_height(p) - TOP - 36) / row_h, first = 0;
    if (shown < 1) shown = 1;
    int at = start < 0 || start >= count ? 0 : start;
    for (bool draw = true;;) {
        if (draw) {
            int width = y2_width(p);
            y2_fill(p, 0, 0, width, y2_height(p), C_BG);
            header_band(p, title);
            if (at < first) first = at;
            if (at >= first + shown) first = at - shown + 1;
            for (int i = first; i < count && i < first + shown; i++) {
                int y = TOP + (i - first) * row_h;
                bool on = i == at;
                if (on) round_rect(p, EDGE - 12, y, width - 2 * EDGE + 24, row_h - 2, 14, C_TEAL, C_VIOLET);
                if (items[i].note) {
                    int note_w = measure(items[i].note, false);
                    draw_text(p, width - EDGE - 16 - note_w, y + 13, items[i].note, on ? C_ON : C_DIM, false);
                }
                draw_text(p, EDGE + 4, y + 12, items[i].label, on ? C_ON : C_TEXT, false);
            }
            scrollbar(p, first, shown, count, TOP, shown * row_h);
            y2_text_sized(p, EDGE, y2_height(p) - 26, "Wheel to choose    Select to open", C_DIM, Y2_SMALL);
            y2_present(p);
        }
        y2_event e = y2_wait(p, -1);
        draw = e.kind == Y2_REDRAW;
        if (e.kind == Y2_END) return Y2_MUST_END;
        if (e.kind == Y2_MENU || (e.kind == Y2_RELEASED && e.button == Y2_BACK)) return Y2_WENT_BACK;
        if (e.kind != Y2_PRESSED) continue;
        draw = true;
        if (e.button == Y2_WHEEL_ON && at + 1 < count) at++;
        else if (e.button == Y2_WHEEL_BACK && at > 0) at--;
        else if (e.button == Y2_SELECT && count) return at;
    }
}

/* A long text to read, scrolled by the wheel, in this app's look. */
static int message_page(y2_program *p, const char *title, const char *text) {
    enum { EDGE = 24, TOP = 74 };
    int width = y2_width(p), body_w = width - 2 * EDGE - 8;
    int line_h = font_text ? 26 : y2_line_height(Y2_NORMAL) + 2;
    int shown = (y2_height(p) - TOP - 36) / line_h, first = 0, count = 0;
    if (shown < 1) shown = 1;
    for (bool draw = true;;) {
        if (draw) {
            y2_fill(p, 0, 0, width, y2_height(p), C_BG);
            header_band(p, title);
            count = 0;
            for (const char *at = text; *at && count < 100000;) {
                size_t length = font_text ? y2_font_fit(font_text, at, body_w)
                                          : y2_text_fit(at, body_w, Y2_NORMAL);
                if (!length) length = 1;
                if (count >= first && count < first + shown) {
                    char part[512];
                    snprintf(part, sizeof(part), "%.*s", (int)length, at);
                    draw_text(p, EDGE, TOP + (count - first) * line_h, part, C_TEXT, false);
                }
                at += length;
                if (*at == ' ' || *at == '\n') at++;
                count++;
            }
            scrollbar(p, first, shown, count, TOP, shown * line_h);
            y2_text_sized(p, EDGE, y2_height(p) - 26, "Wheel: scroll    Select/Back: done", C_DIM, Y2_SMALL);
            y2_present(p);
        }
        y2_event e = y2_wait(p, -1);
        draw = e.kind == Y2_REDRAW;
        if (e.kind == Y2_END) return Y2_MUST_END;
        if (e.kind == Y2_MENU || (e.kind == Y2_RELEASED && e.button == Y2_BACK)) return Y2_WENT_BACK;
        if (e.kind != Y2_PRESSED) continue;
        draw = true;
        if (e.button == Y2_WHEEL_ON && first + shown < count) first++;
        else if (e.button == Y2_WHEEL_BACK && first > 0) first--;
        else if (e.button == Y2_SELECT) return 0;
    }
}

/* Send one prompt (typed or a shortcut), show the answer; false only when the app has to end. */
static bool send_prompt(y2_program *p, history *h, const char *prompt) {
    y2_working(p, "Thinking...", -1);
    char *reply = gemini_ask(p, h->at, h->count, prompt);
    if (!reply) {
        return message_page(p, "Assistant", gemini_problem()) != Y2_MUST_END;
    }
    /* Keep a bounded copy in the history; the page shows the full answer. */
    char *kept = copy_text(reply, strlen(reply) > MAX_REPLY ? MAX_REPLY : strlen(reply));
    history_push(h, "user", prompt);
    if (kept) {
        history_push(h, "model", kept);
        free(kept);
    }
    int shown = message_page(p, "Assistant", reply);
    free(reply);
    return shown != Y2_MUST_END;
}

/* ---- typing: the SDK keyboard layout (MIT, from y2ui.c) with an uppercase
 * layer and an emoticon layer ---- */

static const char *const KB_LOWER = "abcdefghijklmnopqrstuvwxyz0123456789 .,-@/:_";
static const char *const KB_UPPER = "ABCDEFGHIJKLMNOPQRSTUVWXYZ!?&#%+=*()'\";~$<>";
static const char *const KB_EXTRA[] = {
    ":)", ":D", "<3", ";)", ":(", ">:(", "zZ", "+1",
    "\xe2\x99\xa5", "\xe2\x98\x85", "\xe2\x9c\x93", "\xe2\x9c\x95", /* heart star check cross */
    "\xe2\x86\x92", "\xe2\x86\x90", "\xe2\x86\x91", "\xe2\x86\x93", /* arrows */
    "\xe2\x99\xaa", "\xe2\x82\xac", "\xc2\xa3", "\xc2\xa5", "\xc3\x97", "\xc3\xb7",
    "\xe2\x80\xa2", "\xe2\x80\xa6", "\xe2\x80\x94", "\xc2\xb0",
};
#define KB_EXTRA_COUNT ((int)(sizeof(KB_EXTRA) / sizeof(*KB_EXTRA)))

static const char *const WORDS[] = {
    "the", "be", "to", "of", "and", "a", "in", "that", "have", "i", "it", "for", "not", "on",
    "with", "he", "as", "you", "do", "at", "this", "but", "his", "by", "from", "they", "we",
    "say", "her", "she", "or", "will", "an", "my", "one", "all", "would", "there", "their",
    "what", "so", "up", "out", "if", "about", "who", "get", "which", "go", "me", "when",
    "make", "can", "like", "time", "no", "just", "him", "know", "take", "people", "into",
    "year", "your", "good", "some", "could", "them", "see", "other", "than", "then", "now",
    "look", "only", "come", "its", "over", "think", "also", "back", "after", "use", "two",
    "how", "our", "work", "first", "well", "way", "even", "new", "want", "because", "any",
    "these", "give", "day", "most", "us", "tell", "more", "great", "between", "explain",
    "write", "please", "thanks", "hello", "help", "example", "story", "song", "music",
    "code", "homework", "essay", "summary", "translate", "meaning", "difference",
};

static bool starts_with_ci(const char *word, const char *prefix, size_t length) {
    for (size_t i = 0; i < length; i++) {
        char a = word[i], b = prefix[i];
        if (!a) return false;
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

/* Word predictions for the fragment being typed. Returns their count. */
static int predict(const char *text, const char *found[3]) {
    size_t length = strlen(text);
    const char *word = text + length;
    while (word > text && word[-1] != ' ' && word[-1] != '\n') word--;
    size_t wanted = (size_t)(text + length - word);
    if (wanted == 0) {
        static const char *const starters[] = {"what", "explain", "write"};
        for (int i = 0; i < 3; i++) found[i] = starters[i];
        return 3;
    }
    int count = 0;
    for (size_t i = 0; i < sizeof(WORDS) / sizeof(*WORDS) && count < 3; i++)
        if (strlen(WORDS[i]) > wanted && starts_with_ci(WORDS[i], word, wanted)) found[count++] = WORDS[i];
    return count;
}

static bool sentence_start(const char *text) {
    size_t length = strlen(text);
    if (!length) return true;
    if (length >= 2 && text[length - 1] == ' ' &&
        (text[length - 2] == '.' || text[length - 2] == '?' || text[length - 2] == '!'))
        return true;
    return text[length - 1] == '\n';
}

static int chat_keyboard(y2_program *p, const char *title, char *text, size_t size) {
    enum { EDGE = 24, TOP = 62, ACROSS = 11 };
    static const char *const layer_names[] = {"ABC", "#:)", "abc"};
    int at = 0, layer = 0, picked = 0;
    bool auto_shift = false;
    for (bool draw = true;;) {
        const char *options[3];
        int options_count = predict(text, options);
        if (picked >= options_count) picked = 0;
        const char *keys0 = layer == 0 ? KB_LOWER : layer == 1 ? KB_UPPER : NULL;
        int key_count = keys0 ? (int)strlen(keys0) : KB_EXTRA_COUNT;
        int total = key_count + 2 + options_count; /* keys, layer switch, space bar, predictions */
        if (at >= total) at = 0;
        bool in_words = at >= key_count + 2;
        if (draw) {
            int width = y2_width(p), cell = (width - 2 * EDGE) / ACROSS;
            y2_fill(p, 0, 0, width, y2_height(p), C_BG);
            header_band(p, title);
            round_rect(p, EDGE - 8, TOP - 4, width - 2 * EDGE + 16, 40, 12, C_PANEL2, C_PANEL2);
            const char *end = text; /* its last part, where the writing goes on */
            while (measure(end, false) > width - 2 * EDGE - 8) do end++; while ((*end & 0xC0) == 0x80);
            int x = draw_text(p, EDGE, TOP, end, C_TEXT, false);
            y2_fill(p, x + 1, TOP + 2, 2, font_text ? 22 : y2_line_height(Y2_NORMAL) - 4, C_TEAL);
            int px = EDGE;
            for (int i = 0; i < options_count; i++) {
                int word_w = y2_text_width(options[i], Y2_SMALL);
                if (px + word_w > width - EDGE) break;
                bool on = in_words && i == at - (key_count + 2);
                if (on) round_rect(p, px - 4, TOP + 42, word_w + 8, y2_line_height(Y2_SMALL) + 4, 8, C_TEAL, C_VIOLET);
                y2_text_sized(p, px, TOP + 44, options[i],
                              on ? C_ON : i == picked ? C_TEAL : C_DIM, Y2_SMALL);
                px += word_w + 16;
            }
            int top = TOP + 68, tall = 38;
            for (int i = 0; i < key_count; i++) {
                char single[8];
                const char *label;
                if (keys0) {
                    if (keys0[i] == ' ') label = "\xe2\x90\xa3";
                    else { single[0] = keys0[i]; single[1] = 0; label = single; }
                } else label = KB_EXTRA[i];
                int kx = EDGE + i % ACROSS * cell, ky = top + i / ACROSS * tall;
                if (i == at) round_rect(p, kx, ky, cell - 2, tall - 4, 10, C_TEAL, C_VIOLET);
                else round_rect(p, kx, ky, cell - 2, tall - 4, 10, C_PANEL, C_PANEL);
                draw_text(p, kx + (cell - 2 - measure(label, false)) / 2, ky + 6, label,
                          i == at ? C_ON : C_TEXT, false);
            }
            int bar_y = top + 4 * tall + 4, switch_w = 100, space_w = width - 2 * EDGE - switch_w - 8;
            if (at == key_count + 1) round_rect(p, EDGE, bar_y, space_w, 34, 12, C_TEAL, C_VIOLET);
            else round_rect(p, EDGE, bar_y, space_w, 34, 12, C_PANEL2, C_PANEL2);
            draw_text(p, EDGE + (space_w - measure("space", false)) / 2, bar_y + 6, "space",
                      at == key_count + 1 ? C_ON : C_TEXT, false);
            int switch_x = EDGE + space_w + 8;
            if (at == key_count) round_rect(p, switch_x, bar_y, switch_w, 34, 12, C_TEAL, C_VIOLET);
            else round_rect(p, switch_x, bar_y, switch_w, 34, 12, C_PANEL2, C_PANEL2);
            draw_text(p, switch_x + (switch_w - measure(layer_names[layer], false)) / 2, bar_y + 6,
                      layer_names[layer], at == key_count ? C_ON : C_TEXT, false);
            y2_text_sized(p, EDGE, y2_height(p) - 30, "Play: done    Previous: delete    Next: space    Vol: word", C_DIM, Y2_SMALL);
            y2_present(p);
        }
        y2_event e = y2_wait(p, -1);
        draw = e.kind == Y2_REDRAW;
        if (e.kind == Y2_END) return Y2_MUST_END;
        if (e.kind == Y2_MENU || (e.kind == Y2_RELEASED && e.button == Y2_BACK)) return Y2_WENT_BACK;
        if (e.kind != Y2_PRESSED) continue;
        draw = true;
        size_t length = strlen(text);
        if (e.button == Y2_WHEEL_ON) at = (at + 1) % total;
        else if (e.button == Y2_WHEEL_BACK) at = (at + total - 1) % total;
        else if (e.button == Y2_NEXT) { /* forward means space */
            if (length && text[length - 1] != ' ' && length + 1 < size) {
                text[length++] = ' ';
                text[length] = 0;
                if (sentence_start(text) && layer == 0) { layer = 1; auto_shift = true; }
                picked = 0;
            }
        } else if (e.button == Y2_PLAY) return 0;
        else if (e.button == Y2_VOLUME_DOWN && options_count) {
            picked = (picked + 1) % options_count;
            at = key_count + 2 + picked;
        } else if (e.button == Y2_VOLUME_UP && options_count) {
            const char *word = text + length;
            while (word > text && word[-1] != ' ' && word[-1] != '\n') word--;
            size_t room = size - 1 - (size_t)(word - text);
            if (strlen(options[picked]) + 2 <= room) {
                strcpy(text + (word - text), options[picked]);
                strcat(text, " ");
                if (sentence_start(text) && layer == 0) { layer = 1; auto_shift = true; }
            }
            at = 0;
            picked = 0;
        }
        else if (e.button == Y2_SELECT && at >= key_count + 2) {
            const char *word = text + length;
            while (word > text && word[-1] != ' ' && word[-1] != '\n') word--;
            size_t room = size - 1 - (size_t)(word - text);
            if (strlen(options[at - (key_count + 2)]) + 2 <= room) {
                strcpy(text + (word - text), options[at - (key_count + 2)]);
                strcat(text, " ");
                if (sentence_start(text) && layer == 0) { layer = 1; auto_shift = true; }
            }
            at = 0;
            picked = 0;
        } else if (e.button == Y2_SELECT && at == key_count) { /* the layer switch */
            layer = (layer + 1) % 3;
            auto_shift = false;
            at = 0;
        } else if (e.button == Y2_SELECT && at == key_count + 1) { /* the space bar */
            if (length && text[length - 1] != ' ' && length + 1 < size) {
                text[length++] = ' ';
                text[length] = 0;
                if (sentence_start(text) && layer == 0) { layer = 1; auto_shift = true; }
            }
        } else if (e.button == Y2_SELECT) {
            const char *key;
            char single[2] = {0, 0};
            if (keys0) { single[0] = keys0[at]; key = single; }
            else key = KB_EXTRA[at];
            size_t keylen = strlen(key);
            if (length + keylen < size) {
                memcpy(text + length, key, keylen);
                text[length + keylen] = 0;
                if (auto_shift && keylen == 1 && ((key[0] >= 'A' && key[0] <= 'Z'))) {
                    layer = 0;
                    auto_shift = false;
                } else if (sentence_start(text) && layer == 0) {
                    layer = 1;
                    auto_shift = true;
                }
                picked = 0;
            }
        } else if (e.button == Y2_PREVIOUS && length) {
            while (length > 1 && (text[length - 1] & 0xC0) == 0x80) length--;
            text[length - 1] = 0;
            picked = 0;
        }
    }
}

/* Ask one question; false only when the app has to end. */
static bool ask_page(y2_program *p, history *h, const char *prefill) {
    char text[2048] = "";
    if (prefill) snprintf(text, sizeof(text), "%s", prefill);
    int answer = chat_keyboard(p, "Message Assistant", text, sizeof(text));
    if (answer == Y2_MUST_END) return false;
    if (answer != 0 || !text[0]) return true; /* went back, or nothing written */
    return send_prompt(p, h, text);
}

static bool read_page(y2_program *p, const char *title, const char *text) {
    return message_page(p, title, text) != Y2_MUST_END;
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

    history h = {0};
    static const char *const tries[] = {
        "Tell me a joke",
        "Write a haiku about the moon",
        "Explain quantum computing simply",
    };
    char try_labels[3][64];
    for (size_t i = 0; i < sizeof(tries) / sizeof(*tries); i++)
        snprintf(try_labels[i], sizeof(try_labels[i]), "Try: %s", tries[i]);
    static const char *const followups[] = {
        "Explain that more simply, in plain words.",
        "Give a concrete example of that.",
        "Continue from where you stopped.",
        "Summarize that in one sentence.",
    };
    for (int start = 0;;) {
        char turns_note[24] = "";
        char preview[48] = "";
        y2_item items[9];
        int count = 0;
        items[count++] = (y2_item){"Message Assistant", NULL};
        if (h.count) {
            const char *last = last_reply(&h);
            if (last) first_letters(last, preview, sizeof(preview), 28);
            snprintf(turns_note, sizeof(turns_note), "%d turns", h.count);
            items[count++] = (y2_item){"Read last reply", preview[0] ? preview : NULL};
            items[count++] = (y2_item){"Explain simpler", NULL};
            items[count++] = (y2_item){"Give an example", NULL};
            items[count++] = (y2_item){"Continue", NULL};
            items[count++] = (y2_item){"Summarize", NULL};
            items[count++] = (y2_item){"Read conversation", turns_note};
            items[count++] = (y2_item){"New Chat", NULL};
        } else {
            for (size_t i = 0; i < sizeof(tries) / sizeof(*tries); i++)
                items[count++] = (y2_item){try_labels[i], NULL};
        }
        int at = menu_page(p, "Assistant", items, count, start);
        if (at == Y2_MUST_END) break;
        if (at == Y2_WENT_BACK) { start = 0; continue; }
        start = at;
        if (h.count) {
            if (at == 0) { if (!ask_page(p, &h, NULL)) break; }
            else if (at == 1) { if (!read_page(p, "Assistant", last_reply(&h))) break; }
            else if (at >= 2 && at <= 5) { if (!send_prompt(p, &h, followups[at - 2])) break; }
            else if (at == 6) {
                char *text = transcript(&h);
                bool on = text && read_page(p, "Conversation", text);
                free(text);
                if (!on) break;
            } else {
                int yes = y2_confirm(p, "New Chat", "Start again? The current conversation is forgotten.", "New Chat");
                if (yes == Y2_MUST_END) break;
                if (yes == 1) history_clear(&h);
            }
        } else if (at == 0) {
            if (!ask_page(p, &h, NULL)) break;
        } else {
            if (!ask_page(p, &h, tries[at - 1])) break;
        }
    }
    history_clear(&h);
    free_fonts();
    y2_close(p);
    return 0;
}
