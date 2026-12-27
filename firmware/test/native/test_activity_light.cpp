// Host-side tests for activity_light: which device's commands light the light.
#include "activity_light.h"
#include "check.h"

using activity_light::Counts;
using activity_light::Light;
using activity_light::Setting;

TEST(test_light_follows_the_chosen_device) {
    Light l;
    Counts c;
    l.update(c, 1000, 25);
    for (Setting s : {Setting::Both, Setting::Primary, Setting::Secondary}) CHECK(!l.lit(s));
    c.starts[1] = 1;  // the CD-ROM polled: over before core 0 looked
    l.update(c, 1001, 25);
    CHECK(l.lit(Setting::Both) && l.lit(Setting::Secondary));
    CHECK(!l.lit(Setting::Primary));
    l.update(c, 1025, 25);
    CHECK(l.lit(Setting::Secondary));
    l.update(c, 1026, 25);
    CHECK(!l.lit(Setting::Secondary) && !l.lit(Setting::Both));
    c.starts[0] = 7;  // the hard disk
    l.update(c, 1027, 25);
    CHECK(l.lit(Setting::Both) && l.lit(Setting::Primary));
    CHECK(!l.lit(Setting::Secondary));
}

TEST(test_light_stays_on_while_a_command_runs) {
    Light l;
    Counts c;
    c.starts[0] = 1;
    c.running[0] = true;
    for (uint32_t t = 0; t < 500; ++t) {
        l.update(c, t, 25);
        CHECK(l.lit(Setting::Primary) && !l.lit(Setting::Secondary));
    }
    c.running[0] = false;
    l.update(c, 523, 25);
    CHECK(l.lit(Setting::Primary));
    l.update(c, 524, 25);
    CHECK(!l.lit(Setting::Primary));
}

TEST(test_light_stays_off_for_weeks_and_wraps) {
    Light l;
    Counts c;
    c.starts[0] = 1;
    l.update(c, 0xFFFFFFF0u, 25);  // millis() wraps every 49 days
    l.update(c, 5, 25);
    CHECK(l.lit(Setting::Both));
    l.update(c, 9, 25);
    CHECK(!l.lit(Setting::Both));
    l.update(c, 0x80000010u, 25);  // half way round again, idle
    CHECK(!l.lit(Setting::Both));
}

void run_activity_light_tests() {
    RUN(test_light_follows_the_chosen_device);
    RUN(test_light_stays_on_while_a_command_runs);
    RUN(test_light_stays_off_for_weeks_and_wraps);
}
