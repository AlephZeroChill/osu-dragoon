/* runtime/same_pass.h on a toy game, with no game: a main loop that queues a buffer at the top of each pass, gives the
 * graphics card the command set chosen before, chooses the newest, then records its own picture into the other set
 * (tests/test_same_pass.py).
 *
 *   Windows: clang-cl /nologo /O2 /W3 /WX tools\dev\sptest.c /Febuild\sptest.exe
 *   else:    clang -O2 -Wall -Werror tools/dev/sptest.c -o build/sptest
 *
 * Checked over many passes with the switch going on and off at random, in and out of fights: every picture given goes into
 * the buffer it was recorded for, the one just queued; no picture is older than the one before it; a buffer without commands
 * is said to have none (and only those); nothing is lost but the one picture that shares its buffer when it goes on. Then the
 * delay with and without it, a load that went back over the switch, and when it rests.
 *
 * Prints "<n> checks, 0 failed" and exits 0 when every check passes. */
#include <stdio.h>
#include <string.h>

#include "../../runtime/same_pass.h"

static long checks, failed;
static void check(int ok, const char *what, long pass) {
    checks++;
    if (!ok && ++failed <= 20) printf("FAILED at pass %ld: %s\n", pass, what);
}

typedef struct Toy {
    int chosen_any, chosen, recorded, to_record;
    unsigned long long lists[2];   /* lists of commands still to give */
    long picture[2], buffer[2];    /* what each set shows: the pass that recorded it, and the pass that queues its buffer */
} Toy;

static long shown, given_n;   /* (what the buffer just queued has, -1 nothing) */

/* the game's own function: gives the chosen set, chooses the newest */
static void toy_give(Toy *t, long pass) {
    if (t->chosen_any && t->lists[t->chosen]) {
        t->lists[t->chosen] = 0;
        check(t->buffer[t->chosen] == pass, "a picture given into another buffer than the one it was recorded for", pass);
        check(t->picture[t->chosen] > shown, "an older picture over a newer one", pass);
        shown = t->picture[t->chosen];
        given_n++;
    }
    if (t->recorded) { t->chosen_any = 1; t->chosen = !t->to_record; }
}

/* the wrap's part (hle_latency.c). Gives the pick */
static SamePick toy_top(Toy *t, const SamePass *s, int in_fight, long pass) {
    SamePick p = same_pass_pick(s, in_fight, t->chosen_any, t->chosen, t->recorded, t->to_record, t->lists);
    if (s->now) {
        if (p.older_first) toy_give(t, pass);
        t->chosen = p.newest;
    }
    toy_give(t, pass);
    return p;
}

static void toy_record(Toy *t, const SamePass *s, long pass) {
    check(t->lists[t->to_record] == 0, "a set recorded over that was not given", pass);
    t->picture[t->to_record] = pass;
    t->buffer[t->to_record] = pass + 2 - s->now;
    t->lists[t->to_record] = 3;
    t->to_record = !t->to_record;
    t->recorded = 1;
}

static unsigned rnd(void) {
    static unsigned long long x = 88172645463325252ull;
    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
    return (unsigned)(x >> 20);
}

static void switching(void) {
    Toy t;
    SamePass s;
    long last = -1, ons = 0, offs = 0, blank = 0, passes = 200000;
    int fight = 0, want = 0;
    memset(&t, 0, sizeof t); memset(&s, 0, sizeof s);
    given_n = 0;
    for (long pass = 0; pass < passes; pass++) {
        long before = given_n;
        shown = -1;
        SamePick p = toy_top(&t, &s, fight, pass);
        if (pass >= 3) {   /* (a menu's first passes have nothing yet, and say so to nobody) */
            if (s.now || s.before || fight) check((shown >= 0) == p.drawn, "whether the buffer got commands", pass);
            else check(p.drawn, "left alone outside a fight", pass);
        }
        if (shown >= 0) { check(shown > last, "a picture older than the last one shown", pass); last = shown; }
        else if (pass >= 3) blank++;
        check(given_n - before <= 2, "at most two pictures a pass", pass);
        int was = s.now;
        if (rnd() % 7 == 0) fight = !fight;
        if (rnd() % 3 == 0) want = !want;
        same_pass_next(&s, fight && want);
        ons += s.now && !was; offs += was && !s.now;
        toy_record(&t, &s, pass);
    }
    check(ons > 1000 && offs > 1000, "switched often", passes);
    check(blank == offs || blank == offs - 1, "one buffer without commands each time it goes off, no other", blank - offs);
    check(given_n >= passes - 2, "every picture given", passes - given_n);
    printf("switching: %ld passes, on %ld times, off %ld times, %ld buffers without commands\n", passes, ons, offs, blank);
}

