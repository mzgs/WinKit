#include "repair_model.h"
#include "repair_service.h"
#include "repair_page.h"
#include "winkit_common.h"
#include <cui/cui.h>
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

static void test_repair_catalog(void) {
    size_t n = repair_task_count();
    CHECK(n == REPAIR_TASK_COUNT);
    CHECK(n >= 9);
    CHECK(repair_task_get(n) == NULL);

    for (size_t i = 0; i < n; ++i) {
        const repair_task_def *d = repair_task_get(i);
        CHECK(d != NULL);
        CHECK(d->id == (repair_task_id)i);
        CHECK(d->slug && d->slug[0]);
        CHECK(d->name && d->name[0]);
        CHECK(d->description && d->description[0]);
        CHECK(d->command_preview && d->command_preview[0]);
        CHECK(d->duration_hint && d->duration_hint[0]);
        CHECK(repair_task_find(d->slug) == (int)i);
        for (size_t j = i + 1; j < n; ++j) {
            CHECK(!winkit_str_eq_ci(d->slug, repair_task_get(j)->slug));
        }
    }

    CHECK(repair_task_find("sfc_scannow") == REPAIR_TASK_SFC_SCANNOW);
    CHECK(repair_task_find("dism_restore") == REPAIR_TASK_DISM_RESTORE);
    CHECK(repair_task_find("wu_reset") == REPAIR_TASK_WU_RESET);
    CHECK(repair_task_find("net_stack_reset") == REPAIR_TASK_NET_STACK_RESET);
    CHECK(repair_task_find("icon_thumb_cache") == REPAIR_TASK_ICON_THUMB_CACHE);
    CHECK(repair_task_find("print_spooler_reset") == REPAIR_TASK_PRINT_SPOOLER);
    CHECK(repair_task_find("store_cache_reset") == REPAIR_TASK_STORE_CACHE);
    CHECK(repair_task_find("time_sync") == REPAIR_TASK_TIME_SYNC);
    CHECK(repair_task_find("chkdsk_check") == REPAIR_TASK_CHKDSK_CHECK);
    CHECK(repair_task_find("nonexistent") == -1);
    CHECK(n >= 14);

    /* Category metadata */
    for (int cat = 0; cat < REPAIR_CAT_COUNT; ++cat) {
        const char *lbl = repair_category_label((repair_category)cat);
        const char *ic = repair_category_icon((repair_category)cat);
        CHECK(lbl != NULL && lbl[0] != '\0');
        CHECK(ic != NULL && ic[0] != '\0');
    }
    CHECK(strcmp(repair_category_label(REPAIR_CAT_SHELL), "Shell & System") == 0);

    /* Safety flags */
    CHECK(repair_task_get(REPAIR_TASK_SFC_SCANNOW)->needs_admin);
    CHECK(repair_task_get(REPAIR_TASK_DISM_RESTORE)->needs_admin);
    CHECK(repair_task_get(REPAIR_TASK_WU_RESET)->needs_admin);
    CHECK(repair_task_get(REPAIR_TASK_WU_RESET)->needs_confirm);
    CHECK(repair_task_get(REPAIR_TASK_NET_STACK_RESET)->needs_admin);
    CHECK(repair_task_get(REPAIR_TASK_NET_STACK_RESET)->needs_confirm);
    CHECK(repair_task_get(REPAIR_TASK_NET_STACK_RESET)->recommends_reboot);
    CHECK(!repair_task_get(REPAIR_TASK_NET_FLUSH_DNS)->needs_admin);

    /* New task safety & metadata checks */
    CHECK(!repair_task_get(REPAIR_TASK_ICON_THUMB_CACHE)->needs_admin);
    CHECK(repair_task_get(REPAIR_TASK_ICON_THUMB_CACHE)->category == REPAIR_CAT_SHELL);
    CHECK(repair_task_get(REPAIR_TASK_PRINT_SPOOLER)->needs_admin);
    CHECK(repair_task_get(REPAIR_TASK_PRINT_SPOOLER)->needs_confirm);
    CHECK(!repair_task_get(REPAIR_TASK_STORE_CACHE)->needs_admin);
    CHECK(repair_task_get(REPAIR_TASK_TIME_SYNC)->needs_admin);
    CHECK(repair_task_get(REPAIR_TASK_CHKDSK_CHECK)->needs_admin);
    CHECK(repair_task_get(REPAIR_TASK_CHKDSK_CHECK)->category == REPAIR_CAT_INTEGRITY);
    CHECK(!repair_task_get(REPAIR_TASK_CHKDSK_CHECK)->recommends_reboot);
    CHECK(strstr(repair_task_get(REPAIR_TASK_CHKDSK_CHECK)->command_preview, "/f") == NULL);
}

