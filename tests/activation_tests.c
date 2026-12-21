#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <windows.h>
#include "activation_model.h"
#include "activation_service.h"
#include "activation_page.h"
#include "winkit_common.h"
#include <cui/cui.h>
#include <process.h>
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

static void test_slmgr_parsers(void) {
    const char *sample_dli =
        "\n"
        "Name: Windows(R), Professional edition\n"
        "Description: Windows(R) Operating System, RETAIL channel\n"
        "Partial Product Key: 3V66T\n"
        "License Status: Licensed\n";

    activation_status_info info;
    memset(&info, 0, sizeof info);
    CHECK(activation_parse_slmgr_dli(sample_dli, &info));
    CHECK(info.queried);
    CHECK(info.found);
    CHECK(info.status == ACTIVATION_LICENSE_LICENSED);
    CHECK(strcmp(info.status_text, "Licensed") == 0);
    CHECK(strcmp(info.product_name, "Windows(R), Professional edition") == 0);
    CHECK(strcmp(info.channel, "RETAIL") == 0);
    CHECK(strcmp(info.partial_key, "3V66T") == 0);

    const char *sample_xpr =
        "\n"
        "Windows(R), Professional edition:\n"
        "    The machine is permanently activated.\n";
    CHECK(activation_parse_slmgr_xpr(sample_xpr, &info));
    CHECK(strcmp(info.expiration_text, "The machine is permanently activated.") == 0);

    /* Ensure /dli preserves previously parsed expiration text */
    CHECK(activation_parse_slmgr_dli(sample_dli, &info));
    CHECK(strcmp(info.expiration_text, "The machine is permanently activated.") == 0);

    const char *sample_notif =
        "Name: Windows(R), Home edition\n"
        "Description: Windows(R) Operating System, OEM_DM channel\n"
        "License Status: Notification\n";
    CHECK(activation_parse_slmgr_dli(sample_notif, &info));
    CHECK(info.status == ACTIVATION_LICENSE_NOTIFICATION);
    CHECK(strcmp(info.channel, "OEM_DM") == 0);

    CHECK(!activation_parse_slmgr_dli("", &info));
    CHECK(!info.found);

    const char *sample_dlv =
        "Software licensing service version: 10.0.19041.6456\n"
        "\n"
        "Name: Windows(R), Professional edition\n"
        "Description: Windows(R) Operating System, RETAIL channel\n"
        "Activation ID: 4de7cb65-cdf1-4de9-8ae8-e3cce27b9f2c\n"
        "Use License URL: https://activation-v2.sls.microsoft.com/test\n"
        "Partial Product Key: 3V66T\n"
        "License Status: Licensed\n"
        "Key Management Service client information:\n"
        "Trusted time: 12/20/2026 4:40:30 PM\n";

    activation_details_info details;
    memset(&info, 0, sizeof info);
    snprintf(info.expiration_text, sizeof info.expiration_text, "The machine is permanently activated.");
    CHECK(activation_parse_slmgr_dlv(sample_dlv, &details, &info));
    CHECK(details.loaded);
    CHECK(details.count == 9);
    CHECK(strcmp(details.entries[0].key, "Software licensing service version") == 0);
    CHECK(strcmp(details.entries[0].value, "10.0.19041.6456") == 0);
    CHECK(strcmp(details.entries[4].key, "Use License URL") == 0);
    CHECK(strcmp(details.entries[4].value, "https://activation-v2.sls.microsoft.com/test") == 0);
    CHECK(strcmp(details.entries[7].key, "Key Management Service client information") == 0);
    CHECK(details.entries[7].value[0] == '\0');
    CHECK(strcmp(details.entries[8].key, "Trusted time") == 0);
    CHECK(strcmp(details.entries[8].value, "12/20/2026 4:40:30 PM") == 0);
    CHECK(strstr(details.raw_text, "Activation ID: 4de7cb65-cdf1-4de9-8ae8-e3cce27b9f2c") != NULL);
    CHECK(info.found);
    CHECK(info.status == ACTIVATION_LICENSE_LICENSED);
    CHECK(strcmp(info.channel, "RETAIL") == 0);
    CHECK(strcmp(info.partial_key, "3V66T") == 0);
    CHECK(strcmp(info.expiration_text, "The machine is permanently activated.") == 0);

    CHECK(!activation_parse_slmgr_dlv("", &details, NULL));
    CHECK(details.count == 0);
}

