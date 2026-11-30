/*
 * Copyright (C) 2026 X1NONs
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Host self-test for the prefbar debug-event layer (cooldown, toast cap, level gating,
 * log rotation, thread safety). It includes the telemetry implementation directly to reach the internals.
 *
 *   cc -std=gnu17 -Wall -Wextra -DPREFBAR_SIM -DPREFBAR_EMBED -Iinclude \
 *      scripts/tests/prefbar_debug_selftest.c -o prefbar_debug_selftest -lpthread && ./prefbar_debug_selftest
 */
#include "../../src/ps5/telemetry/prefbar_telemetry.c"

static int g_fail;
#define CHECK(cond, ...)                         \
    do                                           \
    {                                            \
        if (!(cond))                             \
        {                                        \
            g_fail++;                            \
            printf("FAIL  line %d: ", __LINE__); \
            printf(__VA_ARGS__);                 \
            printf("\n");                        \
        }                                        \
    } while (0)

static void reset(const char *conf)
{
    (void)!system("rm -rf /tmp/prefbar");
    mkdir(DATA_DIR, 0777);
    if (conf)
    {
        FILE *f = fopen(DATA_DIR "/prefbar.conf", "w");
        if (f)
        {
            fputs(conf, f);
            fclose(f);
        }
    }
    memset(&g_dbg, 0, sizeof g_dbg);
    g_sim_toasts = 0;
    g_sim_m2_temp_rc = 0;
    g_sim_m2_temp_value = -1;
}

static long file_size(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? (long)st.st_size : -1;
}


static int text_occurrences(const char *text, const char *needle)
{
    int count = 0;
    size_t needle_len = strlen(needle);
    while ((text = strstr(text, needle)) != NULL)
    {
        ++count;
        text += needle_len;
    }
    return count;
}

static void age_all_slots(void) /* pretend 60 s passed */
{
    for (int i = 0; i < g_dbg.nslots; i++)
        if (g_dbg.slot[i].last_ns)
            g_dbg.slot[i].last_ns -= 60ull * 1000000000ull;
}

static void test_stats_update_after_sampler_stall(void)
{
    stats_t stats = {0};
    const uint64_t start_ns = 1000000000ull;

    stats_update(&stats, 100, start_ns);
    stats_update(&stats, 160, start_ns + 1000000000ull);

    CHECK(stats.count == MAX_FLIPS_PER_POLL,
          "a long sampler stall should cap inserted samples at %d (got %d)",
          MAX_FLIPS_PER_POLL, stats.count);
    for (int i = 0; i < stats.count; ++i)
        CHECK(stats.ft_ms[i] > 16.0f && stats.ft_ms[i] < 17.0f,
              "sample %d should use the real 60-frame delta, got %.3f ms",
              i, stats.ft_ms[i]);

    report_t report = stats_report(&stats, 160, start_ns + 1000000000ull);
    CHECK(report.hitches == 0,
          "a stable 60 FPS interval must not become fake hitches (got %d)",
          report.hitches);
    CHECK(report.max_ms > 16.0 && report.max_ms < 17.0,
          "max frametime should remain near 16.67 ms (got %.3f)",
          report.max_ms);
}

static void test_cooldown(void)
{
    reset(NULL);
    for (int i = 0; i < 1000; i++)
        prefbar_debug_event(DBG_ERR, "k", "boom %d", i);
    CHECK(g_sim_toasts == 1, "same key x1000 in cooldown: expected 1 toast, got %d", g_sim_toasts);
    age_all_slots();
    prefbar_debug_event(DBG_ERR, "k", "boom again");
    CHECK(g_sim_toasts == 2, "after cooldown: expected 2 toasts, got %d", g_sim_toasts);
    FILE *f = fopen(DATA_DIR "/debug.log", "r");
    char line[400], last[400] = "";
    int n = 0;
    while (f && fgets(line, sizeof line, f))
    {
        snprintf(last, sizeof last, "%s", line);
        n++;
    }
    if (f)
        fclose(f);
    CHECK(n == 2, "debug.log should hold 2 lines (suppressed events are not logged), has %d", n);
    CHECK(strstr(last, "(+999 more)") != NULL, "second line should report 999 suppressed: %s", last);
}

static void test_levels(void)
{
    static const struct
    {
        const char *conf;
        int expect;
    } cases[] = {
        {"debug_notify=0\n", 0},
        {"warning_notifications=1\ndebug_notify=1\n", 1},
        {"warning_notifications=1\ndebug_notify=2\n", 2},
        {"warning_notifications=1\ndebug_notifications=1\ndebug_notify=3\n", 3},
        {"warning_notifications=1\ndebug_notifications=1\ndebug_notify=4\n", 4},
        {NULL, 1}, /* default: errors only; startup toasts use their own category */
        {"warning_notifications=1\ndebug_notify=9\n", 1},
        {"warning_notifications=1\ndebug_notify=-1\n", 1},
        {"warning_notifications=1\ndebug_notify=abc\n", 1},
    };
    for (unsigned c = 0; c < sizeof cases / sizeof *cases; c++)
    {
        reset(cases[c].conf);
        prefbar_debug_event(DBG_ERR, "e", "e");
        prefbar_debug_event(DBG_WARN, "w", "w");
        prefbar_debug_event(DBG_INFO, "i", "i");
        prefbar_debug_event(DBG_TRACE, "t", "t");
        CHECK(g_sim_toasts == cases[c].expect, "conf=[%s]: expected %d toasts, got %d",
              cases[c].conf ? cases[c].conf : "(none)", cases[c].expect, g_sim_toasts);
        long n = 0;
        FILE *f = fopen(DATA_DIR "/debug.log", "r");
        char b[300];
        while (f && fgets(b, sizeof b, f))
            n++;
        if (f)
            fclose(f);
        CHECK(n == 4, "conf=[%s]: log must record all 4 events regardless of toast level, has %ld",
              cases[c].conf ? cases[c].conf : "(none)", n);
    }
}

static void test_toast_cap(void)
{
    reset("debug_notify=4\n");
    char key[16];
    for (int i = 0; i < 40; i++)
    {
        snprintf(key, sizeof key, "key%d", i);
        prefbar_debug_event(DBG_ERR, key, "event %d", i);
    }
    CHECK(g_sim_toasts == DBG_MAX_TOASTS, "toast cap: expected %d, got %d", DBG_MAX_TOASTS, g_sim_toasts);
    for (int i = 40; i < 200; i++)
    {
        snprintf(key, sizeof key, "key%d", i);
        prefbar_debug_event(DBG_ERR, key, "event %d", i);
    }
    CHECK(g_sim_toasts == DBG_MAX_TOASTS, "cap must hold after 200 distinct keys, got %d", g_sim_toasts);
    int before = g_dbg.nslots;
    prefbar_debug_event(DBG_INFO, "late-info-key", "x");
    CHECK(g_dbg.nslots == before && before == DBG_MAX_KEYS, "key table must stay bounded (%d)", g_dbg.nslots);
}

static void test_rotation(void)
{
    reset("debug_notify=0\n");
    for (int i = 0; i < 2000; i++)
    {
        prefbar_debug_event(DBG_INFO, "rot", "padding padding padding padding padding padding event number %d", i);
        age_all_slots();
    }
    long a = file_size(DATA_DIR "/debug.log"), b = file_size(DATA_DIR "/debug.log.1");
    CHECK(b > 0, "debug.log.1 should exist after >64 KB of events");
    CHECK(a > 0 && a <= DBG_LOG_MAX + 512, "debug.log must stay bounded, is %ld bytes", a);
}

static void test_guards(void)
{
    reset(NULL);
    prefbar_debug_event(DBG_INFO, NULL, "x");
    prefbar_debug_event(DBG_INFO, "k", NULL);
    prefbar_debug_event(-5, "lo", "clamped low");
    prefbar_debug_event(99, "hi", "clamped high");
    CHECK(g_sim_toasts == 1, "NULL args ignored, level -5 -> ERR toast, 99 -> TRACE no toast; got %d", g_sim_toasts);
    char big[2000];
    memset(big, 'A', sizeof big - 1);
    big[sizeof big - 1] = 0;
    prefbar_debug_event(DBG_ERR, "long", "%s", big); /* must truncate, not overflow */
    CHECK(1, "unreachable");
}

