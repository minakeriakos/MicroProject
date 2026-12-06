#include "branch.h"

#include <stdio.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "Line %d: %s\n", __LINE__, #c); return 1; } } while (0)

/* All four predictor states, saturation at both ends. */
static int test_counter_walk(void)
{
    BranchCounter c = BR_STRONGLY_NOT_TAKEN;
    BranchPrediction p = branch_predict(c, 1, 5, 2, 6);
    CHECK(!p.predicted_taken && p.predicted_next == 6);
    BranchCounter expect[] = {BR_WEAKLY_NOT_TAKEN, BR_WEAKLY_TAKEN, BR_STRONGLY_TAKEN, BR_STRONGLY_TAKEN};
    for (int i = 0; i < 4; i++) {
        p = branch_predict(c, 1, 5, 2, 6);
        c = branch_resolve(c, &p, true).updated_counter;
        CHECK(c == expect[i]);
    }
    p = branch_predict(c, 1, 5, 2, 6);
    CHECK(p.predicted_taken && p.predicted_next == 2);
    for (int i = 0; i < 5; i++) {
        p = branch_predict(c, 1, 5, 2, 6);
        c = branch_resolve(c, &p, false).updated_counter;
    }
    CHECK(c == BR_STRONGLY_NOT_TAKEN);
    return 0;
}

/* Same target and fallthrough: direction miss but no redirect. */
static int test_same_pc(void)
{
    BranchPrediction p = branch_predict(BR_WEAKLY_NOT_TAKEN, 1, 3, 4, 4);
    BranchResolution r = branch_resolve(BR_WEAKLY_NOT_TAKEN, &p, true);
    CHECK(r.mispredicted && !r.redirect && r.correct_next == 4);
    return 0;
}

/* Counters are per static branch. */
static int test_per_pc(void)
{
    BranchUnit *u = branch_unit_create(8, BR_WEAKLY_NOT_TAKEN);
    CHECK(u);
    BranchResolution r;
    CHECK(branch_unit_issue(u, 1, 3, 0, 4, NULL));
    CHECK(branch_unit_resolve(u, true, &r));
    CHECK(branch_unit_counter(u, 3) == BR_WEAKLY_TAKEN);
    CHECK(branch_unit_counter(u, 6) == BR_WEAKLY_NOT_TAKEN);
    BranchPrediction p;
    CHECK(branch_unit_issue(u, 2, 3, 0, 4, &p) && p.predicted_taken);
    CHECK(branch_unit_issue(u, 3, 6, 0, 7, &p) == false);   /* one unresolved branch */
    CHECK(branch_unit_resolve(u, true, &r) && r.correct_next == 0 && !r.redirect);
    CHECK(branch_unit_issue(u, 4, 6, 0, 7, &p) && !p.predicted_taken);
    CHECK(!branch_unit_issue(u, 5, 99, 0, 1, &p) && !branch_unit_resolve(u, false, NULL) == false);
    branch_unit_reset(u);
    CHECK(branch_unit_counter(u, 3) == BR_WEAKLY_NOT_TAKEN && !branch_unit_busy(u));
    branch_unit_destroy(u);
    return 0;
}

/* Misprediction flushes held entries once; a correct path activates them in ID order. */
static int test_recovery(void)
{
    BranchUnit *u = branch_unit_create(8, BR_WEAKLY_NOT_TAKEN);
    HeldEntry out[4];
    size_t n = 0;
    bool flushed = false;
    BranchResolution r;
    CHECK(branch_unit_issue(u, 10, 5, 1, 6, NULL));
    CHECK(!branch_unit_hold(u, 9, 6));                      /* older than the branch */
    CHECK(branch_unit_hold(u, 11, 6) && branch_unit_hold(u, 12, 7));
    CHECK(!branch_unit_hold(u, 12, 7));                     /* IDs must increase */
    CHECK(branch_unit_held_count(u) == 2);
    CHECK(branch_unit_recover(u, true, &r, out, 4, &n, &flushed));
    CHECK(r.mispredicted && r.redirect && flushed && n == 2);
    CHECK(out[0].id == 11 && out[1].id == 12);
    CHECK(branch_unit_held_count(u) == 0 && !branch_unit_busy(u));
    CHECK(branch_unit_counter(u, 5) == BR_WEAKLY_TAKEN);
    CHECK(!branch_unit_recover(u, true, &r, out, 4, &n, &flushed)); /* nothing pending */

    CHECK(branch_unit_issue(u, 20, 5, 1, 6, NULL));          /* now predicts taken */
    CHECK(branch_unit_hold(u, 21, 1) && branch_unit_hold(u, 22, 2));
    CHECK(branch_unit_recover(u, true, &r, out, 4, &n, &flushed));
    CHECK(!r.mispredicted && !flushed && n == 2 && out[0].id == 21 && out[1].id == 22);
    CHECK(branch_unit_held_count(u) == 0);
    branch_unit_destroy(u);
    return 0;
}

int main(void)
{
    CHECK(test_counter_walk() == 0);
    CHECK(test_same_pc() == 0);
    CHECK(test_per_pc() == 0);
    CHECK(test_recovery() == 0);
    puts("branch tests passed");
    return 0;
}
