#include "tweak_model.h"
#include "tweak_service.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        ++failures; \
    } \
} while (0)

static void test_catalog_integrity(void) {
    size_t n = tweak_catalog_count();
    CHECK(n >= 70 && n <= TWEAK_MAX_ITEMS);

    size_t cat_counts[TWEAK_CAT_COUNT] = { 0 };
    size_t preset_rec = 0, preset_gaming = 0, preset_minimal = 0, preset_privacy = 0;
    size_t svc_ops = 0, fsutil_ops = 0, task_ops = 0;

    for (size_t i = 0; i < n; ++i) {
        const tweak_def *d = tweak_catalog_get(i);
        CHECK(d != NULL);
        CHECK(d->id && d->id[0]);
        CHECK(d->name && d->name[0]);
        CHECK(d->description && d->description[0]);
        CHECK(d->category >= 0 && d->category < TWEAK_CAT_COUNT);
        CHECK(d->ops != NULL && d->op_count > 0);
        CHECK(tweak_catalog_find(d->id) == (int)i);

        cat_counts[d->category]++;
        if (d->presets & TWEAK_PRESET_RECOMMENDED) preset_rec++;
        if (d->presets & TWEAK_PRESET_GAMING) preset_gaming++;
        if (d->presets & TWEAK_PRESET_MINIMAL) preset_minimal++;
        if (d->presets & TWEAK_PRESET_PRIVACY) preset_privacy++;

        /* Verify all HKLM / Service / fsutil tweaks are marked needs_admin */
        for (size_t k = 0; k < d->op_count; ++k) {
            const tweak_op *op = &d->ops[k];
            CHECK(op->subkey && op->subkey[0]);
            if (op->kind == TWEAK_OP_SERVICE_START) {
                svc_ops++;
                CHECK(d->needs_admin);
            } else if (op->kind == TWEAK_OP_FSUTIL_LAST_ACCESS) {
                fsutil_ops++;
                CHECK(d->needs_admin);
            } else if (op->kind == TWEAK_OP_TELEMETRY_TASKS) {
                task_ops++;
                CHECK(d->needs_admin);
            } else if (op->kind != TWEAK_OP_POWER_HIGH_PERF && op->hive == TWEAK_HIVE_HKLM) {
                CHECK(d->needs_admin);
            }
            char buf[320];
            tweak_format_op_summary(op, true, buf, sizeof buf);
            CHECK(buf[0] != '\0');
            if (op->kind == TWEAK_OP_SERVICE_START) {
                CHECK(strstr(buf, "Service \"") != NULL);
            }
            tweak_format_op_summary(op, false, buf, sizeof buf);
            CHECK(buf[0] != '\0');
        }

        /* Unique IDs */
        for (size_t j = i + 1; j < n; ++j) {
            CHECK(!tweak_str_eq_ci(d->id, tweak_catalog_get(j)->id));
        }
    }

    for (int c = 0; c < TWEAK_CAT_COUNT; ++c) {
        CHECK(cat_counts[c] > 0);
    }
    CHECK(preset_rec >= 12);
    CHECK(preset_gaming >= 12);
    CHECK(preset_minimal >= 10);
    CHECK(preset_privacy >= 12);
    CHECK(svc_ops >= 9);
    CHECK(fsutil_ops >= 1);
    CHECK(task_ops == 1);
    CHECK(cat_counts[TWEAK_CAT_AI] >= 6);

    /* Telemetry scheduled tasks table */
    size_t tn = tweak_telemetry_task_count();
    CHECK(tn == 8);
    for (size_t i = 0; i < tn; ++i) {
        const tweak_sched_task *t = tweak_telemetry_task_get(i);
        CHECK(t != NULL && t->task_path && t->task_path[0] && t->task_name && t->task_name[0]);
    }
    CHECK(tweak_telemetry_task_get(tn) == NULL);

    /* Legacy profile ID alias for hide_copilot_button -> disable_copilot */
    CHECK(tweak_catalog_find("hide_copilot_button") == tweak_catalog_find("disable_copilot"));
    CHECK(tweak_catalog_find("disable_copilot") >= 0);

    /* Key optimizer & Win11Debloat tweaks exist with expected safety ratings */
    const char *must_exist[] = {
        "disable_telemetry_services",
        "disable_telemetry_tasks",
        "disable_consumer_ads",
        "disable_error_reporting",
        "disable_copilot",
        "disable_recall",
        "disable_ai_svc",
        "disable_edge_ai",
        "disable_paint_ai",
        "disable_notepad_ai",
        "disable_edge_telemetry",
        "disable_chrome_telemetry",
        "disable_firefox_telemetry",
        "enable_long_paths",
        "disable_ntfs_timestamp",
        "enable_periodic_reg_backup",
        "mmcss_gaming_priority",
        "disable_gamedvr_capture",
        "exclude_drivers_wu",
        "disable_smbv1",
        "enable_utc_time",
        "disable_modern_standby",
    };
    for (size_t i = 0; i < sizeof must_exist / sizeof must_exist[0]; ++i) {
        CHECK(tweak_catalog_find(must_exist[i]) >= 0);
    }

    /* High-impact / security-tradeoff tweaks stay Advanced & out of Recommended preset */
    const char *adv_only[] = {
        "disable_vbs",
        "disable_location_tracking",
        "disable_modern_standby",
        "disable_auto_updates_notify",
        "disable_superfetch",
        "disable_search_indexing",
    };
    for (size_t i = 0; i < sizeof adv_only / sizeof adv_only[0]; ++i) {
        int idx = tweak_catalog_find(adv_only[i]);
        CHECK(idx >= 0);
        if (idx >= 0) {
            const tweak_def *d = tweak_catalog_get((size_t)idx);
            CHECK(d->risk == TWEAK_RISK_ADVANCED);
            CHECK((d->presets & TWEAK_PRESET_RECOMMENDED) == 0);
        }
    }
}

