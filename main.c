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

#define MAX_TURNS 20   /* ten questions and answers */
#define MAX_REPLY 20000 /* characters of one answer kept for the chat */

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
        if (i != h->count - 1 && size + turn > 100000) break;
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

/* Ask one question; false only when the app has to end. */
static bool ask_page(y2_program *p, history *h, const char *prefill) {
    char text[2048] = "";
    if (prefill) snprintf(text, sizeof(text), "%s", prefill);
    int answer = y2_enter_text(p, "Message Assistant", text, sizeof(text));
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