static void test_timestamp_and_rp_json(void) {
    char buf[64];
    CHECK(repair_format_timestamp("20261218073512.000000-000", buf, sizeof buf));
    CHECK(strcmp(buf, "2026-12-18 07:35") == 0);

    CHECK(repair_format_timestamp("2026-12-18T14:05:33Z", buf, sizeof buf));
    CHECK(strcmp(buf, "2026-12-18 14:05") == 0);

    CHECK(repair_format_timestamp("/Date(1734507300000)/", buf, sizeof buf));
    CHECK(strlen(buf) == 16 && buf[4] == '-' && buf[7] == '-' && buf[10] == ' ' && buf[13] == ':');

    /* Parse empty & empty array */
    repair_restore_point_list list;
    repair_rp_list_init(&list);
    CHECK(repair_parse_restore_points_json("", &list));
    CHECK(list.count == 0);
    CHECK(repair_parse_restore_points_json("[]", &list));
    CHECK(list.count == 0);

    /* Single object (PowerShell ConvertTo-Json omits brackets for 1 item) */
    const char *single_json =
        "\xEF\xBB\xBF{\"SequenceNumber\":14,\"Description\":\"WinKit System Tweaks\","
        "\"CreationTime\":\"20261215101500.000000-000\",\"RestorePointType\":12,\"EventType\":100}";
    CHECK(repair_parse_restore_points_json(single_json, &list));
    CHECK(list.count == 1);
    CHECK(list.items[0].sequence_number == 14);
    CHECK(strcmp(list.items[0].description, "WinKit System Tweaks") == 0);
    CHECK(strcmp(list.items[0].created_display, "2026-12-15 10:15") == 0);
    CHECK(strcmp(repair_rp_type_label(list.items[0].restore_point_type), "Modify Settings") == 0);

    /* Multiple objects sorted newest-first by SequenceNumber */
    const char *multi_json =
        "["
        "{\"SequenceNumber\":5,\"Description\":\"Older Point\",\"CreationTime\":\"20261201080000.000000-000\",\"RestorePointType\":0,\"EventType\":100},"
        "{\"SequenceNumber\":22,\"Description\":\"Driver Install\",\"CreationTime\":\"20261218070000.000000-000\",\"RestorePointType\":10,\"EventType\":100},"
        "{\"SequenceNumber\":11,\"Description\":\"Windows Update\",\"CreationTime\":\"20261210123000.000000-000\",\"RestorePointType\":16,\"EventType\":100}"
        "]";
    CHECK(repair_parse_restore_points_json(multi_json, &list));
    CHECK(list.count == 3);
    CHECK(list.items[0].sequence_number == 22);
    CHECK(list.items[1].sequence_number == 11);
    CHECK(list.items[2].sequence_number == 5);
    CHECK(strcmp(repair_rp_type_label(list.items[0].restore_point_type), "Device Driver") == 0);
    CHECK(strcmp(repair_rp_type_label(list.items[1].restore_point_type), "Windows Update") == 0);

    CHECK(!repair_parse_restore_points_json("{broken json", &list));
    repair_rp_list_free(&list);
}