static void test_notification_switches(void)
{
    reset("notifications=0\ndebug_notify=4\n");
    prefbar_debug_event(DBG_ERR, "disabled.error", "error");
    prefbar_debug_event(DBG_INFO, "disabled.info", "info");
    CHECK(g_sim_toasts == 0, "notifications=0 must suppress every toast, got %d", g_sim_toasts);

    reset("notifications=1\nerror_notifications=0\ndebug_notifications=1\ndebug_notify=4\n");
    prefbar_debug_event(DBG_ERR, "muted.error", "error");
    prefbar_debug_event(DBG_INFO, "allowed.info", "info");
    CHECK(g_sim_toasts == 1, "error_notifications=0 should suppress only error toasts, got %d", g_sim_toasts);

    reset("notifications=1\nwarning_notifications=0\ndebug_notify=4\n");
    prefbar_debug_event(DBG_WARN, "muted.warning", "warning");
    CHECK(g_sim_toasts == 0, "warning_notifications=0 should suppress warning toasts");

    FILE *warning_log = fopen(DATA_DIR "/debug.log", "r");
    char warning_line[512] = {0};
    if (warning_log)
    {
        (void)fgets(warning_line, sizeof(warning_line), warning_log);
        fclose(warning_log);
    }
    CHECK(strstr(warning_line, "muted.warning") != NULL,
          "muted warnings must still be written to debug.log");

    reset("notifications=1\nwarning_notifications=1\ndebug_notify=4\n");
    prefbar_debug_event(DBG_WARN, "allowed.warning", "warning");
    CHECK(g_sim_toasts == 1, "warning_notifications=1 should enable warning toasts");

    reset("notifications=1\nwarning_notifications=1\ndebug_notifications=0\ndebug_notify=4\n");
    prefbar_debug_event(DBG_WARN, "independent.warning", "warning");
    prefbar_debug_event(DBG_INFO, "muted.info", "info");
    CHECK(g_sim_toasts == 1,
          "warning_notifications should operate independently of debug_notifications");

    reset("notifications=1\nerror_notifications=1\ndebug_notifications=0\ndebug_notify=4\n");
    prefbar_debug_event(DBG_ERR, "allowed.error", "error");
    prefbar_debug_event(DBG_INFO, "muted.info", "info");
    CHECK(g_sim_toasts == 1, "debug_notifications=0 should preserve error toasts only, got %d", g_sim_toasts);

    reset("notifications=1\nstartup_notification=1\ndebug_notifications=0\ndebug_notify=0\n");
    prefbar_startup_event("web.ready", "Control Center ready");
    prefbar_debug_event(DBG_INFO, "muted.info", "info");
    CHECK(g_sim_toasts == 1,
          "startup-category events should ignore debug verbosity and debug_notifications");

    reset("notifications=1\nstartup_notification=0\ndebug_notifications=1\ndebug_notify=4\n");
    prefbar_startup_event("web.ready", "Control Center ready");
    CHECK(g_sim_toasts == 0,
          "startup_notification=0 should suppress Control Center startup events");
}

static void test_config_file_and_values(void)
{
    reset(NULL);
    ensure_default_config_file();
    CHECK(access(PREFBAR_CONFIG_PATH, F_OK) == 0,
          "default prefbar.conf should be created on first start");
    config_t cfg;
    (void)load_config(&cfg);
    CHECK(cfg.overlay == 1 && cfg.text_shadow == 1,
          "default overlay and shadow should be enabled");
    CHECK(cfg.overlay_horizontal == 0 &&
              cfg.overlay_horizontal_spacing == PREFBAR_HORIZONTAL_SPACING_MEDIUM &&
              cfg.overlay_horizontal_align == PREFBAR_HORIZONTAL_ALIGN_CENTER,
          "horizontal layout should default to medium spacing and centered alignment");
    CHECK(cfg.show_fps && cfg.show_frametime && cfg.show_1percent_low &&
              cfg.show_cpu_usage && cfg.show_cpu_temp && cfg.show_cpu_clock &&
              cfg.show_gpu_temp && cfg.show_gpu_clock && cfg.show_fan_duty &&
              cfg.show_ram && cfg.show_vram && cfg.show_power && cfg.show_m2_temp &&
              !cfg.gpu_temp_label_soc && !cfg.m2_temp_label_ssd,
          "each independent telemetry toggle should default to enabled");

    FILE *defaults_file = fopen(PREFBAR_CONFIG_PATH, "r");
    char defaults_text[8192] = {0};
    if (defaults_file)
    {
        (void)fread(defaults_text, 1, sizeof(defaults_text) - 1, defaults_file);
        fclose(defaults_file);
    }
    char *overlay_section = strstr(defaults_text, "[overlay]");
    char *telemetry_section = strstr(defaults_text, "[telemetry]");
    char *horizontal_option = strstr(defaults_text, "overlay_horizontal=0");
    char *horizontal_spacing_option = strstr(defaults_text, "overlay_horizontal_spacing=medium");
    char *horizontal_align_option = strstr(defaults_text, "overlay_horizontal_align=center");
    char *gpu_temp_label_option = strstr(defaults_text, "gpu_temp_label=gpu");
    char *m2_temp_option = strstr(defaults_text, "show_m2_temp=1");
    char *m2_label_option = strstr(defaults_text, "m2_temp_label=m2");
    CHECK(overlay_section && telemetry_section && horizontal_option &&
              horizontal_spacing_option && horizontal_align_option && gpu_temp_label_option &&
              overlay_section < horizontal_option &&
              horizontal_option < horizontal_spacing_option &&
              horizontal_spacing_option < horizontal_align_option &&
              horizontal_align_option < telemetry_section && m2_temp_option && m2_label_option,
          "horizontal mode, spacing, and alignment should be grouped under [overlay]");
    CHECK(strstr(defaults_text, "show_cpu_usage=1") &&
              strstr(defaults_text, "show_cpu_temp=1") &&
              strstr(defaults_text, "show_ram=1") &&
              strstr(defaults_text, "show_vram=1"),
          "default config should expose separate CPU, RAM, and VRAM controls");
    CHECK(strstr(defaults_text, "warning_notifications=0") != NULL &&
              strstr(defaults_text, "debug_notifications=0") != NULL &&
              strstr(defaults_text, "debug_notify=1") != NULL,
          "new default config should disable warning/debug toasts and limit events to errors");
    CHECK(cfg.notifications == 1 && cfg.startup_notification == 1 &&
              cfg.error_notifications == 1 && cfg.touchpad_toggle == 1,
          "default master, startup, error notifications and touchpad toggle should be enabled");
    CHECK(cfg.warning_notifications == 0 && cfg.debug_notifications == 0 &&
              cfg.debug_notify == 1,
          "only startup and error notifications should be enabled by default");
    CHECK(cfg.text_opacity == 100,
          "default text opacity should be fully opaque");
    CHECK(strstr(defaults_text, "background_enabled=1") != NULL &&
              strstr(defaults_text, "background_opacity=70") != NULL,
          "default config should enable the black background at 70 percent opacity");
    CHECK(cfg.background_enabled == 1 && cfg.background_opacity == 70,
          "background defaults should be enabled with 70 percent opacity");

    /* An older config's grouped toggles seed the new individual toggles. */
    FILE *f = fopen(PREFBAR_CONFIG_PATH, "w");
    CHECK(f != NULL, "open legacy custom config");
    if (f)
    {
        fputs("# PrefBar 0.2.0 configuration\n[overlay]\noverlay=0\ntext_color=#123456\ntext_shadow=0\noverlay_font=32\noverlay_corner=2\noverlay_x=44\noverlay_y=55\noverlay_horizontal=1\noverlay_horizontal_spacing=long\n"
              "[notifications]\nnotifications=0\nstartup_notification=0\nerror_notifications=0\ndebug_notifications=0\ndebug_notify=0\n"
              "[telemetry]\nshow_fps=0\nshow_cpu=0\nshow_soc_temp=0\nshow_cpu_clock=0\nshow_gpu_clock=0\nshow_fan_duty=0\nshow_memory=0\nshow_power=0\n"
              "[input]\ntouchpad_toggle=0\n", f);
        fclose(f);
    }
    ensure_default_config_file();
    (void)load_config(&cfg);
    CHECK(cfg.overlay == 0 && cfg.show_fps == 0,
          "migration should preserve existing overlay and FPS settings");
    CHECK(cfg.show_frametime == 0 && cfg.show_1percent_low == 0 &&
              cfg.show_cpu_usage == 0 && cfg.show_cpu_temp == 0 &&
              cfg.show_gpu_temp == 0 && cfg.show_ram == 0 && cfg.show_vram == 0 &&
              cfg.show_cpu_clock == 0 && cfg.show_gpu_clock == 0 &&
              cfg.show_fan_duty == 0 && cfg.show_power == 0 && cfg.show_m2_temp == 1,
          "legacy group switches should seed all corresponding new controls as disabled");
    CHECK(cfg.gpu_temp_label_soc == 0,
          "missing temperature label option should migrate to the user-facing GPU label");
    CHECK(cfg.overlay_horizontal == 1 &&
              cfg.overlay_horizontal_spacing == PREFBAR_HORIZONTAL_SPACING_LONG &&
              cfg.overlay_horizontal_align == PREFBAR_HORIZONTAL_ALIGN_CENTER,
          "migration should preserve existing spacing and default new alignment to center");
    CHECK(cfg.background_enabled == 1 && cfg.background_opacity == 70,
          "legacy configs should receive the enabled 70 percent background defaults");
    CHECK(cfg.warning_notifications == 0,
          "legacy configs without warning_notifications should migrate to warnings muted");
    char migrated_text[8192] = {0};
    f = fopen(PREFBAR_CONFIG_PATH, "r");
    if (f)
    {
        (void)fread(migrated_text, 1, sizeof(migrated_text) - 1, f);
        fclose(f);
    }
    CHECK(text_occurrences(migrated_text, "[notifications]") == 1,
          "migration should merge notification settings into one section");
    CHECK(text_occurrences(migrated_text, "warning_notifications=0") == 1,
          "migration should add exactly one disabled warning-notification setting");
    CHECK(text_occurrences(migrated_text, "text_opacity=100") == 1,
          "migration should add exactly one default text-opacity setting");
    CHECK(text_occurrences(migrated_text, "background_enabled=1") == 1 &&
              text_occurrences(migrated_text, "background_opacity=70") == 1,
          "migration should add exactly one background enable and opacity setting");
    CHECK(text_occurrences(migrated_text, "show_m2_temp=1") == 1 &&
              text_occurrences(migrated_text, "m2_temp_label=m2") == 1,
          "migration should add the M.2 metric and label exactly once");

    char migrated_header[128] = {0};
    f = fopen(PREFBAR_CONFIG_PATH, "r");
    if (f)
    {
        (void)fgets(migrated_header, sizeof(migrated_header), f);
        fclose(f);
    }
    CHECK(strcmp(migrated_header, PREFBAR_CONFIG_HEADER "\n") == 0,
          "migrating an older config should update its header to 0.3.1");

    f = fopen(PREFBAR_CONFIG_PATH, "w");
    CHECK(f != NULL, "open config with explicit individual settings");
    if (f)
    {
        fputs("[overlay]\noverlay=0\ntext_color=#123456\ntext_opacity=37\ntext_shadow=0\noverlay_font=32\noverlay_corner=2\noverlay_x=44\noverlay_y=55\noverlay_horizontal=1\noverlay_horizontal_spacing=short\noverlay_horizontal_align=right\n"
              "[notifications]\nnotifications=0\nstartup_notification=0\nerror_notifications=0\ndebug_notifications=0\ndebug_notify=0\n"
              "[telemetry]\nshow_fps=0\nshow_frametime=1\nshow_1percent_low=0\nshow_cpu_usage=0\nshow_cpu_temp=1\nshow_cpu_clock=0\nshow_gpu_temp=1\ngpu_temp_label=soc\nshow_gpu_clock=0\nshow_fan_duty=0\nshow_ram=0\nshow_vram=1\nshow_power=0\n"
              "[input]\ntouchpad_toggle=0\n", f);
        fclose(f);
    }
    ensure_default_config_file();
    (void)load_config(&cfg);
    CHECK(cfg.gpu_temp_label_soc == 1,
          "gpu_temp_label=soc should restore the old SoC wording");
    CHECK(cfg.show_fps == 0 && cfg.show_frametime == 1 &&
              cfg.show_1percent_low == 0 && cfg.show_cpu_usage == 0 &&
              cfg.show_cpu_temp == 1 && cfg.show_ram == 0 &&
              cfg.show_vram == 1 && cfg.show_power == 0,
          "explicit independent metric values should be parsed without being overwritten");
    CHECK(cfg.overlay_horizontal_align == PREFBAR_HORIZONTAL_ALIGN_RIGHT &&
              cfg.overlay_horizontal_spacing == PREFBAR_HORIZONTAL_SPACING_SHORT,
          "explicit horizontal alignment and spacing should be parsed");
    CHECK(cfg.overlay == 0 && cfg.text_shadow == 0,
          "overlay and text shadow settings should parse");
    CHECK(cfg.text_opacity == 37,
          "text_opacity=37 should parse as 37 percent");
    CHECK(cfg.ov_font == 32 && cfg.ov_corner == PREFBAR_CORNER_BL &&
              cfg.ov_x == 44 && cfg.ov_y == 55,
          "overlay geometry should parse");
    CHECK(cfg.text_r > 0.07f && cfg.text_r < 0.08f &&
              cfg.text_g > 0.20f && cfg.text_g < 0.21f &&
              cfg.text_b > 0.33f && cfg.text_b < 0.34f,
          "#123456 should parse into normalized RGB values");
    CHECK(cfg.notifications == 0 && cfg.startup_notification == 0 &&
              cfg.error_notifications == 0 && cfg.warning_notifications == 0 &&
              cfg.debug_notifications == 0 && cfg.touchpad_toggle == 0,
          "notification and input switches should parse");

    static const struct
    {
        const char *value;
        int expected;
    } corner_cases[] = {
        {"0", PREFBAR_CORNER_TL},
        {"1", PREFBAR_CORNER_TR},
        {"2", PREFBAR_CORNER_BL},
        {"3", PREFBAR_CORNER_BR},
    };
    for (unsigned i = 0; i < sizeof corner_cases / sizeof *corner_cases; ++i)
    {
        char corner_config[48];
        snprintf(corner_config, sizeof corner_config,
                 "overlay_corner=%s\n", corner_cases[i].value);
        reset(corner_config);
        CHECK(load_config(&cfg) == 1,
              "overlay corner %s config should load", corner_cases[i].value);
        CHECK(cfg.ov_corner == corner_cases[i].expected,
              "overlay_corner=%s should parse as %d, got %d",
              corner_cases[i].value, corner_cases[i].expected, cfg.ov_corner);
    }

    reset("overlay_corner=4\n");
    CHECK(load_config(&cfg) == 1 && cfg.ov_corner == PREFBAR_CORNER_TL,
          "out-of-range overlay_corner should safely fall back to top-left");

    static const struct
    {
        const char *value;
        int expected;
    } opacity_cases[] = {
        {"0", 0},
        {"37", 37},
        {"100", 100},
    };
    for (unsigned i = 0; i < sizeof opacity_cases / sizeof *opacity_cases; ++i)
    {
        char opacity_config[48];
        snprintf(opacity_config, sizeof opacity_config,
                 "text_opacity=%s\n", opacity_cases[i].value);
        reset(opacity_config);
        CHECK(load_config(&cfg) == 1 &&
                  cfg.text_opacity == opacity_cases[i].expected,
              "text_opacity=%s should parse as %d (got %d)",
              opacity_cases[i].value, opacity_cases[i].expected,
              cfg.text_opacity);
    }

    reset("text_opacity=101\n");
    CHECK(load_config(&cfg) == 1 && cfg.text_opacity == 100,
          "out-of-range text opacity should fall back to 100 percent");
    reset("text_opacity=-1\n");
    CHECK(load_config(&cfg) == 1 && cfg.text_opacity == 100,
          "negative text opacity should fall back to 100 percent");
    reset("text_opacity=invalid\n");
    CHECK(load_config(&cfg) == 1 && cfg.text_opacity == 100,
          "invalid text opacity should fall back to 100 percent");
}

