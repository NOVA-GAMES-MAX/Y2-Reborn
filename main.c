/* Reborn AI: a small chat page for Gemini. SPDX-License-Identifier: MIT
 *
 * One menu: write a message, read the conversation, start again. The chat
 * history lives only in memory (the last 10 turns) and is gone when the
 * app ends. Every page hands Y2_MUST_END straight back to main. */
#include "gemini.h"
#include "y2ui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

/* Send one prompt (typed or a shortcut), show the answer; false only when the app has to end. */
static bool send_prompt(y2_program *p, history *h, const char *prompt) {
    y2_working(p, "Thinking...", -1);
    char *reply = gemini_ask(p, h->at, h->count, prompt);
    if (!reply) {
        return y2_message(p, "Assistant", gemini_problem()) != Y2_MUST_END;
    }
    /* Keep a bounded copy in the history; the page shows the full answer. */
    char *kept = copy_text(reply, strlen(reply) > MAX_REPLY ? MAX_REPLY : strlen(reply));
    history_push(h, "user", prompt);
    if (kept) {
        history_push(h, "model", kept);
        free(kept);
    }
    int shown = y2_message(p, "Assistant", reply);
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
            y2_fill(p, 0, 0, width, y2_height(p), y2_style.background);
            y2_text(p, EDGE, 16, title, y2_style.text);
            y2_fill(p, EDGE - 8, TOP - 4, width - 2 * EDGE + 16, 40, 0x232a31);
            const char *end = text; /* its last part, where the writing goes on */
            while (y2_text_width(end, Y2_NORMAL) > width - 2 * EDGE - 8) do end++; while ((*end & 0xC0) == 0x80);
            int x = y2_text(p, EDGE, TOP, end, y2_style.text);
            y2_fill(p, x + 1, TOP + 2, 2, y2_line_height(Y2_NORMAL) - 4, y2_style.accent);
            int px = EDGE;
            for (int i = 0; i < options_count; i++) {
                int word_w = y2_text_width(options[i], Y2_SMALL);
                if (px + word_w > width - EDGE) break;
                bool on = in_words && i == at - (key_count + 2);
                if (on) y2_fill(p, px - 4, TOP + 42, word_w + 8, y2_line_height(Y2_SMALL) + 4, y2_style.accent);
                y2_text_sized(p, px, TOP + 44, options[i],
                              on ? y2_style.on_accent : i == picked ? y2_style.accent : y2_style.dim, Y2_SMALL);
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
                if (i == at) y2_fill(p, kx, ky, cell - 2, tall - 4, y2_style.accent);
                y2_text(p, kx + (cell - 2 - y2_text_width(label, Y2_NORMAL)) / 2, ky + 5, label,
                        i == at ? y2_style.on_accent : y2_style.text);
            }
            int bar_y = top + 4 * tall + 4, switch_w = 100, space_w = width - 2 * EDGE - switch_w - 8;
            if (at == key_count + 1) y2_fill(p, EDGE, bar_y, space_w, 34, y2_style.accent);
            else y2_fill(p, EDGE, bar_y, space_w, 34, 0x232a31);
            y2_text(p, EDGE + (space_w - y2_text_width("space", Y2_NORMAL)) / 2, bar_y + 6, "space",
                    at == key_count + 1 ? y2_style.on_accent : y2_style.text);
            int switch_x = EDGE + space_w + 8;
            if (at == key_count) y2_fill(p, switch_x, bar_y, switch_w, 34, y2_style.accent);
            else y2_fill(p, switch_x, bar_y, switch_w, 34, 0x232a31);
            y2_text(p, switch_x + (switch_w - y2_text_width(layer_names[layer], Y2_NORMAL)) / 2, bar_y + 6,
                    layer_names[layer], at == key_count ? y2_style.on_accent : y2_style.text);
            y2_text_sized(p, EDGE, y2_height(p) - 30, "Play: done    Previous: delete    Next: space    Vol: word", y2_style.dim, Y2_SMALL);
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
    return y2_message(p, title, text) != Y2_MUST_END;
}

int main(void) {
    y2_program *p = y2_open();
    if (!p) { perror("y2_open"); return 1; }
    y2_style.background = 0x101418;
    y2_style.text = 0xffffff;
    y2_style.dim = 0x8a949e;
    y2_style.accent = 0x4fd1c5;
    y2_style.on_accent = 0x101418;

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
        int at = y2_menu(p, "Assistant", items, count, start);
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
    y2_close(p);
    return 0;
}
