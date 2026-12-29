#define STANDALONE
#include <wine/test.h>

extern void func_clone(void);
extern void func_colors(void);
extern void func_panel(void);
extern void func_whitelevel(void);
extern void func_hdrgame(void);
extern void func_hdrmemory(void);
extern void func_link(void);
extern void func_lists(void);
extern void func_rates(void);
extern void func_pointer(void);
extern void func_rotation(void);
extern void func_display(void);
extern void func_answers(void);
extern void func_arrivals(void);
extern void func_intervals(void);
extern void func_joint_arrivals(void);
extern void func_reversed_arrivals(void);
extern void func_abandoned(void);
extern void func_borderless(void);
extern void func_neighbours(void);
extern void func_taskbars(void);
extern void func_clocks(void);
extern void func_desktop(void);
extern void func_gamma(void);
extern void func_polls(void);
extern void func_polllimit(void);
extern void func_releases(void);
extern void func_disabled(void);
extern void func_dropped(void);
extern void func_engine(void);
extern void func_pagefault(void);
extern void func_preemption(void);
extern void func_hang(void);
extern void func_hwqueue(void);
extern void func_nativefence(void);
extern void func_hwhang(void);
extern void func_hwpresent(void);
extern void func_flipqueue(void);
extern void func_fault(void);
extern void func_features(void);
extern void func_heads(void);
extern void func_modes(void);
extern void func_occlusion(void);
extern void func_power(void);
extern void func_killed(void);
extern void func_late(void);
extern void func_lost(void);
extern void func_memory(void);
extern void func_overtaken(void);
extern void func_released(void);
extern void func_restart(void);
extern void func_sizes(void);
extern void func_slow(void);
extern void func_start(void);
extern void func_syncs(void);
extern void func_tearing(void);
extern void func_virtual(void);
extern void func_yields(void);

const struct test winetest_testlist[] =
{
    { "display", func_display },
    { "answers", func_answers },
    { "arrivals", func_arrivals },
    { "intervals", func_intervals },
    { "joint_arrivals", func_joint_arrivals },
    { "reversed_arrivals", func_reversed_arrivals },
    { "abandoned", func_abandoned },
    { "borderless", func_borderless },
    { "neighbours", func_neighbours },
    { "taskbars", func_taskbars },
    { "clocks", func_clocks },
    { "clone", func_clone },
    { "colors", func_colors },
    { "panel", func_panel },
    { "whitelevel", func_whitelevel },
    { "hdrgame", func_hdrgame },
    { "hdrmemory", func_hdrmemory },
    { "link", func_link },
    { "lists", func_lists },
    { "rates", func_rates },
    { "pointer", func_pointer },
    { "rotation", func_rotation },
    { "desktop", func_desktop },
    { "gamma", func_gamma },
    { "polls", func_polls },
    { "polllimit", func_polllimit },
    { "releases", func_releases },
    { "disabled", func_disabled },
    { "dropped", func_dropped },
    { "engine", func_engine },
    { "pagefault", func_pagefault },
    { "preemption", func_preemption },
    { "hang", func_hang },
    { "hwqueue", func_hwqueue },
    { "nativefence", func_nativefence },
    { "hwhang", func_hwhang },
    { "hwpresent", func_hwpresent },
    { "flipqueue", func_flipqueue },
    { "fault", func_fault },
    { "features", func_features },
    { "heads", func_heads },
    { "modes", func_modes },
    { "occlusion", func_occlusion },
    { "power", func_power },
    { "killed", func_killed },
    { "late", func_late },
    { "lost", func_lost },
    { "memory", func_memory },
    { "overtaken", func_overtaken },
    { "released", func_released },
    { "restart", func_restart },
    { "sizes", func_sizes },
    { "slow", func_slow },
    { "start", func_start },
    { "syncs", func_syncs },
    { "tearing", func_tearing },
    { "virtual", func_virtual },
    { "yields", func_yields },
    { 0, 0 }
};