static void *hammer(void *arg)
{
    int id = (int)(intptr_t)arg;
    char key[16];
    for (int i = 0; i < 3000; i++)
    {
        snprintf(key, sizeof key, "t%d.%d", id, i % 7);
        prefbar_debug_event(1 + (i % 4), key, "thread %d event %d", id, i);
        if (i % 500 == 0)
            age_all_slots(); /* racy by design: only moves timestamps back */
    }
    return NULL;
}



static void test_config_header_upgrades_any_release(void)
{
    static const char *const previous_versions[] = {
        "0.1.0",
        "0.2.0",
        "0.2.1",
        "0.2.10", /* older, longer version proves the rewrite is not length-dependent */
        "0.3.0",   /* previous release header must be upgraded */
        "0.3.1"    /* current version must remain unchanged */
    };
    static const char config_body[] =
        "# Keep this user comment and every setting below intact.\n"
        "[overlay]\n"
        "overlay=1\n"
        "overlay_horizontal=1\n"
        "overlay_horizontal_spacing=long\n"
        "overlay_horizontal_align=center\n"
        "overlay_format=compact\n"
        "[telemetry]\n"
        "sensors=1\n"
        "show_frametime=1\n"
        "show_1percent_low=1\n"
        "show_cpu_usage=1\n"
        "show_cpu_temp=1\n"
        "show_gpu_temp=1\n"
        "show_ram=1\n"
        "show_vram=1\n"
        "show_power=1\n"
        "show_cpu_clock=1\n"
        "show_gpu_clock=1\n"
        "gpu_temp_label=gpu\n"
        "[input]\n"
        "touchpad_toggle=1\n";

    for (size_t i = 0; i < sizeof(previous_versions) / sizeof(previous_versions[0]); ++i)
    {
        char config[2048];
        const int config_len = snprintf(config, sizeof(config),
                                        "# PrefBar %s configuration\n%s",
                                        previous_versions[i], config_body);
        CHECK(config_len > 0 && (size_t)config_len < sizeof(config),
              "version %s test config should fit", previous_versions[i]);
        if (config_len <= 0 || (size_t)config_len >= sizeof(config))
            continue;

        reset(config);
        ensure_default_config_file();

        char actual[4096] = {0};
        FILE *f = fopen(PREFBAR_CONFIG_PATH, "r");
        CHECK(f != NULL, "version %s config should remain readable", previous_versions[i]);
        if (!f)
            continue;
        const size_t actual_len = fread(actual, 1, sizeof(actual) - 1, f);
        CHECK(!ferror(f), "version %s config should read without errors", previous_versions[i]);
        fclose(f);

        char expected_header[128];
        (void)snprintf(expected_header, sizeof(expected_header), "%s\n", PREFBAR_CONFIG_HEADER);
        CHECK(strncmp(actual, expected_header, strlen(expected_header)) == 0,
              "version %s config header should become the current release header",
              previous_versions[i]);

        const char *body = strchr(actual, '\n');
        CHECK(body != NULL, "version %s config should retain a header newline",
              previous_versions[i]);
        if (body)
        {
            /* Migration may fold newly-added defaults into existing sections.
             * Verify every original line survives without requiring a stale
             * byte-for-byte suffix layout. */
            const char *line = config_body;
            while (*line)
            {
                const char *end = strchr(line, '\n');
                if (!end)
                    break;
                const size_t line_len = (size_t)(end - line);
                if (line_len > 0)
                {
                    char needle[512];
                    if (line_len + 2U <= sizeof(needle))
                    {
                        memcpy(needle, line, line_len);
                        needle[line_len] = '\n';
                        needle[line_len + 1U] = '\0';
                        CHECK(strstr(actual, needle) != NULL,
                              "version %s config should preserve original line: %.*s",
                              previous_versions[i], (int)line_len, line);
                    }
                    else
                    {
                        CHECK(0, "version %s original config line is unexpectedly long",
                              previous_versions[i]);
                    }
                }
                line = end + 1;
            }

            static const char *const migrated_defaults[] = {
                "[notifications]\n",
                "warning_notifications=0\n",
                "[overlay]\n",
                "text_opacity=100\n",
                "background_enabled=1\n",
                "background_opacity=70\n",
                "[telemetry]\n",
                "show_m2_temp=1\n",
                "m2_temp_label=m2\n"
            };
            for (size_t j = 0;
                 j < sizeof(migrated_defaults) / sizeof(migrated_defaults[0]);
                 ++j)
                CHECK(text_occurrences(actual, migrated_defaults[j]) == 1,
                      "version %s config should contain migrated default exactly once: %s",
                      previous_versions[i], migrated_defaults[j]);
        }
        CHECK(actual_len > 0,
              "version %s config should not be empty", previous_versions[i]);
    }
}