static void delay(void) {
    long age[2] = {0, 0};
    for (int on = 0; on < 2; on++) {
        Toy t;
        SamePass s;
        memset(&t, 0, sizeof t); memset(&s, 0, sizeof s);
        for (long pass = 0; pass < 100; pass++) {
            shown = -1;
            toy_top(&t, &s, 1, pass);
            if (pass >= 10) {
                check(shown >= 0, "a picture in every pass", pass);
                if (pass == 10) age[on] = pass - shown;
                check(pass - shown == age[on], "the same delay in every pass", pass);
            }
            same_pass_next(&s, on);
            toy_record(&t, &s, pass);
        }
    }
    check(age[0] == 2 && age[1] == 1, "one pass sooner", 0);
    printf("delay: a picture is given %ld passes after its own, with the switch %ld\n", age[0], age[1]);
}

/* A load puts the game's sets back, not the switch, which this pass's safe point then goes by. */
static void loads(void) {
    const unsigned long long one[2] = {3, 0}, both[2] = {3, 3}, none[2] = {0, 0};
    SamePass off = {0, 1, 0, 0, 0}, on = {1, 1, 0, 0, 0};
    SamePick p = same_pass_pick(&off, 1, 1, 0, 1, 1, one);
    check(p.drawn && !p.older_first && p.newest == 0, "just off, the chosen set still waits: given as the game has it", 0);
    p = same_pass_pick(&off, 1, 1, 0, 1, 1, none);
    check(!p.drawn, "just off, nothing waits: the buffer is not shown", 0);
    p = same_pass_pick(&on, 1, 1, 1, 1, 1, one);
    check(p.drawn && !p.older_first && p.newest == 0, "on: the newest", 0);
    p = same_pass_pick(&on, 1, 1, 1, 1, 1, both);
    check(p.drawn && p.older_first && p.newest == 0, "on, back to before the switch: the older one first", 0);
    p = same_pass_pick(&on, 1, 0, 0, 1, 1, one);
    check(p.older_first && p.newest == 0 && p.drawn, "none chosen yet: the game's function once more, to choose", 0);
}

static void rests(void) {
    SamePass s;
    unsigned long long ms = 1000;
    memset(&s, 0, sizeof s);
    for (int i = 0; i < 100; i++, ms += 201) check(!same_pass_late(&s, ms), "five late frames a second are let be", i);
    check(!same_pass_rests(&s, ms), "no rest from them", 0);
    ms += 5000;
    for (int i = 1; i < SAME_LATE_MOST; i++, ms += 17) check(!same_pass_late(&s, ms), "not before the sixth", i);
    check(same_pass_late(&s, ms), "the sixth within a second", 0);
    check(same_pass_rests(&s, ms) && same_pass_rests(&s, ms + SAME_REST_MS - 1), "rests", 0);
    check(!same_pass_rests(&s, ms + SAME_REST_MS), "and goes on after it", 0);
    check(!same_pass_late(&s, ms + SAME_REST_MS), "counted from none again", 0);
}

int main(void) {
    switching();
    delay();
    loads();
    rests();
    printf("%ld checks, %ld failed\n", checks, failed);
    return failed != 0;
}