static void test_shadow_storage_parser(void) {
    const char *sample =
        "vssadmin 1.1 - Volume Shadow Copy Service administrative command-line tool\n"
        "Shadow Copy Storage association\n"
        "   For volume: (C:)\\\\?\\Volume{abc}\\\n"
        "   Shadow Copy Storage volume: (C:)\\\\?\\Volume{abc}\\\n"
        "   Used Shadow Copy Storage space: 3.12 GB (1%)\n"
        "   Allocated Shadow Copy Storage space: 3.40 GB (1%)\n"
        "   Maximum Shadow Copy Storage space: 15.00 GB (3%)\n";

    repair_protection_info info;
    memset(&info, 0, sizeof info);
    CHECK(repair_parse_shadow_storage(sample, &info));
    CHECK(info.queried);
    CHECK(info.has_shadow_storage);
    CHECK(strcmp(info.used_text, "3.12 GB (1%)") == 0);
    CHECK(strcmp(info.allocated_text, "3.40 GB (1%)") == 0);
    CHECK(strcmp(info.max_text, "15.00 GB (3%)") == 0);
}

static void test_process_output_decoder(void) {
    /* UTF-16LE without BOM (as emitted by sfc.exe /scannow) */
    const wchar_t *wmsg = L"Beginning system scan.\r\nVerification 100% complete.\r";
    size_t wbytes = wcslen(wmsg) * sizeof(wchar_t);
    char out[256];
    size_t got = repair_decode_process_output((const uint8_t *)wmsg, wbytes, out, sizeof out);
    CHECK(got > 0);
    CHECK(strstr(out, "Beginning system scan.\nVerification 100% complete.") != NULL);

    /* UTF-16LE with BOM */
    uint8_t with_bom[14] = { 0xFF, 0xFE, 'S', 0, 'F', 0, 'C', 0, ' ', 0, 'O', 0, 'K', 0 };
    got = repair_decode_process_output(with_bom, sizeof with_bom, out, sizeof out);
    CHECK(strcmp(out, "SFC OK") == 0);

    /* Standard UTF-8 with DISM progress \r normalization */
    const char *dism = "[=== 20.0% ===]\r[=== 100.0% ===]\r\nThe restore operation completed successfully.\r\n";
    got = repair_decode_process_output((const uint8_t *)dism, strlen(dism), out, sizeof out);
    CHECK(got > 0);
    CHECK(strstr(out, "[=== 20.0% ===]\n[=== 100.0% ===]\nThe restore operation completed successfully.\n") != NULL);
}

static void test_repair_page_headless_render(void) {
    repair_page_state page;
    repair_page_init(&page, true);

    /* Seed sample restore points & simulate admin view for UI rendering coverage */
    page.status.is_admin = true;
    page.status.rp_loaded = true;
    repair_restore_point rp = {
        .sequence_number = 42,
        .description = "WinKit Pre-Tweak Snapshot",
        .created_display = "2026-12-18 07:30",
        .restore_point_type = 12,
    };
    repair_rp_list_push(&page.restore_points, &rp);
    page.drawer_open = true;

    cui_ctx *ui = cui_create(NULL);
    CHECK(ui != NULL);
    cui_set_reduced_motion(ui, true);

    static const float widths[] = { 1024.0f, 520.0f };
    static const cui_theme_mode themes[] = { CUI_THEME_LIGHT, CUI_THEME_DARK };
    for (int t = 0; t < 2; ++t) {
        cui_set_theme(ui, themes[t]);
        for (int w = 0; w < 2; ++w) {
            cui_set_viewport(ui, widths[w], 720.0f, 1.0f);
            for (int tab = 0; tab < REPAIR_TAB_COUNT; ++tab) {
                page.active_tab = tab;
                cui_begin_frame(ui, 1.0f / 60.0f);
                repair_page_draw(&page, ui, NULL, widths[w] < 640.0f);
                cui_end_frame(ui);
            }
        }
    }

    cui_destroy(ui);
    repair_page_shutdown(&page);
}

int main(void) {
    test_repair_catalog();
    test_timestamp_and_rp_json();
    test_shadow_storage_parser();
    test_process_output_decoder();
    test_repair_page_headless_render();
    if (failures > 0) {
        fprintf(stderr, "repair_tests: %d failure(s)\n", failures);
        return 1;
    }
    puts("All repair tests passed.");
    return 0;
}