static void test_duplicate_migration_cleanup(void)
{
    reset(NULL);
    FILE *f = fopen(PREFBAR_CONFIG_PATH, "w");
    CHECK(f != NULL, "open duplicate migration config");
    if (f)
    {
        fputs("# PrefBar 0.2.0 configuration\n"
              "[notifications]\nnotifications=1\n"
              "[overlay]\noverlay=1\noverlay_horizontal=1\n"
              "overlay_horizontal_spacing=long\noverlay_horizontal_align=center\n"
              "overlay_format=long\n"
              "[telemetry]\nsensors=1\nshow_fps=1\nshow_frametime=1\n"
              "show_1percent_low=1\nshow_cpu_usage=1\nshow_cpu_temp=1\n"
              "show_gpu_temp=1\nshow_fan_duty=1\nshow_ram=1\nshow_vram=1\n"
              "show_power=1\nshow_cpu_clock=1\nshow_gpu_clock=1\ngpu_temp_label=soc\n"
              "[input]\ntouchpad_toggle=1\n"
              "[overlay]\noverlay_horizontal_spacing=long \n"
              "overlay_horizontal_align=center\noverlay_format=compact\n"
              "[telemetry]\nshow_frametime=1\nshow_1percent_low=1\n"
              "show_cpu_usage=1\nshow_cpu_temp=1\nshow_gpu_temp=1\n"
              "show_ram=1\nshow_vram=1\nshow_power=1\nshow_cpu_clock=1\n"
              "show_gpu_clock=1\ngpu_temp_label=gpu\n", f);
        fclose(f);
    }

    ensure_default_config_file();

    char config_text[8192] = {0};
    f = fopen(PREFBAR_CONFIG_PATH, "r");
    if (f)
    {
        (void)fread(config_text, 1, sizeof(config_text) - 1, f);
        fclose(f);
    }

    CHECK(text_occurrences(config_text, "[overlay]") == 1 &&
              text_occurrences(config_text, "[telemetry]") == 1,
          "repeated overlay and telemetry sections should be consolidated");
    CHECK(text_occurrences(config_text, "overlay_horizontal_spacing=") == 1 &&
              text_occurrences(config_text, "overlay_format=") == 1 &&
              text_occurrences(config_text, "show_frametime=") == 1 &&
              text_occurrences(config_text, "gpu_temp_label=") == 1,
          "repeated migrated options should appear only once");
    CHECK(strstr(config_text, "overlay_format=compact\n") != NULL &&
              strstr(config_text, "overlay_format=long") == NULL,
          "the last overlay format value should be preserved");
    CHECK(strstr(config_text, "# PrefBar 0.3.1 configuration\n") == config_text,
          "duplicate cleanup should also update the old config header");

    config_t cfg;
    (void)load_config(&cfg);
    CHECK(cfg.overlay_format == PREFBAR_OVERLAY_FORMAT_COMPACT &&
              cfg.overlay_horizontal_spacing == PREFBAR_HORIZONTAL_SPACING_LONG &&
              cfg.gpu_temp_label_soc == 0,
          "cleanup should preserve the effective last values from duplicate blocks");
}

static void test_horizontal_spacing_config(void)
{
    config_t cfg;
    reset("[overlay]\noverlay_horizontal=1\noverlay_horizontal_spacing=short\n");
    CHECK(load_config(&cfg) == 1, "short spacing config should load");
    CHECK(cfg.overlay_horizontal_spacing == PREFBAR_HORIZONTAL_SPACING_SHORT,
          "short spacing token should select the short preset");

    reset("[overlay]\noverlay_horizontal_spacing=medium\n");
    CHECK(load_config(&cfg) == 1, "medium spacing config should load");
    CHECK(cfg.overlay_horizontal_spacing == PREFBAR_HORIZONTAL_SPACING_MEDIUM,
          "medium spacing token should select the medium preset");

    reset("[overlay]\noverlay_horizontal_spacing=long\n");
    CHECK(load_config(&cfg) == 1, "long spacing config should load");
    CHECK(cfg.overlay_horizontal_spacing == PREFBAR_HORIZONTAL_SPACING_LONG,
          "long spacing token should select the long preset");

    reset("[overlay]\noverlay_horizontal_spacing=invalid\n");
    CHECK(load_config(&cfg) == 1, "invalid spacing config should still load");
    CHECK(cfg.overlay_horizontal_spacing == PREFBAR_HORIZONTAL_SPACING_MEDIUM,
          "invalid spacing token should fall back to medium");
}

static void test_horizontal_align_config(void)
{
    config_t cfg;
    reset("[overlay]\noverlay_horizontal_align=left\n");
    CHECK(load_config(&cfg) == 1, "left alignment config should load");
    CHECK(cfg.overlay_horizontal_align == PREFBAR_HORIZONTAL_ALIGN_LEFT,
          "left token should select left alignment");

    reset("[overlay]\noverlay_horizontal_align=center\n");
    CHECK(load_config(&cfg) == 1, "center alignment config should load");
    CHECK(cfg.overlay_horizontal_align == PREFBAR_HORIZONTAL_ALIGN_CENTER,
          "center token should select center alignment");

    reset("[overlay]\noverlay_horizontal_align=right\n");
    CHECK(load_config(&cfg) == 1, "right alignment config should load");
    CHECK(cfg.overlay_horizontal_align == PREFBAR_HORIZONTAL_ALIGN_RIGHT,
          "right token should select right alignment");

    reset("[overlay]\noverlay_horizontal_align=invalid\n");
    CHECK(load_config(&cfg) == 1, "invalid alignment config should still load");
    CHECK(cfg.overlay_horizontal_align == PREFBAR_HORIZONTAL_ALIGN_CENTER,
          "invalid alignment should fall back to center");
}

static void test_compact_overlay_rows(void)
{
    config_t cfg;
    config_defaults(&cfg);
    cfg.overlay_format = PREFBAR_OVERLAY_FORMAT_CLASSIC;
    report_t report = {0};
    sensors_t sens = {0};
    char rows[PREFBAR_ROWS][PREFBAR_ROW_LEN];

    cfg.sensors = 1;
    report.fps = 60.0;
    report.avg_ms = 16.7;
    report.low1_fps = 58.0;
    sens.have_cpu = 1;
    sens.cpu_avg = 42.0f;
    sens.have_cpu_temp = 1;
    sens.cpu_temp = 65;
    sens.have_soc_temp = 1;
    sens.soc_temp = 55;
    sens.have_cpu_clock = 1;
    sens.cpu_clock_mhz = 3500;
    sens.have_gpu_clock = 1;
    sens.gpu_clock_mhz = 2150;
    sens.have_ram = 1;
    sens.ram_used_mb = 2500;
    sens.ram_total_mb = 6144;
    sens.have_vram = 1;
    sens.vram_pct = 35.0f;
    sens.have_fan = 1;
    sens.fan = 23;
    sens.have_power = 1;
    sens.power_w = 150.0f;

    cfg.show_fan_duty = 0;
    cfg.show_power = 0;
    int n = build_rows(&cfg, &report, &sens, rows);
    CHECK(n == 10, "disabled fan and power should compact; expected 10 rows, got %d", n);
    CHECK(strncmp(rows[0], "FPS ", 4) == 0 &&
              strncmp(rows[1], "FT ", 3) == 0 &&
              strncmp(rows[2], "1%L ", 4) == 0,
          "FPS, frametime, and 1%% low should occupy independent rows");
    CHECK(strstr(rows[3], "42%") && strstr(rows[4], "65C") &&
              strstr(rows[5], "3500MHz"),
          "CPU usage, temperature, and clock should be independently rendered");
    CHECK(strstr(rows[6], "GPU 2150MHz") && strstr(rows[7], "GPU 55C"),
          "GPU clock and the default GPU temperature label should be independently rendered");
    CHECK(strncmp(rows[8], "RAM ", 4) == 0 &&
              strncmp(rows[9], "VRAM ", 5) == 0,
          "RAM and VRAM should occupy separate rows");

    cfg.show_fps = 0;
    cfg.show_frametime = 0;
    cfg.show_1percent_low = 0;
    cfg.show_cpu_usage = 0;
    cfg.show_cpu_temp = 0;
    cfg.show_cpu_clock = 0;
    cfg.show_gpu_clock = 0;
    cfg.show_gpu_temp = 0;
    cfg.show_fan_duty = 1;
    cfg.show_ram = 1;
    cfg.show_vram = 1;
    n = build_rows(&cfg, &report, &sens, rows);
    CHECK(n == 3 && strncmp(rows[0], "FAN ", 4) == 0 &&
              strncmp(rows[1], "RAM ", 4) == 0 &&
              strncmp(rows[2], "VRAM ", 5) == 0,
          "remaining enabled metrics should reflow with no gaps (n=%d)", n);

    cfg.show_ram = 0;
    n = build_rows(&cfg, &report, &sens, rows);
    CHECK(n == 2 && strncmp(rows[0], "FAN ", 4) == 0 &&
              strncmp(rows[1], "VRAM ", 5) == 0,
          "disabling RAM should not disable VRAM or leave an empty slot");

    cfg.show_cpu_usage = 1;
    cfg.show_fan_duty = 0;
    cfg.ov_mode = 1;
    sens.dbg_have = 1;
    for (int i = 0; i < NCORES; ++i) {
        sens.core_ok[i] = 1;
        sens.core[i] = 25.0f + (float)i;
        sens.dbg_ratio[i] = 0.5f;
    }
    n = build_rows(&cfg, &report, &sens, rows);
    CHECK(n == 4 && strncmp(rows[0], "CPU ", 4) == 0 &&
              strncmp(rows[1], "VRAM ", 5) == 0 &&
              strncmp(rows[2], "cores:", 6) == 0 &&
              strncmp(rows[3], "idle/dt:", 8) == 0,
          "advanced diagnostics should follow enabled metrics in compacted order");

    cfg.sensors = 0;
    cfg.show_fps = 0;
    n = build_rows(&cfg, &report, &sens, rows);
    CHECK(n == 1 && rows[0][0] == '\0',
          "all-disabled overlay must send one empty clearing row (n=%d, text='%s')", n, rows[0]);
}