static void test_product_key_validation(void) {
    char norm[32];
    CHECK(activation_validate_product_key("abcde-fghij-12345-67890-pqrst", norm, sizeof norm));
    CHECK(strcmp(norm, "ABCDE-FGHIJ-12345-67890-PQRST") == 0);

    CHECK(activation_validate_product_key("  ABCDE FGHIJ 12345 67890 PQRST  ", norm, sizeof norm));
    CHECK(strcmp(norm, "ABCDE-FGHIJ-12345-67890-PQRST") == 0);

    CHECK(!activation_validate_product_key("SHORT-KEY", norm, sizeof norm));
    CHECK(!activation_validate_product_key("ABCDE-FGHIJ-12345-67890-PQRST-EXTRA", norm, sizeof norm));
    CHECK(!activation_validate_product_key("ABCDE-FGHIJ-1234$-67890-PQRST", norm, sizeof norm));
    CHECK(!activation_validate_product_key("", norm, sizeof norm));

    /* OEM key masking helper */
    char masked[36];
    CHECK(activation_mask_product_key("abcde-fghij-12345-67890-pqrst", masked, sizeof masked));
    CHECK(strcmp(masked, "XXXXX-XXXXX-XXXXX-XXXXX-PQRST") == 0);

    CHECK(activation_mask_product_key("  ABCDE FGHIJ 12345 67890 3V66T ", masked, sizeof masked));
    CHECK(strcmp(masked, "XXXXX-XXXXX-XXXXX-XXXXX-3V66T") == 0);

    CHECK(!activation_mask_product_key("SHORT-KEY", masked, sizeof masked));
    CHECK(masked[0] == '\0');
    CHECK(!activation_mask_product_key(NULL, masked, sizeof masked));
    CHECK(!activation_mask_product_key("ABCDE-FGHIJ-12345-67890-PQRST", masked, 16));
    CHECK(masked[0] == '\0');

    /* Ensure slmgr /dli parsing preserves already-populated ACPI OEM key */
    activation_status_info info;
    memset(&info, 0, sizeof info);
    info.has_oem_key = true;
    snprintf(info.oem_product_key, sizeof info.oem_product_key, "ABCDE-FGHIJ-12345-67890-PQRST");
    CHECK(activation_parse_slmgr_dli("Name: Windows(R), Pro\nLicense Status: Licensed\n", &info));
    CHECK(info.has_oem_key);
    CHECK(strcmp(info.oem_product_key, "ABCDE-FGHIJ-12345-67890-PQRST") == 0);
}

