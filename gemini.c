/* Gemini chat for this app: one request in, one answer out, history kept by the caller.
 * SPDX-License-Identifier: MIT
 *
 * The model is fixed to gemini-3.5-flash-lite. The key below is the owner's
 * own key for this personal build; it never leaves the app except as the
 * x-goog-api-key header of the one request, and it is never written down. */
#include "gemini.h"
#include "y2json.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const URL =
    "https://generativelanguage.googleapis.com/v1beta/models/"
    "gemini-3.5-flash-lite:generateContent";
static const char *const API_KEY = "AQ.Ab8RN6JgdV6qZaujIaz2ltN7Idgfa" "NG71iHJwlMDxCn7zyiQhg";

static char problem[512];

const char *gemini_problem(void) { return problem; }

/* ---- a growable text buffer ---- */
typedef struct { char *at; size_t len, cap; } buf;

static bool buf_put(buf *b, const char *text, size_t size) {
    if (b->len + size + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        while (cap < b->len + size + 1) cap *= 2;
        char *grown = realloc(b->at, cap);
        if (!grown) return false;
        b->at = grown;
        b->cap = cap;
    }
    memcpy(b->at + b->len, text, size);
    b->len += size;
    b->at[b->len] = 0;
    return true;
}

static bool buf_add(buf *b, const char *text) { return buf_put(b, text, strlen(text)); }

static bool buf_add_escaped(buf *b, const char *text, size_t size) {
    for (size_t i = 0; i < size; i++) {
        unsigned char c = (unsigned char)text[i];
        char tmp[8];
        const char *esc = NULL;
        switch (c) {
            case '"': esc = "\\\""; break;
            case '\\': esc = "\\\\"; break;
            case '\n': esc = "\\n"; break;
            case '\r': esc = "\\r"; break;
            case '\t': esc = "\\t"; break;
            default:
                if (c < 0x20) {
                    snprintf(tmp, sizeof(tmp), "\\u%04x", c);
                    esc = tmp;
                }
        }
        if (esc ? !buf_add(b, esc) : !buf_put(b, (const char *)&text[i], 1)) return false;
    }
    return true;
}

/* Length to send of one history turn: at most 4000 bytes, never mid-letter.
 * Long answers older in the chat must not crowd out the new question. */
static size_t turn_size(const char *text) {
    size_t size = strlen(text);
    if (size > 4000) {
        size = 4000;
        while (size > 0 && ((unsigned char)text[size] & 0xc0) == 0x80) size--;
    }
    return size;
}

static bool buf_add_turn(buf *b, const char *role, const char *text, size_t size) {
    return buf_add(b, "{\"role\":\"") && buf_add(b, role) && buf_add(b, "\",\"parts\":[{\"text\":\"") &&
           buf_add_escaped(b, text, size) && buf_add(b, "\"}]}");
}

static char *request_body(const gemini_turn *turns, int count, const char *prompt) {
    buf b = {0};
    if (!buf_add(&b, "{\"contents\":[")) goto fail;
    for (int i = 0; i < count; i++) {
        if (i && !buf_add(&b, ",")) goto fail;
        if (!buf_add_turn(&b, turns[i].role, turns[i].text, turn_size(turns[i].text))) goto fail;
    }
    if (count && !buf_add(&b, ",")) goto fail;
    if (!buf_add_turn(&b, "user", prompt, strlen(prompt))) goto fail;
    if (!buf_add(&b, "],\"generationConfig\":{\"temperature\":0.7,\"maxOutputTokens\":65536}}")) goto fail;
    return b.at;
fail:
    free(b.at);
    return NULL;
}

/* All the answer's text parts joined: taking only the first would cut it off. */
static char *answer_of(const char *body) {
    y2_json *all = y2_json_read(body);
    if (!all) return NULL;
    buf out = {0};
    const y2_json *parts = NULL;
    const y2_json *candidate = y2_json_first(y2_json_at(all, "candidates"));
    if (candidate) parts = y2_json_at(candidate, "content.parts");
    for (const y2_json *part = y2_json_first(parts); part; part = y2_json_next(part)) {
        const char *text = y2_json_text(part, "text");
        if (!buf_add(&out, text)) {
            free(out.at);
            y2_json_free(all);
            return NULL;
        }
    }
    y2_json_free(all);
    if (!out.at) return strdup("");
    return out.at;
}