static void test_overlay_format_and_compact_groups(void)
{
    config_t cfg;
    report_t report = {0};
    sensors_t sens = {0};
    char rows[PREFBAR_ROWS][PREFBAR_ROW_LEN];

    reset("overlay_format=compact\n");
    CHECK(load_config(&cfg) == 1, "compact format config should load");
    CHECK(cfg.overlay_format == PREFBAR_OVERLAY_FORMAT_COMPACT,
          "compact should parse as the default format token");

    report.fps = 60.0;
    report.avg_ms = 16.7;
    report.low1_fps = 58.0;
    sens.have_cpu = sens.have_cpu_temp = sens.have_cpu_clock = 1;
    sens.cpu_avg = 42.0f;
    sens.cpu_temp = 65;
    sens.cpu_clock_mhz = 3500;
    sens.have_soc_temp = sens.have_gpu_clock = 1;
    sens.soc_temp = 55;
    sens.gpu_clock_mhz = 2150;
    sens.have_ram = sens.have_vram = 1;
    sens.ram_used_mb = 2500;
    sens.ram_total_mb = 6144;
    sens.vram_pct = 35.0f;
    sens.have_fan = sens.have_power = 1;
    sens.fan = 23;
    sens.power_w = 150.0f;

    int n = build_rows(&cfg, &report, &sens, rows);
    CHECK(n == 5, "compact format should use five grouped rows, got %d", n);
    CHECK(strstr(rows[0], "FPS 60.0") && strstr(rows[0], "FT 16.7ms") &&
              strstr(rows[0], "1%L 58.0"),
          "frame metrics should share one row: '%s'", rows[0]);
    CHECK(strstr(rows[1], "CPU: 42% | 65C | 3500MHz"),
          "CPU metrics should share a labeled row: '%s'", rows[1]);
    CHECK(strstr(rows[2], "GPU: 55C | 2150MHz"),
          "default compact output should retain the familiar combined GPU row: '%s'", rows[2]);
    cfg.gpu_temp_label_soc = 1;
    n = build_rows(&cfg, &report, &sens, rows);
    CHECK(n == 5 && strstr(rows[2], "GPU: 2150MHz | SoC: 55C"),
          "SoC label option should split the GPU clock and identify the sensor source: '%s'", rows[2]);
    cfg.gpu_temp_label_soc = 0;
    n = build_rows(&cfg, &report, &sens, rows);
    CHECK(strstr(rows[3], "MEM: RAM 2500/6144MB | VRAM 35%"),
          "memory metrics should share a row: '%s'", rows[3]);
    CHECK(strstr(rows[4], "SYS: FAN 23% | PWR 150W"),
          "fan and power should share a system row: '%s'", rows[4]);

    cfg.show_cpu_usage = 0;
    cfg.show_cpu_clock = 0;
    n = build_rows(&cfg, &report, &sens, rows);
    CHECK(n == 5 && strcmp(rows[1], "CPU: 65C") == 0,
          "disabling CPU usage and clock must preserve CPU temperature");
    cfg.show_cpu_temp = 0;
    n = build_rows(&cfg, &report, &sens, rows);
    CHECK(n == 4, "an empty CPU group should disappear (n=%d)", n);
    CHECK(strcmp(rows[1], "GPU: 55C | 2150MHz") == 0,
          "GPU readings should reflow with no empty row using the default label");

    reset("overlay_format=classic\n");
    CHECK(load_config(&cfg) == 1, "classic format config should load");
    CHECK(cfg.overlay_format == PREFBAR_OVERLAY_FORMAT_CLASSIC,
          "classic token should preserve the old one-metric-per-row layout");
    n = build_rows(&cfg, &report, &sens, rows);
    CHECK(n == 12, "classic format should retain all twelve available metric rows, got %d", n);

    reset("overlay_format=invalid\n");
    CHECK(load_config(&cfg) == 1, "invalid format config should still load");
    CHECK(cfg.overlay_format == PREFBAR_OVERLAY_FORMAT_COMPACT,
          "invalid format should fall back to compact");

    reset("overlay_horizontal=1\n");
    migrate_config_options();
    char migrated[32] = "";
    CHECK(read_config_value("overlay_format", migrated, sizeof migrated) &&
              strcmp(migrated, "compact") == 0,
          "upgrade migration should add compact format without replacing the existing config");
}


/* ---- table layouts (grid / PC card) --------------------------------------- */
static int tcells(const char *row)
{
    if (!row[0])
        return 0;
    int n = 1;
    for (const char *c = row; *c; ++c)
        if (*c == PREFBAR_CELL_SEP)
            ++n;
    return n;
}

/* Copies cell k's text (style byte stripped) to out and returns its style, or 0. */
static int tcell(const char *row, int k, char *out, size_t out_size)
{
    const char *c = row;
    for (int i = 0; i < k && c; ++i) {
        c = strchr(c, PREFBAR_CELL_SEP);
        if (c)
            ++c;
    }
    out[0] = '\0';
    if (!c)
        return -1;
    int style = 0;
    if (prefbar_is_style_byte((unsigned char)*c)) {
        style = (unsigned char)*c;
        ++c;
    }
    size_t len = strcspn(c, "\t");
    if (len >= out_size)
        len = out_size - 1;
    memcpy(out, c, len);
    out[len] = '\0';
    return style;
}

static int tcell_is(const char *row, int k, int style, const char *text)
{
    char buf[PREFBAR_ROW_LEN];
    const int st = tcell(row, k, buf, sizeof buf);
    return st == style && strcmp(buf, text) == 0;
}

static void table_fixture(config_t *cfg, report_t *rep, sensors_t *sens, int pc)
{
    memset(rep, 0, sizeof *rep);
    memset(sens, 0, sizeof *sens);
    reset("sensors=1\n");
    load_config(cfg);
    cfg->overlay_format = pc ? PREFBAR_OVERLAY_FORMAT_PC : PREFBAR_OVERLAY_FORMAT_GRID;
    rep->fps = 60.0; rep->avg_ms = 16.6; rep->low1_fps = 55.2;
    sens->have_cpu = 1; sens->cpu_avg = 45.0;
    sens->have_cpu_temp = 1; sens->cpu_temp = 62;
    sens->have_cpu_clock = 1; sens->cpu_clock_mhz = 3500;
    sens->have_soc_temp = 1; sens->soc_temp = 70;
    sens->have_gpu_clock = 1; sens->gpu_clock_mhz = 2230;
    sens->have_ram = 1; sens->ram_used_mb = 7800; sens->ram_total_mb = 12000;
    sens->have_vram = 1; sens->vram_pct = 61.0;
    sens->have_fan = 1; sens->fan = 40;
    sens->have_power = 1; sens->power_w = 180.0;
    sens->m2_temp_api_present = 1; sens->have_m2_temp = 1; sens->m2_temp = 41;
}

static void test_table_config_tokens(void)
{
    config_t cfg;
    reset("overlay_format=grid\noverlay_spacing=loose\n");
    CHECK(load_config(&cfg) == 1 && cfg.overlay_format == PREFBAR_OVERLAY_FORMAT_GRID &&
              cfg.overlay_spacing == PREFBAR_SPACING_LOOSE,
          "grid format and loose spacing should parse");
    reset("overlay_format=pc\noverlay_spacing=normal\n");
    CHECK(load_config(&cfg) == 1 && cfg.overlay_format == PREFBAR_OVERLAY_FORMAT_PC &&
              cfg.overlay_spacing == PREFBAR_SPACING_NORMAL,
          "pc format and normal spacing should parse");
    reset("overlay_format=PC\noverlay_spacing=huge\n");
    CHECK(load_config(&cfg) == 1 && cfg.overlay_format == PREFBAR_OVERLAY_FORMAT_COMPACT &&
              cfg.overlay_spacing == PREFBAR_SPACING_TIGHT,
          "unknown tokens fall back to compact and tight");
    reset("sensors=1\n");
    CHECK(load_config(&cfg) == 1 && cfg.overlay_spacing == PREFBAR_SPACING_TIGHT,
          "tight is the default row spacing");
}