static void test_script_and_slmgr_commands(void) {
    char cmd[512];
    char err[160];

    CHECK(activation_detect_script_kind("C:\\scripts\\check.ps1") == ACTIVATION_SCRIPT_PS1);
    CHECK(activation_detect_script_kind("C:\\scripts\\deploy.CMD") == ACTIVATION_SCRIPT_CMD);
    CHECK(activation_detect_script_kind("C:\\scripts\\deploy.bat") == ACTIVATION_SCRIPT_CMD);
    CHECK(activation_detect_script_kind("C:\\Windows\\System32\\slmgr.vbs") == ACTIVATION_SCRIPT_VBS);
    CHECK(activation_detect_script_kind("https://example.com") == ACTIVATION_SCRIPT_URL);
    CHECK(activation_detect_script_kind("https://example.com/script.ps1") == ACTIVATION_SCRIPT_URL);
    CHECK(activation_detect_script_kind("HTTPS://example.com:8443/run?a=1&b=2") == ACTIVATION_SCRIPT_URL);
    CHECK(activation_detect_script_kind("http://example.com/script.ps1") == ACTIVATION_SCRIPT_NONE);
    CHECK(activation_detect_script_kind("https://") == ACTIVATION_SCRIPT_NONE);
    CHECK(activation_detect_script_kind("C:\\scripts\\readme.txt") == ACTIVATION_SCRIPT_NONE);

    CHECK(activation_build_script_command("C:\\scripts\\check.ps1", cmd, sizeof cmd, err, sizeof err));
    CHECK(strstr(cmd, "powershell.exe") != NULL);
    CHECK(strstr(cmd, "-File \"C:\\scripts\\check.ps1\"") != NULL);

    CHECK(activation_build_script_command("  \"C:\\scripts\\my script.cmd\"  ", cmd, sizeof cmd, err, sizeof err));
    CHECK(strstr(cmd, "cmd.exe /d /c call \"C:\\scripts\\my script.cmd\"") != NULL);

    CHECK(activation_build_script_command("C:\\scripts\\info.vbs", cmd, sizeof cmd, err, sizeof err));
    CHECK(strstr(cmd, "cscript.exe //nologo \"C:\\scripts\\info.vbs\"") != NULL);

    CHECK(activation_build_script_command("https://example.com", cmd, sizeof cmd, err, sizeof err));
    CHECK(strstr(cmd, "powershell.exe") != NULL);
    CHECK(strstr(cmd, "Invoke-RestMethod") != NULL);
    CHECK(strstr(cmd, "-Uri 'https://example.com'") != NULL);
    CHECK(strstr(cmd, "Invoke-Expression") != NULL);

    CHECK(activation_build_script_command("  \"https://example.com/script.ps1?v=1&ok=2\"  ",
                                          cmd, sizeof cmd, err, sizeof err));
    CHECK(strstr(cmd, "-Uri 'https://example.com/script.ps1?v=1&ok=2'") != NULL);

    /* Reject insecure schemes, malformed URLs, unsupported types, and shell/PS injection chars */
    CHECK(!activation_build_script_command("http://example.com/script.cmd", cmd, sizeof cmd, err, sizeof err));
    CHECK(!activation_build_script_command("ftp://example.com/script.ps1", cmd, sizeof cmd, err, sizeof err));
    CHECK(!activation_build_script_command("file://C:/scripts/check.ps1", cmd, sizeof cmd, err, sizeof err));
    CHECK(!activation_build_script_command("https://", cmd, sizeof cmd, err, sizeof err));
    CHECK(!activation_build_script_command("https://.example.com", cmd, sizeof cmd, err, sizeof err));
    CHECK(!activation_build_script_command("https://example..com", cmd, sizeof cmd, err, sizeof err));
    CHECK(!activation_build_script_command("https://example.com:99999/run", cmd, sizeof cmd, err, sizeof err));
    CHECK(!activation_build_script_command("https://example.com/bad'quote", cmd, sizeof cmd, err, sizeof err));
    CHECK(!activation_build_script_command("https://example.com/bad;calc", cmd, sizeof cmd, err, sizeof err));
    CHECK(!activation_build_script_command("https://example.com/bad$(calc)", cmd, sizeof cmd, err, sizeof err));
    CHECK(!activation_build_script_command("https://example.com/bad space", cmd, sizeof cmd, err, sizeof err));
    CHECK(!activation_build_script_command("https://example.com/bad\nline", cmd, sizeof cmd, err, sizeof err));
    CHECK(!activation_build_script_command("C:\\scripts\\notes.txt", cmd, sizeof cmd, err, sizeof err));
    CHECK(!activation_build_script_command("C:\\scripts\\bad&calc.cmd", cmd, sizeof cmd, err, sizeof err));
    CHECK(!activation_build_script_command("C:\\scripts\\bad\nline.ps1", cmd, sizeof cmd, err, sizeof err));
    CHECK(!activation_build_script_command("", cmd, sizeof cmd, err, sizeof err));

    CHECK(activation_build_slmgr_command("/dli", cmd, sizeof cmd));
    CHECK(strstr(cmd, "cscript.exe //nologo") != NULL);
    CHECK(strstr(cmd, "slmgr.vbs\" /dli") != NULL);

    CHECK(!activation_build_slmgr_command("/dli & calc", cmd, sizeof cmd));
    CHECK(!activation_build_slmgr_command("", cmd, sizeof cmd));
}

static void test_process_output_decoder(void) {
    const wchar_t *wmsg = L"License Status: Licensed\r\nDone.\r";
    char out[256];
    size_t got = activation_decode_process_output((const uint8_t *)wmsg,
                                                  wcslen(wmsg) * sizeof(wchar_t),
                                                  out, sizeof out);
    CHECK(got > 0);
    CHECK(strstr(out, "License Status: Licensed\nDone.") != NULL);

    const char *utf8_bom = "\xEF\xBB\xBFStep 1\rStep 2\r\nComplete\r\n";
    got = activation_decode_process_output((const uint8_t *)utf8_bom, strlen(utf8_bom),
                                           out, sizeof out);
    CHECK(got > 0);
    CHECK(strcmp(out, "Step 1\nStep 2\nComplete\n") == 0);
}