static void test_state_eval_and_profile_roundtrip(void) {
    CHECK(tweak_eval_state(0, 0) == TWEAK_STATE_UNKNOWN);
    CHECK(tweak_eval_state(0, 3) == TWEAK_STATE_DEFAULT);
    CHECK(tweak_eval_state(1, 3) == TWEAK_STATE_PARTIAL);
    CHECK(tweak_eval_state(2, 3) == TWEAK_STATE_PARTIAL);
    CHECK(tweak_eval_state(3, 3) == TWEAK_STATE_APPLIED);

    size_t n = tweak_catalog_count();
    bool desired[TWEAK_MAX_ITEMS] = { 0 };
    int idx_ext = tweak_catalog_find("show_file_extensions");
    int idx_gam = tweak_catalog_find("enable_game_mode");
    int idx_ctx = tweak_catalog_find("classic_context_menu");
    CHECK(idx_ext >= 0 && idx_gam >= 0 && idx_ctx >= 0);

    desired[idx_ext] = true;
    desired[idx_gam] = true;
    desired[idx_ctx] = true;

    char *json = tweak_profile_to_json(desired, n);
    CHECK(json != NULL);
    CHECK(strstr(json, "\"show_file_extensions\": true") != NULL);
    CHECK(strstr(json, "\"enable_game_mode\": true") != NULL);

    bool loaded[TWEAK_MAX_ITEMS] = { 0 };
    size_t matched = 0;
    CHECK(tweak_profile_from_json(json, loaded, n, &matched));
    CHECK(matched == n);
    CHECK(loaded[idx_ext] == true);
    CHECK(loaded[idx_gam] == true);
    CHECK(loaded[idx_ctx] == true);
    free(json);

    /* Partial profile with unknown keys safely ignores unknown keys */
    const char *partial = "\xEF\xBB\xBF{\"tweaks\":{\"show_file_extensions\":false,\"future_tweak\":true}}";
    CHECK(tweak_profile_from_json(partial, loaded, n, &matched));
    CHECK(matched == 1);
    CHECK(loaded[idx_ext] == false);
    CHECK(loaded[idx_gam] == true);

    /* Reject malformed JSON */
    CHECK(!tweak_profile_from_json("{invalid", loaded, n, &matched));
}

int main(void) {
    test_catalog_integrity();
    test_state_eval_and_profile_roundtrip();
    if (failures > 0) {
        fprintf(stderr, "%d test(s) failed.\n", failures);
        return 1;
    }
    puts("All tweak tests passed.");
    return 0;
}
