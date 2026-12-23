/* Your app in ROUTINES, the board's rules (docs/ROUTINES.md).

   A rule can start on something your app reports and can ask your app to do
   something:

       WHEN app says timer/done
       DO app do timer/start

   "timer" is your app's id, the word after the slash is yours: letters,
   digits, _ - and . , up to 23. Tell the board your words when the app opens,
   and the rule editor lists them with your label:

       lap_rule_offer("done", "The time is up", LAP_RULE_SAYS);
       lap_rule_offer("start", "Start the countdown", LAP_RULE_DOES);
       lap_rule_listen();

   Header only, on the topics of API 2.5 (lap_ipc_*): no capability to ask
   for. Those allow 8 messages a second for each app; more are refused. A rule
   reaches your app only while it is open or runs a service
   (lap_service_start), and never starts it. Whoever makes the rule decides:
   nothing of this happens until they switch it on. */
#ifndef LAP_RULES_H
#define LAP_RULES_H
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "lakeshark_app.h"

enum { LAP_RULE_SAYS = 2, LAP_RULE_DOES = 3 };
#define LAP_RULE_WORD 24

static inline int lap_rule_post_(uint32_t type, const char *word, const char *text)
{
    char b[96];
    const int n = snprintf(b, sizeof(b), text && text[0] ? "%s %s" : "%s", word, text);
    return lap_ipc_publish("routine.said", type, b, (uint32_t)(n < (int)sizeof(b) ? n : (int)sizeof(b) - 1));
}

/* Lists `word` in the rule editor under `label` (31 letters). Again is fine. */
static inline int lap_rule_offer(const char *word, const char *label, int kind) { return lap_rule_post_((uint32_t)kind, word, label); }

/* It happened, now. `text` is what the history shows ("Tea is ready"), or
   NULL. Above 0 when ROUTINES is on the board and took it, 0 when it is not
   loaded, below 0 an error (LAP_SYS_ELIMIT: too many in this second). */
static inline int lap_rule_says(const char *word, const char *text) { return lap_rule_post_(1, word, text); }

/* From now on rules can ask this app. 0, or an error. */
static inline int lap_rule_listen(void) { return lap_ipc_subscribe("routine.do"); }

/* Whether a message is a rule asking; `word` gets what for. For an app that
   reads its own topics with lap_ipc_next. */
static inline bool lap_rule_asks(const lap_ipc_message_t *m, char word[LAP_RULE_WORD])
{
    if (strcmp(m->topic, "routine.do") || strcmp(m->sender, "routines") || !m->data_len) return false;
    snprintf(word, LAP_RULE_WORD, "%.*s", (int)m->data_len, (const char *)m->data);
    return true;
}

/* The next thing a rule asks for. Call it in your tick or draw until it is
   false. It reads past messages of other topics. */
static inline bool lap_rule_next(char word[LAP_RULE_WORD])
{
    static lap_ipc_message_t m;
    while (lap_ipc_next(&m) == 1) if (lap_rule_asks(&m, word)) return true;
    return false;
}
#endif
