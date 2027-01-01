/* Gemini chat for this app: one request in, one answer out, history kept by the caller.
 * SPDX-License-Identifier: MIT */
#include "y2program.h"

typedef struct { const char *role; char *text; } gemini_turn; /* role: "user" or "model" */

/* Ask Gemini (gemini-3.5-flash-lite) with `turns` plus the new `prompt` last.
 * The answer, to free(), or NULL with gemini_problem() saying why in words. */
char *gemini_ask(y2_program *p, const gemini_turn *turns, int count, const char *prompt);
const char *gemini_problem(void);