static void test_service_script_execution_and_cancel(void) {
    const char *tmp = getenv("TEMP");
    if (!tmp || !tmp[0]) tmp = getenv("TMP");
    if (!tmp || !tmp[0]) tmp = ".";

    char echo_script[512];
    char wait_script[512];
    int pid = _getpid();
    snprintf(echo_script, sizeof echo_script, "%s\\winkit_act_echo_%d.cmd", tmp, pid);
    snprintf(wait_script, sizeof wait_script, "%s\\winkit_act_wait_%d.cmd", tmp, pid);

    FILE *f = fopen(echo_script, "wb");
    CHECK(f != NULL);
    if (f) {
        fputs("@echo off\r\necho WINKIT_ACT_LINE_1\r\nset /p REPLY=\r\necho GOT_%REPLY%\r\n", f);
        fclose(f);
    }

    f = fopen(wait_script, "wb");
    CHECK(f != NULL);
    if (f) {
        fputs("@echo off\r\necho WAITING_START\r\nping -n 15 127.0.0.1 >nul\r\n", f);
        fclose(f);
    }

    activation_service *svc = activation_service_create();
    CHECK(svc != NULL);

    /* Missing file rejected cleanly */
    char err[160] = { 0 };
    CHECK(!activation_service_run_script(svc, "C:\\nonexistent_winkit_script_xyz.ps1", err, sizeof err));
    CHECK(err[0] != '\0');

    /* Run interactive script, send stdin, verify streamed output & exit 0 */
    CHECK(activation_service_run_script(svc, echo_script, err, sizeof err));

    char captured[4096] = { 0 };
    size_t cap_len = 0;
    bool sent_input = false;
    activation_event ev;
    bool got_event = false;

    for (int i = 0; i < 200; ++i) {
        char chunk[512];
        size_t n = activation_service_drain_output(svc, chunk, sizeof chunk - 1);
        if (n > 0) {
            chunk[n] = '\0';
            if (cap_len + n < sizeof captured) {
                memcpy(captured + cap_len, chunk, n + 1);
                cap_len += n;
            }
        }
        if (!sent_input && strstr(captured, "WINKIT_ACT_LINE_1") != NULL) {
            CHECK(activation_service_send_input(svc, "HELLO_STDIN"));
            sent_input = true;
        }
        if (activation_service_pop_event(svc, &ev)) {
            got_event = true;
            break;
        }
        Sleep(30);
    }
    /* Drain any trailing output */
    for (int i = 0; i < 8; ++i) {
        char chunk[512];
        size_t n = activation_service_drain_output(svc, chunk, sizeof chunk - 1);
        if (n == 0) break;
        chunk[n] = '\0';
        if (cap_len + n < sizeof captured) {
            memcpy(captured + cap_len, chunk, n + 1);
            cap_len += n;
        }
    }

    CHECK(got_event);
    CHECK(ev.kind == ACTIVATION_EVENT_SUCCEEDED);
    CHECK(ev.exit_code == 0);
    CHECK(strcmp(ev.detail, "GOT_HELLO_STDIN") == 0);
    CHECK(strstr(captured, "WINKIT_ACT_LINE_1") != NULL);
    CHECK(strstr(captured, "GOT_HELLO_STDIN") != NULL);

    activation_service_status st;
    activation_service_get_status(svc, &st);
    CHECK(st.has_exit_code);
    CHECK(st.last_exit_code == 0);
    CHECK(strcmp(st.last_message, "GOT_HELLO_STDIN") == 0);

    /* Run long script and cancel it cleanly */
    CHECK(activation_service_run_script(svc, wait_script, err, sizeof err));
    Sleep(150);
    activation_service_cancel(svc);

    got_event = false;
    for (int i = 0; i < 150; ++i) {
        if (activation_service_pop_event(svc, &ev)) {
            got_event = true;
            break;
        }
        Sleep(30);
    }
    CHECK(got_event);
    CHECK(ev.kind == ACTIVATION_EVENT_CANCELLED);

    /* Run HTTPS script URL against closed local port: must launch PowerShell without disk check */
    CHECK(activation_service_run_script(svc, "https://127.0.0.1:1/test.ps1", err, sizeof err));
    char url_captured[4096] = { 0 };
    size_t url_cap_len = 0;
    got_event = false;
    for (int i = 0; i < 300; ++i) {
        char chunk[512];
        size_t n = activation_service_drain_output(svc, chunk, sizeof chunk - 1);
        if (n > 0) {
            chunk[n] = '\0';
            if (url_cap_len + n < sizeof url_captured) {
                memcpy(url_captured + url_cap_len, chunk, n + 1);
                url_cap_len += n;
            }
        }
        if (activation_service_pop_event(svc, &ev)) {
            got_event = true;
            break;
        }
        Sleep(30);
    }
    CHECK(got_event);
    CHECK(ev.kind == ACTIVATION_EVENT_FAILED);
    CHECK(strcmp(ev.label, "https://127.0.0.1:1/test.ps1") == 0);
    CHECK(strstr(url_captured, "Invoke-RestMethod") != NULL);

    activation_service_destroy(svc);
    remove(echo_script);
    remove(wait_script);
}

