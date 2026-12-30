/* A picture's commands given to the graphics card in the pass that recorded them (hle_latency.c, "SSBU_SAME_PASS";
 * docs/TESTING-RUNS.md): which of the game's two command sets to give, and when to rest. Plain C with nothing of the
 * runtime in it, so tools/dev/sptest.c runs it on a toy game (tests/test_same_pass.py).
 *
 * The game leaves a picture's commands to its workers and keeps them in two sets that take turns. At the top of each pass of
 * its main loop it queues a window buffer, gives the card the set it CHOSE a pass ago, and chooses the newest one for the
 * next pass: so a picture is given a pass after it was recorded, when it is whole without waiting. Here the newest one is
 * chosen before the call, which waits until that set is whole.
 *
 * Which window buffer a picture goes into is decided as it is recorded: the one queued at the top of the next pass, not of
 * the one after that. Both have to change together, so a pass goes by what the pass before it recorded for (`now`, set at
 * each safe point). */
#pragma once

enum { SAME_LATE_MOST = 6, SAME_LATE_MS = 1000, SAME_REST_MS = 5000 };

typedef struct SamePass {
    int now;                              /* what this pass records goes into the next buffer queued, and is given right behind it */
    int before;                           /* `now` of the pass before */
    int late;                             /* frames late since late_from */
    unsigned long long late_from, rest_until;   /* (ms) */
} SamePass;

typedef struct SamePick {
    int older_first;                      /* give the chosen set first, then the newest */
    int newest;                           /* the set to give (only while `now`; else the game's own choice stays) */
    int drawn;                            /* 0: the buffer just queued gets no commands: the picture before it stays */
} SamePick;

static int same_pass_rests(const SamePass *s, unsigned long long ms) { return ms < s->rest_until; }

/* At the safe point of each pass, once a load is over. */
static void same_pass_next(SamePass *s, int wanted) { s->before = s->now; s->now = wanted; }

/* A frame took too long because it waited for its commands. 1: too often lately, a rest begins. */
static int same_pass_late(SamePass *s, unsigned long long ms) {
    if (!s->late || ms - s->late_from > SAME_LATE_MS) { s->late_from = ms; s->late = 0; }
    if (++s->late < SAME_LATE_MOST) return 0;
    s->late = 0;
    s->rest_until = ms + SAME_REST_MS;
    return 1;
}

/* Before the game gives a set. chosen_any, chosen: whether it chose one, and which. recorded, to_record: whether any was
 * recorded yet, and where the next picture's go (the newest are in the other set). lists: how many command lists each set
 * still has to give, 0 once given. */
static SamePick same_pass_pick(const SamePass *s, int in_fight, int chosen_any, int chosen, int recorded, int to_record,
                               const unsigned long long lists[2]) {
    const int waiting = chosen_any && lists[chosen] != 0;
    if (!s->now) {
        /* (the first pass after such ones has nothing to give: its picture comes in the next pass, the one before was given.
         * A load may also have gone back to before the change: then the set still waits, as the game has it) */
        SamePick own = {0, chosen, waiting || !(s->before || in_fight)};
        return own;
    }
    const int newest = recorded ? !to_record : chosen;
    /* (the first such pass still has the set of the pass before to give. Both are for the same buffer) */
    SamePick p = {!chosen_any || (waiting && chosen != newest), newest, lists[newest] != 0};
    return p;
}
