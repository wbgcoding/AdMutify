// Tests for the timing of the small motions (motion.h).
#include <cmath>
#include <string>

#include "motion.h"
#include "test.h"

TEST_FILE_GROUP(Logic);

static bool Near(float a, float b) { return std::abs(a - b) < 0.001f; }

TEST(motion_value_runs_from_start_to_end) {
    MotionValue v;
    CHECK(v.At(0) == 0);
    CHECK(!v.Moving(0));
    v.Go(1, 1000, 100);
    CHECK(v.Target() == 1);
    CHECK(Near(v.At(1000), 0));
    CHECK(Near(v.At(1050), 0.5f));
    CHECK(v.Moving(1099));
    // Exactly the target at the end, not almost.
    CHECK(v.At(1100) == 1);
    CHECK(!v.Moving(1100));
    CHECK(v.At(999999) == 1);
    float last = 0;
    for (unsigned long long t = 1000; t <= 1100; t += 5) {
        CHECK(v.At(t) >= last);
        last = v.At(t);
    }
}

TEST(motion_value_turns_around_without_a_jump) {
    MotionValue v;
    v.Go(1, 1000, 100);
    const float before = v.At(1040);
    CHECK(before > 0.1f && before < 0.9f);
    v.Go(0, 1040, 100);
    CHECK(Near(v.At(1040), before));
    CHECK(v.At(1060) < before);
    CHECK(v.At(1140) == 0);
    // The same target again does not start over.
    v.Go(1, 2000, 100);
    v.Go(1, 2050, 100);
    CHECK(v.At(2100) == 1);
}

TEST(motion_value_jumps_without_animation) {
    MotionValue v;
    v.Go(1, 1000, 0);
    CHECK(v.At(1000) == 1);
    CHECK(!v.Moving(1000));
    // Also out of a running motion, with the same or another target.
    v.Go(0, 1000, 100);
    v.Go(0, 1050, 0);
    CHECK(v.At(1050) == 0);
    v.Go(1, 1100, 100);
    v.Go(0, 1150, 0);
    CHECK(v.At(1150) == 0);
    CHECK(!v.Moving(1150));
}

TEST(motion_text_changes_and_turns_around) {
    MotionText t;
    t.Set(L"On");
    CHECK(t.At(0) == 1);
    t.Go(L"On", 1000, 100);
    CHECK(!t.Moving(1000));
    t.Go(L"Off", 1000, 100);
    CHECK(t.Shown() == L"Off");
    CHECK(t.Leaving() == L"On");
    CHECK(Near(t.At(1000), 0));
    const float before = t.At(1030);
    t.Go(L"On", 1030, 100);
    CHECK(t.Shown() == L"On");
    CHECK(t.Leaving() == L"Off");
    CHECK(Near(t.At(1030), 1 - before));
    CHECK(t.At(1130) == 1);
    // A third text takes the place of the one that was coming in.
    t.Go(L"Off", 2000, 100);
    t.Go(L"Paused", 2050, 100);
    CHECK(t.Leaving() == L"Off");
    CHECK(Near(t.At(2050), 0));
    t.Go(L"On", 2060, 0);
    CHECK(t.Shown() == L"On");
    CHECK(t.Leaving().empty());
    CHECK(!t.Moving(2060));
}