/* row i is "label value": two cells, each with the given style and text */
static int row_is(const char *row, int lstyle, const char *ltext, int vstyle, const char *vtext)
{
    return tcells(row) == 2 && tcell_is(row, 0, lstyle, ltext) && tcell_is(row, 1, vstyle, vtext);
}

static void test_grid_rows(void)
{
    config_t cfg; report_t rep; sensors_t sens;
    char rows[PREFBAR_ROWS][PREFBAR_ROW_LEN];
    table_fixture(&cfg, &rep, &sens, 0);
    int n = build_rows(&cfg, &rep, &sens, rows);
    CHECK(n == 13, "grid lists one reading per row, got %d rows", n);

    const int L = PREFBAR_ST_LABEL, V = PREFBAR_ST_VALUE;
    CHECK(row_is(rows[0], L, "FPS", V, "60.0"), "grid FPS row");
    CHECK(row_is(rows[1], L, "FT", V, "16.6ms"), "grid frametime row");
    CHECK(row_is(rows[2], L, "1%L", V, "55.2"), "grid 1% low row");
    CHECK(row_is(rows[3], L, "CPU", V, "45%"), "grid CPU load row");
    CHECK(row_is(rows[4], L, "CPU", V, "62C"), "grid CPU temp row");
    CHECK(row_is(rows[5], L, "CPU", V, "3500MHz"), "grid CPU clock row");
    CHECK(row_is(rows[6], L, "GPU", V, "70C"), "grid GPU temp row");
    CHECK(row_is(rows[7], L, "GPU", V, "2230MHz"), "grid GPU clock row");
    CHECK(row_is(rows[8], L, "RAM", V, "7.6/11.7G"), "grid RAM row");
    CHECK(row_is(rows[9], L, "VRAM", V, "61%"), "grid VRAM row");
    CHECK(row_is(rows[10], L, "FAN", V, "40%"), "grid fan row");
    CHECK(row_is(rows[11], L, "PWR", V, "180W"), "grid power row");
    CHECK(row_is(rows[12], L, "M.2", V, "41C"), "grid SSD row");

    /* The grid is neutral: no value carries a warning colour, whatever it reads. */
    rep.fps = 12.0; sens.cpu_avg = 99.0; sens.soc_temp = 99;
    n = build_rows(&cfg, &rep, &sens, rows);
    for (int i = 0; i < n; ++i)
        for (int k = 0; k < tcells(rows[i]); ++k) {
            char b[PREFBAR_ROW_LEN];
            const int st = tcell(rows[i], k, b, sizeof b);
            CHECK(st == PREFBAR_ST_LABEL || st == PREFBAR_ST_VALUE,
                  "grid cell %d.%d must stay neutral (style 0x%02x)", i, k, st);
        }

    /* SoC wording relabels the temperature row only */
    cfg.gpu_temp_label_soc = 1;
    n = build_rows(&cfg, &rep, &sens, rows);
    CHECK(row_is(rows[6], L, "SoC", V, "99C") && row_is(rows[7], L, "GPU", V, "2230MHz"),
          "SoC label mode");
    cfg.gpu_temp_label_soc = 0;

    /* Disabled and unavailable metrics never leave blank rows. */
    cfg.show_frametime = 0; cfg.show_1percent_low = 0; cfg.show_cpu_clock = 0;
    cfg.show_gpu_clock = 0; cfg.show_ram = 0; cfg.show_vram = 0;
    cfg.show_fan_duty = 0; cfg.show_power = 0; cfg.show_m2_temp = 0;
    n = build_rows(&cfg, &rep, &sens, rows);
    CHECK(n == 4, "FPS, CPU load, CPU temp and GPU temp remain (n=%d)", n);
    for (int i = 0; i < n; ++i)
        CHECK(tcells(rows[i]) == 2, "row %d must always be a label and a value", i);

    /* an exposed M.2 channel without a reading says N/A */
    cfg.show_m2_temp = 1; sens.have_m2_temp = 0;
    n = build_rows(&cfg, &rep, &sens, rows);
    CHECK(row_is(rows[n - 1], L, "M.2", V, "N/A"), "M.2 without a reading shows N/A");
    cfg.m2_temp_label_ssd = 1;
    n = build_rows(&cfg, &rep, &sens, rows);
    CHECK(row_is(rows[n - 1], L, "SSD", V, "N/A"), "SSD wording");

    cfg.sensors = 0; cfg.show_fps = 0;
    n = build_rows(&cfg, &rep, &sens, rows);
    CHECK(n == 1 && rows[0][0] == '\0', "all-disabled grid sends one clearing row");
}

static void test_pc_rows_are_colour_coded(void)
{
    config_t cfg; report_t rep; sensors_t sens;
    char rows[PREFBAR_ROWS][PREFBAR_ROW_LEN];
    table_fixture(&cfg, &rep, &sens, 1);
    int n = build_rows(&cfg, &rep, &sens, rows);
    CHECK(n == 13, "PC card lists the same thirteen readings, got %d", n);

    const int V = PREFBAR_ST_VALUE, G = PREFBAR_ST_GOOD, W = PREFBAR_ST_WARN, H = PREFBAR_ST_HOT;
    CHECK(tcells(rows[0]) == 2 && tcell_is(rows[0], 0, PREFBAR_ST_BIG_GOOD, "60") &&
              tcell_is(rows[0], 1, PREFBAR_ST_FRAME, "FPS"),
          "PC card leads with a big, healthy frame rate followed by its label");
    CHECK(row_is(rows[1], PREFBAR_ST_FRAME, "FT", V, "16.6ms"), "frametime");
    CHECK(row_is(rows[3], PREFBAR_ST_CPU, "CPU", G, "45%") && row_is(rows[4], PREFBAR_ST_CPU, "CPU", G, "62C") &&
              row_is(rows[5], PREFBAR_ST_CPU, "CPU", V, "3500MHz"),
          "CPU labels are blue, values coloured by health, clocks neutral");
    CHECK(row_is(rows[6], PREFBAR_ST_GPU, "GPU", G, "70C") && row_is(rows[7], PREFBAR_ST_GPU, "GPU", V, "2230MHz"),
          "GPU rows");
    CHECK(row_is(rows[8], PREFBAR_ST_MEM, "RAM", G, "7.6/11.7G") && row_is(rows[9], PREFBAR_ST_MEM, "VRAM", G, "61%"),
          "memory rows share one category colour");
    CHECK(row_is(rows[10], PREFBAR_ST_SYS, "FAN", G, "40%") && row_is(rows[11], PREFBAR_ST_SYS, "PWR", V, "180W") &&
              row_is(rows[12], PREFBAR_ST_SYS, "M.2", G, "41C"),
          "system rows share one category colour");

    /* every threshold band, in both directions */
    rep.fps = 40.0;  n = build_rows(&cfg, &rep, &sens, rows);
    CHECK(tcell_is(rows[0], 0, PREFBAR_ST_BIG_WARN, "40"), "40 fps is a warning");
    rep.fps = 20.0;  n = build_rows(&cfg, &rep, &sens, rows);
    CHECK(tcell_is(rows[0], 0, PREFBAR_ST_BIG_HOT, "20"), "20 fps is critical");
    rep.fps = 55.0;  n = build_rows(&cfg, &rep, &sens, rows);
    CHECK(tcell_is(rows[0], 0, PREFBAR_ST_BIG_GOOD, "55"), "55 fps is the healthy boundary");

    sens.cpu_avg = 75.0; sens.cpu_temp = 80;
    n = build_rows(&cfg, &rep, &sens, rows);
    CHECK(row_is(rows[3], PREFBAR_ST_CPU, "CPU", W, "75%") && row_is(rows[4], PREFBAR_ST_CPU, "CPU", W, "80C"),
          "busy and warm CPU is a warning");
    sens.cpu_avg = 97.0; sens.cpu_temp = 92; sens.soc_temp = 91;
    n = build_rows(&cfg, &rep, &sens, rows);
    CHECK(row_is(rows[3], PREFBAR_ST_CPU, "CPU", H, "97%") && row_is(rows[4], PREFBAR_ST_CPU, "CPU", H, "92C") &&
              row_is(rows[6], PREFBAR_ST_GPU, "GPU", H, "91C"),
          "overloaded and hot readings are critical");

    sens.ram_used_mb = 11500; sens.vram_pct = 75.0; sens.fan = 95; sens.m2_temp = 60;
    n = build_rows(&cfg, &rep, &sens, rows);
    CHECK(row_is(rows[8], PREFBAR_ST_MEM, "RAM", H, "11.2/11.7G") && row_is(rows[9], PREFBAR_ST_MEM, "VRAM", W, "75%") &&
              row_is(rows[10], PREFBAR_ST_SYS, "FAN", H, "95%") && row_is(rows[12], PREFBAR_ST_SYS, "M.2", W, "60C"),
          "memory, fan and SSD use their own bands");
    sens.m2_temp = 41;

    /* idle: no colour judgement on a frame rate that does not exist */
    rep.idle = 1;
    n = build_rows(&cfg, &rep, &sens, rows);
    CHECK(tcell_is(rows[0], 0, PREFBAR_ST_BIG_VALUE, "--") && row_is(rows[1], PREFBAR_ST_FRAME, "FT", V, "--"),
          "idle frame rate is neutral");
    rep.idle = 0;

    /* FPS off: the list simply starts at the next reading */
    cfg.show_fps = 0;
    n = build_rows(&cfg, &rep, &sens, rows);
    CHECK(n == 12 && row_is(rows[0], PREFBAR_ST_FRAME, "FT", V, "16.6ms"), "list without FPS");
    cfg.show_fps = 1;

    /* debug rows stay readable: one dim cell */
    cfg.ov_mode = 1;
    for (int i = 0; i < NCORES; ++i) { sens.core_ok[i] = 1; sens.core[i] = 10.0f + i; }
    n = build_rows(&cfg, &rep, &sens, rows);
    CHECK(tcells(rows[n - 1]) == 1 && rows[n - 1][0] == PREFBAR_ST_LABEL &&
              strncmp(rows[n - 1] + 1, "cores:", 6) == 0,
          "debug rows are a single label-styled cell in table layouts");
    cfg.ov_mode = 0;

    /* nothing may overflow a row or smuggle in other control characters */
    for (int i = 0; i < n; ++i)
        for (const char *c = rows[i]; *c; ++c) {
            const unsigned char u = (unsigned char)*c;
            CHECK((u >= 0x20 && u <= 0x7e) || u == PREFBAR_CELL_SEP || prefbar_is_style_byte(u),
                  "row %d contains an unexpected byte 0x%02x", i, u);
        }
}