static void test_activation_page_headless_render(void) {
    activation_page_state page;
    activation_page_init(&page, true);
    CHECK(strcmp(page.script_path, ACTIVATION_DEFAULT_SCRIPT_INPUT) == 0);
    CHECK(strcmp(page.script_path, "https://get.activated.win") == 0);
    CHECK(activation_detect_script_kind(page.script_path) == ACTIVATION_SCRIPT_URL);

    cui_ctx *ui = cui_create(NULL);
    CHECK(ui != NULL);
    cui_set_reduced_motion(ui, true);

    /* Render once with live service attached (screenshot_mode skips background scan) */
    cui_set_viewport(ui, 1080.0f, 720.0f, 1.0f);
    cui_begin_frame(ui, 1.0f / 60.0f);
    activation_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    /* Detach service to exercise mocked license, sheet, activity bar, and completed states */
    activation_service_destroy(page.service);
    page.service = NULL;

    page.status.is_admin = true;
    page.status.status_loaded = true;
    page.status.details_loaded = true;
    page.status.license.queried = true;
    page.status.license.found = true;
    page.status.license.status = ACTIVATION_LICENSE_LICENSED;
    snprintf(page.status.license.status_text, sizeof page.status.license.status_text, "Licensed");
    snprintf(page.status.license.product_name, sizeof page.status.license.product_name,
             "Windows(R), Professional edition");
    snprintf(page.status.license.channel, sizeof page.status.license.channel, "RETAIL");
    snprintf(page.status.license.partial_key, sizeof page.status.license.partial_key, "3V66T");
    snprintf(page.status.license.expiration_text, sizeof page.status.license.expiration_text,
             "The machine is permanently activated.");
    page.status.license.has_oem_key = true;
    snprintf(page.status.license.oem_product_key, sizeof page.status.license.oem_product_key,
             "ABCDE-FGHIJ-12345-67890-3V66T");
    page.key_panel_open = true;
    page.details_open = true;
    CHECK(activation_parse_slmgr_dlv(
        "Software licensing service version: 10.0.19041.6456\n"
        "Name: Windows(R), Professional edition\n"
        "Activation ID: 4de7cb65-cdf1-4de9-8ae8-e3cce27b9f2c\n"
        "Partial Product Key: 3V66T\n"
        "License Status: Licensed\n",
        &page.details, NULL));

    static const float widths[] = { 1080.0f, 520.0f };
    static const float heights[] = { 720.0f, 460.0f };
    static const cui_theme_mode themes[] = { CUI_THEME_LIGHT, CUI_THEME_DARK };
    for (int t = 0; t < 2; ++t) {
        cui_set_theme(ui, themes[t]);
        for (int w = 0; w < 2; ++w) {
            cui_set_viewport(ui, widths[w], heights[w], 1.0f);
            cui_begin_frame(ui, 1.0f / 60.0f);
            activation_page_draw(&page, ui, NULL, widths[w] < 640.0f);
            cui_end_frame(ui);
        }
    }

    /* Render running activity bar & completed last-run status without terminal */
    page.details_open = false;
    snprintf(page.script_path, sizeof page.script_path, "C:\\Scripts\\activate.ps1");
    page.status.script_running = true;
    snprintf(page.status.active_label, sizeof page.status.active_label, "activate.ps1");
    cui_set_viewport(ui, 1080.0f, 720.0f, 1.0f);
    cui_begin_frame(ui, 1.0f / 60.0f);
    activation_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    page.status.script_running = false;
    page.status.has_exit_code = true;
    page.status.last_exit_code = 0;
    snprintf(page.status.last_label, sizeof page.status.last_label, "Activate Windows (slmgr /ato)");
    snprintf(page.status.last_message, sizeof page.status.last_message, "Product activated successfully.");
    cui_begin_frame(ui, 1.0f / 60.0f);
    activation_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    /* Render unlicensed state with Install This OEM Key helper button & revealed OEM key */
    page.status.license.status = ACTIVATION_LICENSE_UNLICENSED;
    snprintf(page.status.license.status_text, sizeof page.status.license.status_text, "Unlicensed");
    page.oem_key_revealed = true;
    cui_begin_frame(ui, 1.0f / 60.0f);
    activation_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    cui_destroy(ui);
    activation_page_shutdown(&page);
}

int main(void) {
    test_slmgr_parsers();
    test_product_key_validation();
    test_script_and_slmgr_commands();
    test_process_output_decoder();
    test_service_script_execution_and_cancel();
    test_activation_page_headless_render();
    if (failures > 0) {
        fprintf(stderr, "activation_tests: %d failure(s)\n", failures);
        return 1;
    }
    puts("All activation tests passed.");
    return 0;
}