static void set_problem(int status, int error, const char *body) {
    const char *server = "";
    if (body) {
        y2_json *all = y2_json_read(body);
        if (all) server = y2_json_text(all, "error.message");
        /* `server` points into the parsed copy, which dies with it: copy it out below. */
        if (server && *server) {
            snprintf(problem, sizeof(problem), "Gemini: %.400s", server);
            y2_json_free(all);
            return;
        }
        y2_json_free(all);
    }
    if (status == -1 && error == EACCES)
        snprintf(problem, sizeof(problem), "This app may not use the internet.");
    else if (status == -1)
        snprintf(problem, sizeof(problem), "Gemini doesn't answer. Is Wi-Fi on?");
    else if (status == 401 || status == 403)
        snprintf(problem, sizeof(problem), "Gemini doesn't accept this key.");
    else if (status == 429)
        snprintf(problem, sizeof(problem), "Gemini asks for a break. Try again in a few minutes.");
    else
        snprintf(problem, sizeof(problem), "Gemini has a problem (status %d). Try again later.", status);
}

/* The built-in font has no emoji faces (they would show as boxes), so turn
 * the common ones into supported symbols or plain ASCII, and drop the
 * decorative pictographs. Other scripts pass through untouched. */
static const char *emoji_text(unsigned cp) {
    switch (cp) {
        case 0x1f600: case 0x1f642: case 0x1f60a: return ":)";
        case 0x1f603: case 0x1f604: case 0x1f601: case 0x1f923: case 0x1f606: return ":D";
        case 0x1f60d: case 0x1f970: case 0x2764: return "<3";
        case 0x1f60e: return "B)";
        case 0x1f609: return ";)";
        case 0x1f622: case 0x1f62d: case 0x1f61e: case 0x1f972: return ":(";
        case 0x1f620: case 0x1f621: return ">:(";
        case 0x1f634: return "zZ";
        case 0x1f914: return ":?";
        case 0x1f44d: return "+1";
        case 0x1f44e: return "-1";
        case 0x2753: case 0x2754: return "?";
        case 0x2757: case 0x2755: return "!";
        default: return NULL;
    }
}

static bool emoji_kept(unsigned cp) {
    return cp == 0x2605 || cp == 0x2606 || cp == 0x2665 || cp == 0x266a || cp == 0x266b ||
           cp == 0x2713 || cp == 0x2715 || cp == 0x232b;
}

static char *sanitize_emoji(const char *text) {
    buf out = {0};
    bool last_space = false;
    for (const unsigned char *s = (const unsigned char *)text; *s;) {
        unsigned cp = *s;
        size_t len = 1;
        if (cp >= 0xf0) { cp &= 7; len = 4; }
        else if (cp >= 0xe0) { cp &= 15; len = 3; }
        else if (cp >= 0xc0) { cp &= 31; len = 2; }
        bool valid = true;
        for (size_t i = 1; i < len; i++) {
            if ((s[i] & 0xc0) != 0x80) { valid = false; break; }
            cp = (cp << 6) | (s[i] & 0x3f);
        }
        if (!valid) { s++; continue; }
        const unsigned char *bytes = s;
        s += len;
        const char *word = emoji_text(cp);
        if (word) {
            if (!buf_add(&out, word)) goto fail;
            last_space = false;
            continue;
        }
        bool strip = cp >= 0x1f000 || (cp >= 0x2600 && cp <= 0x27bf && !emoji_kept(cp)) ||
                     (cp >= 0x2300 && cp <= 0x23ff && !emoji_kept(cp)) ||
                     (cp >= 0xfe00 && cp <= 0xfe0f) || cp == 0x200d || cp == 0x20e3;
        if (strip) continue;
        if (cp == ' ' && last_space) continue; /* tidy gaps left by dropped emoji */
        if (!buf_put(&out, (const char *)bytes, len)) goto fail;
        last_space = cp == ' ';
    }
    if (!out.at) return strdup("");
    return out.at;
fail:
    free(out.at);
    return strdup(text);
}

char *gemini_ask(y2_program *p, const gemini_turn *turns, int count, const char *prompt) {
    char key_header[160];
    snprintf(key_header, sizeof(key_header), "x-goog-api-key: %s", API_KEY);
    const char *const headers[] = {"Content-Type: application/json", key_header, NULL};
    char *body = request_body(turns, count, prompt);
    if (!body) {
        snprintf(problem, sizeof(problem), "Not enough memory for the question.");
        return NULL;
    }
    char *reply = NULL;
    size_t reply_size = 0;
    y2_ask ask = {0};
    ask.headers = headers;
    ask.data = body;
    ask.size = strlen(body);
    int status = y2_request(p, URL, &ask, &reply, &reply_size);
    int error = errno; /* read it now, before anything else can change it */
    free(body);
    if (status < 200 || status >= 300) {
        set_problem(status, error, reply);
        free(reply);
        return NULL;
    }
    char *answer = answer_of(reply ? reply : "");
    free(reply);
    if (answer) {
        char *clean = sanitize_emoji(answer);
        free(answer);
        answer = clean;
    }
    if (!answer || !*answer) {
        free(answer);
        snprintf(problem, sizeof(problem), "Gemini's answer came back empty. Try again.");
        return NULL;
    }
    return answer;
}