static void test_table_layout_reaches_the_wire(void)
{
    config_t cfg; report_t rep; sensors_t sens;
    char rows[PREFBAR_ROWS][PREFBAR_ROW_LEN];
    table_fixture(&cfg, &rep, &sens, 1);
    cfg.overlay = 1;
    cfg.overlay_horizontal = 1;   /* must be ignored: the PC card is vertical */
    cfg.overlay_spacing = PREFBAR_SPACING_LOOSE;
    int n = build_rows(&cfg, &rep, &sens, rows);

    int rx = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(PREFBAR_WIRE_PORT);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (rx < 0 || bind(rx, (struct sockaddr *)&a, sizeof a) != 0) {
        printf("  (skipped wire check: cannot bind loopback port %u)\n", (unsigned)PREFBAR_WIRE_PORT);
        if (rx >= 0) close(rx);
        return;
    }
    overlay_send(&cfg, rows, n);
    prefbar_wire_t p;
    struct timeval tv = {1, 0};
    setsockopt(rx, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    ssize_t got = recv(rx, &p, sizeof p, 0);
    CHECK(got == (ssize_t)sizeof p && prefbar_wire_valid(&p, (size_t)got),
          "a PC card packet must pass wire validation even with horizontal requested");
    CHECK(p.layout == PREFBAR_LAYOUT_PC && p.spacing == PREFBAR_SPACING_LOOSE &&
              !(p.flags & PREFBAR_WIRE_FLAG_HORIZONTAL),
          "layout and spacing travel to the renderer; horizontal is dropped for table layouts");
    CHECK(p.text[0][0] == PREFBAR_ST_BIG_GOOD, "style bytes survive the wire");

    cfg.overlay_format = PREFBAR_OVERLAY_FORMAT_COMPACT;
    n = build_rows(&cfg, &rep, &sens, rows);
    overlay_send(&cfg, rows, n);
    got = recv(rx, &p, sizeof p, 0);
    CHECK(got == (ssize_t)sizeof p && prefbar_wire_valid(&p, (size_t)got) &&
              p.layout == PREFBAR_LAYOUT_TEXT && (p.flags & PREFBAR_WIRE_FLAG_HORIZONTAL),
          "text layouts still send horizontal bars");
    close(rx);
}

static void test_clock_sensor_and_row(void)
{
    reset("show_cpu_clock=1\nshow_gpu_clock=1\n");
    config_t cfg;
    CHECK(load_config(&cfg) == 1, "clock config should load");
    cfg.overlay_format = PREFBAR_OVERLAY_FORMAT_CLASSIC;

    sensors_t sens;
    cpuu_t cpuu = {0};
    sensors_read(&sens, &cpuu, now_ns());
    CHECK(sens.have_cpu_clock && sens.cpu_clock_mhz == 3500,
          "simulated CPU frequency should convert to 3500 MHz");
    CHECK(sens.have_gpu_clock && sens.gpu_clock_mhz == 2150,
          "SoC clock domain 20 should provide GPU GFXCLK in MHz");
    CHECK(sens.have_soc_temp && sens.soc_temp >= 55,
          "SoC sensor 0 should be exposed as SoC sensor temperature");

    cfg.sensors = 1;
    cfg.show_fps = 0;
    cfg.show_frametime = 0;
    cfg.show_1percent_low = 0;
    cfg.show_cpu_usage = 0;
    cfg.show_cpu_temp = 0;
    cfg.show_cpu_clock = 1;
    cfg.show_gpu_clock = 1;
    cfg.show_gpu_temp = 1;
    cfg.show_m2_temp = 0;
    cfg.show_fan_duty = 0;
    cfg.show_ram = 0;
    cfg.show_vram = 0;
    cfg.show_power = 0;
    report_t report = {0};
    char rows[PREFBAR_ROWS][PREFBAR_ROW_LEN];
    int n = build_rows(&cfg, &report, &sens, rows);
    CHECK(n == 3 && strstr(rows[0], "3500MHz") &&
              strstr(rows[1], "GPU 2150MHz") && strstr(rows[2], "GPU 55C"),
          "CPU clock, GPU clock, and default GPU temperature label should be independent rows (n=%d)", n);

    char sensor_text[256];
    format_sensors(&sens, cfg.gpu_temp_label_soc, cfg.m2_temp_label_ssd, sensor_text, sizeof sensor_text);
    CHECK(strstr(sensor_text, "GPU 55C 2150MHz"),
          "human-readable status should use the GPU label by default: '%s'", sensor_text);
    cfg.gpu_temp_label_soc = 1;
    n = build_rows(&cfg, &report, &sens, rows);
    format_sensors(&sens, cfg.gpu_temp_label_soc, cfg.m2_temp_label_ssd, sensor_text, sizeof sensor_text);
    CHECK(n == 3 && strstr(rows[2], "SoC 55C") &&
              strstr(sensor_text, "GPU 2150MHz | SoC 55C"),
          "SoC label option should apply to both overlay and status text");

    char kv[1024];
    format_kv(&report, &sens, kv, sizeof kv);
    CHECK(strstr(kv, "cpu_clock_mhz=3500\n") &&
              strstr(kv, "gpu_clock_mhz=2150\n") &&
              strstr(kv, "gpu_temp_c=55\n") &&
              strstr(kv, "soc_temp_c=55\n"),
          "status.kv should expose new keys and retain the legacy temperature key");
}

static void test_m2_sensor_and_row(void)
{
    reset("show_m2_temp=0\nm2_temp_label=ssd\n");
    config_t cfg;
    CHECK(load_config(&cfg) == 1 && cfg.show_m2_temp == 0 && cfg.m2_temp_label_ssd == 1,
          "M.2 visibility and SSD label should parse from config");
    reset(NULL);
    ensure_default_config_file();
    CHECK(load_config(&cfg) == 1, "default M.2 config should load");
    CHECK(cfg.show_m2_temp == 1 && cfg.m2_temp_label_ssd == 0,
          "M.2 temperature should be enabled and use the M.2 label by default");
    sensors_t sens;
    cpuu_t cpuu = {0};
    sensors_read(&sens, &cpuu, now_ns());
    CHECK(sens.m2_temp_api_present && sens.have_m2_temp && sens.m2_temp >= 20 && sens.m2_temp <= 130,
          "SoC channel 2 should provide a plausible M.2 expansion-drive temperature");
    cfg.overlay_format = PREFBAR_OVERLAY_FORMAT_CLASSIC;
    cfg.show_fps = cfg.show_frametime = cfg.show_1percent_low = 0;
    cfg.show_cpu_usage = cfg.show_cpu_temp = cfg.show_cpu_clock = 0;
    cfg.show_gpu_temp = cfg.show_gpu_clock = cfg.show_fan_duty = 0;
    cfg.show_ram = cfg.show_vram = cfg.show_power = 0;
    report_t report = {0};
    char rows[PREFBAR_ROWS][PREFBAR_ROW_LEN];
    int n = build_rows(&cfg, &report, &sens, rows);
    CHECK(n == 1 && strncmp(rows[0], "M.2 ", 4) == 0,
          "classic overlay should show M.2 temperature as its own row");
    cfg.overlay_format = PREFBAR_OVERLAY_FORMAT_COMPACT;
    n = build_rows(&cfg, &report, &sens, rows);
    CHECK(n == 1 && strncmp(rows[0], "SYS: M.2 ", 9) == 0,
          "compact overlay should include the M.2 reading in the system row");
    cfg.overlay_format = PREFBAR_OVERLAY_FORMAT_CLASSIC;
    char status[512];
    format_sensors(&sens, cfg.gpu_temp_label_soc, cfg.m2_temp_label_ssd, status, sizeof status);
    CHECK(strstr(status, "M.2 ") != NULL, "status text should use the default M.2 label");
    char kv[1024];
    format_kv(&report, &sens, kv, sizeof kv);
    CHECK(strstr(kv, "m2_temp_available=1\n") && strstr(kv, "m2_temp_c="),
          "status.kv should expose M.2 temperature and availability");
    cfg.m2_temp_label_ssd = 1;
    n = build_rows(&cfg, &report, &sens, rows);
    format_sensors(&sens, cfg.gpu_temp_label_soc, cfg.m2_temp_label_ssd, status, sizeof status);
    CHECK(n == 1 && strncmp(rows[0], "SSD ", 4) == 0 && strstr(status, "SSD "),
          "SSD label option should apply to overlay and status text");
    g_sim_m2_temp_rc = -1;
    sensors_read(&sens, &cpuu, now_ns());
    CHECK(sens.m2_temp_api_present && !sens.have_m2_temp,
          "failed channel-2 read should be marked unavailable");
    cfg.m2_temp_label_ssd = 0;
    n = build_rows(&cfg, &report, &sens, rows);
    CHECK(n == 1 && strcmp(rows[0], "M.2 N/A") == 0,
          "unavailable M.2 reading should show N/A");
    g_sim_m2_temp_rc = 0;
    g_sim_m2_temp_value = 10;
    sensors_read(&sens, &cpuu, now_ns());
    CHECK(!sens.have_m2_temp && sens.m2_temp_api_present,
          "implausible channel-2 temperatures should be rejected");
    n = build_rows(&cfg, &report, &sens, rows);
    CHECK(n == 1 && strcmp(rows[0], "M.2 N/A") == 0,
          "rejected readings should use the same N/A presentation");
    cfg.show_m2_temp = 0;
    n = build_rows(&cfg, &report, &sens, rows);
    CHECK(n == 1 && rows[0][0] == 0,
          "disabling the M.2 metric should remove its row");
}

static void test_power_sensor_and_row(void)
{
    reset("show_power=1\noverlay_horizontal=1\n");
    config_t cfg;
    CHECK(load_config(&cfg) == 1, "power config should load");
    CHECK(cfg.show_power == 1, "show_power should be enabled by config");
    CHECK(cfg.overlay_horizontal == 1, "overlay_horizontal should parse as enabled");
    CHECK(cfg.overlay_horizontal_align == PREFBAR_HORIZONTAL_ALIGN_CENTER,
          "horizontal alignment should default to center");

    sensors_t sens;
    cpuu_t cpuu = {0};
    sensors_read(&sens, &cpuu, now_ns());
    CHECK(sens.have_power == 1, "simulated SoC power API should provide a sample");
    CHECK(sens.power_w > 100.0f && sens.power_w < 300.0f,
          "power should be converted from milliwatts to watts (got %.2f W)", sens.power_w);

    config_defaults(&cfg);
    cfg.sensors = 1;
    cfg.show_fps = 0;
    cfg.show_frametime = 0;
    cfg.show_1percent_low = 0;
    cfg.show_cpu_usage = 0;
    cfg.show_cpu_temp = 0;
    cfg.show_cpu_clock = 0;
    cfg.show_gpu_temp = 0;
    cfg.show_gpu_clock = 0;
    cfg.show_fan_duty = 0;
    cfg.show_ram = 0;
    cfg.show_vram = 0;
    cfg.show_power = 1;
    cfg.show_m2_temp = 0;
    cfg.overlay_format = PREFBAR_OVERLAY_FORMAT_CLASSIC;
    report_t report = {0};
    char rows[PREFBAR_ROWS][PREFBAR_ROW_LEN];
    int n = build_rows(&cfg, &report, &sens, rows);
    CHECK(n == 1 && strncmp(rows[0], "PWR ", 4) == 0 && strstr(rows[0], "W") != NULL,
          "PWR should remain independently controllable (n=%d, row='%s')", n, rows[0]);

    cfg.show_power = 0;
    n = build_rows(&cfg, &report, &sens, rows);
    CHECK(n == 1 && rows[0][0] == '\0', "disabled PWR should not leave a row");

    config_defaults(&cfg);
    cfg.overlay_format = PREFBAR_OVERLAY_FORMAT_CLASSIC;
    cfg.sensors = 1;
    cfg.ov_mode = 1;
    report.fps = 60.0;
    report.avg_ms = 16.7;
    report.low1_fps = 58.0;
    sens.have_cpu = 1;
    sens.cpu_avg = 30.0f;
    sens.have_cpu_temp = 1;
    sens.cpu_temp = 60;
    sens.have_cpu_clock = 1;
    sens.cpu_clock_mhz = 3500;
    sens.have_gpu_clock = 1;
    sens.gpu_clock_mhz = 2150;
    sens.have_soc_temp = 1;
    sens.soc_temp = 55;
    sens.have_fan = 1;
    sens.fan = 23;
    sens.have_ram = 1;
    sens.ram_used_mb = 2048;
    sens.ram_total_mb = 6144;
    sens.have_vram = 1;
    sens.vram_pct = 25.0f;
    sens.have_power = 1;
    sens.power_w = 150.0f;
    sens.have_m2_temp = 1;
    sens.m2_temp = 42;
    sens.m2_temp_api_present = 1;
    sens.dbg_have = 1;
    for (int i = 0; i < NCORES; ++i) {
        sens.core_ok[i] = 1;
        sens.core[i] = 30.0f;
        sens.dbg_ratio[i] = 0.5f;
    }
    n = build_rows(&cfg, &report, &sens, rows);
    CHECK(n == PREFBAR_ROWS,
          "all 13 independent metrics plus two diagnostics should fit (%d/%d)", n, PREFBAR_ROWS);
}

static void test_reload_config_preserves_last_good(void)
{
    reset("show_fps=1\ndebug_notify=1\n");
    config_t active;
    CHECK(load_config(&active) == 1, "initial config should load");
    apply_debug_config(&active);
    CHECK(active.show_fps == 1 && active.debug_notify == 1,
          "initial config values should be loaded");

    FILE *f = fopen(PREFBAR_CONFIG_PATH, "w");
    CHECK(f != NULL, "open replacement config");
    if (f) {
        fputs("show_fps=0\ndebug_notify=4\noverlay_font=32\n", f);
        fclose(f);
    }
    CHECK(reload_config(&active) == 1, "valid game-entry config reload should succeed");
    CHECK(active.show_fps == 0 && active.debug_notify == 4 && active.ov_font == 32,
          "reload should apply values from one new config snapshot");
    CHECK(g_dbg.notify_level == 4, "debug notification threshold should reload too");

    const int old_show_fps = active.show_fps;
    const int old_font = active.ov_font;
    CHECK(unlink(PREFBAR_CONFIG_PATH) == 0, "remove config to simulate read failure");
    CHECK(reload_config(&active) == 0, "missing config should reject reload");
    CHECK(active.show_fps == old_show_fps && active.ov_font == old_font,
          "failed reload must preserve the last known-good settings");
}

static void test_threads(void)
{
    reset("debug_notify=4\n");
    pthread_t th[4];
    for (int i = 0; i < 4; i++)
        pthread_create(&th[i], NULL, hammer, (void *)(intptr_t)i);
    for (int i = 0; i < 4; i++)
        pthread_join(th[i], NULL);
    CHECK(g_sim_toasts <= DBG_MAX_TOASTS, "4 threads: toast cap violated (%d)", g_sim_toasts);
    CHECK(g_sim_toasts > 0, "4 threads: expected some toasts");
    CHECK(g_dbg.nslots <= DBG_MAX_KEYS, "4 threads: key table overflow (%d)", g_dbg.nslots);
    long a = file_size(DATA_DIR "/debug.log");
    CHECK(a >= 0 && a <= DBG_LOG_MAX + 4096, "4 threads: log unbounded (%ld)", a);
}

static void test_single_instance(void)
{
    reset("debug_notify=0\n");
    int lock = prefbar_acquire_lock();
    CHECK(lock >= 0, "first instance must acquire the lock");
    if (lock < 0)
        return;
    CHECK(prefbar_telemetry_embedded_start() != 0,
          "duplicate embedded startup must fail synchronously");
    close(lock);
    lock = prefbar_acquire_lock();
    CHECK(lock >= 0, "lock must be available after its owner releases it");
    if (lock >= 0)
        close(lock);
}

int main(void)
{
    (void)!freopen("/dev/null", "w", stderr); /* silence simulated toasts */
    test_stats_update_after_sampler_stall();
    test_cooldown();
    test_levels();
    test_notification_switches();
    test_config_file_and_values();
    test_config_header_upgrades_any_release();
    test_duplicate_migration_cleanup();
    test_horizontal_spacing_config();
    test_horizontal_align_config();
    test_compact_overlay_rows();
    test_overlay_format_and_compact_groups();
    test_table_config_tokens();
    test_grid_rows();
    test_pc_rows_are_colour_coded();
    test_table_layout_reaches_the_wire();
    test_clock_sensor_and_row();
    test_m2_sensor_and_row();
    test_power_sensor_and_row();
    test_reload_config_preserves_last_good();
    test_toast_cap();
    test_rotation();
    test_guards();
    test_threads();
    test_single_instance();
    printf(g_fail ? "prefbar debug selftest: %d FAILED\n" : "prefbar debug selftest: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
