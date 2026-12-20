#include "ctxmenu_model.h"
#include "ctxmenu_service.h"
#include "ctxmenu_page.h"
#include "winkit_common.h"
#include <cui/cui.h>
#include <yyjson.h>
#include <windows.h>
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

static void test_clsid_and_mnemonics(void) {
    char out[64];
    bool dashed = false;

    CHECK(ctxmenu_normalize_clsid("{9f156763-7844-4dc4-b2b1-901f640f5155}", out, sizeof out, &dashed));
    CHECK(strcmp(out, "{9F156763-7844-4DC4-B2B1-901F640F5155}") == 0);
    CHECK(!dashed);

    CHECK(ctxmenu_normalize_clsid("9f156763-7844-4dc4-b2b1-901f640f5155", out, sizeof out, &dashed));
    CHECK(strcmp(out, "{9F156763-7844-4DC4-B2B1-901F640F5155}") == 0);
    CHECK(!dashed);

    CHECK(ctxmenu_normalize_clsid("-{23170f69-40c1-278a-1000-000100020000}", out, sizeof out, &dashed));
    CHECK(strcmp(out, "{23170F69-40C1-278A-1000-000100020000}") == 0);
    CHECK(dashed);

    CHECK(!ctxmenu_normalize_clsid("{not-a-guid}", out, sizeof out, &dashed));
    CHECK(!ctxmenu_normalize_clsid("{9f156763-7844-4dc4-b2b1-901f640f5155", out, sizeof out, &dashed));
    CHECK(!ctxmenu_normalize_clsid("", out, sizeof out, &dashed));
    CHECK(!ctxmenu_normalize_clsid(NULL, out, sizeof out, &dashed));

    const char *name = NULL, *pub = NULL, *desc = NULL;
    bool core = false;
    CHECK(ctxmenu_lookup_known_clsid("{CB3B0003-8088-4EDE-8769-8B354AB2FF8C}", &name, &pub, &desc, &core));
    CHECK(strcmp(name, "Ask Copilot") == 0);
    CHECK(!core);

    CHECK(ctxmenu_lookup_known_clsid("{7BA4C740-9E81-11CF-99D3-00AA004AE837}", &name, &pub, &desc, &core));
    CHECK(strcmp(name, "Send to") == 0);
    CHECK(core);

    CHECK(!ctxmenu_lookup_known_clsid("{00000000-0000-0000-0000-000000000000}", NULL, NULL, NULL, NULL));

    char label[128];
    ctxmenu_strip_mnemonic("Open Git &GUI here", label, sizeof label);
    CHECK(strcmp(label, "Open Git GUI here") == 0);

    ctxmenu_strip_mnemonic("  Copy && &Paste  ", label, sizeof label);
    CHECK(strcmp(label, "Copy & Paste") == 0);
}

static void test_validators_and_command_builder(void) {
    char out[256];

    CHECK(ctxmenu_is_protected_verb("open"));
    CHECK(ctxmenu_is_protected_verb("EXPLORE"));
    CHECK(ctxmenu_is_protected_verb("properties"));
    CHECK(!ctxmenu_is_protected_verb("VSCode"));
    CHECK(!ctxmenu_is_protected_verb("git_shell"));

    CHECK(ctxmenu_is_protected_shellnew_ext(".lnk"));
    CHECK(ctxmenu_is_protected_shellnew_ext(".LIBRARY-MS"));
    CHECK(!ctxmenu_is_protected_shellnew_ext(".md"));

    CHECK(ctxmenu_is_builtin_sendto("Desktop (create shortcut).DeskLink"));
    CHECK(ctxmenu_is_builtin_sendto("Compressed (zipped) Folder.ZFSendToTarget"));
    CHECK(!ctxmenu_is_builtin_sendto("MediaInfo.lnk"));

    CHECK(ctxmenu_is_disabled_shellnew_key("ShellNew-"));
    CHECK(ctxmenu_is_disabled_shellnew_key("ShellNew.disabled"));
    CHECK(ctxmenu_is_disabled_shellnew_key("_ShellNew"));
    CHECK(!ctxmenu_is_disabled_shellnew_key("ShellNew"));

    CHECK(ctxmenu_sanitize_key_name("Open in VS Code", out, sizeof out));
    CHECK(strcmp(out, "Open in VS Code") == 0);
    CHECK(ctxmenu_sanitize_key_name("A/B:C*D", out, sizeof out));
    CHECK(strchr(out, '/') == NULL && strchr(out, ':') == NULL && strchr(out, '*') == NULL);
    CHECK(!ctxmenu_sanitize_key_name("   ", out, sizeof out));

    CHECK(ctxmenu_format_subitem_key(1, "Blender 5.3", out, sizeof out));
    CHECK(strcmp(out, "01_Blender_5.3") == 0);
    CHECK(ctxmenu_format_subitem_key(12, "Open: Code", out, sizeof out));
    CHECK(strncmp(out, "12_", 3) == 0 && strchr(out, ':') == NULL);
    CHECK(!ctxmenu_format_subitem_key(1, "   ", out, sizeof out));

    CHECK(ctxmenu_normalize_extension("md", out, sizeof out));
    CHECK(strcmp(out, ".md") == 0);
    CHECK(ctxmenu_normalize_extension(" .JSON ", out, sizeof out));
    CHECK(strcmp(out, ".json") == 0);
    CHECK(!ctxmenu_normalize_extension("a/b", out, sizeof out));
    CHECK(!ctxmenu_normalize_extension("..", out, sizeof out));
    CHECK(!ctxmenu_normalize_extension("", out, sizeof out));

    CHECK(ctxmenu_extract_exe_path("\"C:\\Program Files\\Git\\cmd\\git-bash.exe\" --cd=\"%v.\"", out, sizeof out));
    CHECK(strcmp(out, "C:\\Program Files\\Git\\cmd\\git-bash.exe") == 0);
    CHECK(ctxmenu_extract_exe_path("C:\\Tools\\tool.exe %1", out, sizeof out));
    CHECK(strcmp(out, "C:\\Tools\\tool.exe") == 0);

    CHECK(ctxmenu_build_command_line("C:\\Program Files\\VS Code\\Code.exe", "\"%V\"", out, sizeof out));
    CHECK(strcmp(out, "\"C:\\Program Files\\VS Code\\Code.exe\" \"%V\"") == 0);
    CHECK(ctxmenu_build_command_line("C:\\Tools\\edit.exe", "\"%1\"", out, sizeof out));
    CHECK(strcmp(out, "C:\\Tools\\edit.exe \"%1\"") == 0);

    uint32_t mask = (1u << CTXMENU_TARGET_FILES) | (1u << CTXMENU_TARGET_FOLDER) | (1u << CTXMENU_TARGET_DRIVE);
    ctxmenu_format_targets_mask(mask, ".png", out, sizeof out);
    CHECK(strstr(out, "Files") != NULL);
    CHECK(strstr(out, "Folders") != NULL);
    CHECK(strstr(out, "Drives") != NULL);
    CHECK(strstr(out, ".png") != NULL);
}

static void test_appx_manifest_parser(void) {
    const char *sample_xml =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
        "<Package>"
        "  <Identity Name=\"Microsoft.WindowsTerminal\" Version=\"1.25.0.0\" />"
        "  <Properties><PublisherDisplayName>Microsoft Corporation</PublisherDisplayName></Properties>"
        "  <Applications><Application Id=\"App\"><Extensions>"
        "    <desktop4:Extension Category=\"windows.fileExplorerContextMenus\">"
        "      <desktop4:FileExplorerContextMenus>"
        "        <desktop5:ItemType Type=\"Directory\">"
        "          <desktop5:Verb Id=\"OpenTerminalHere\" Clsid=\"9f156763-7844-4dc4-b2b1-901f640f5155\" />"
        "        </desktop5:ItemType>"
        "        <desktop5:ItemType Type=\"Directory\\Background\">"
        "          <desktop5:Verb Id=\"OpenTerminalHere\" Clsid=\"9f156763-7844-4dc4-b2b1-901f640f5155\" />"
        "        </desktop5:ItemType>"
        "      </desktop4:FileExplorerContextMenus>"
        "    </desktop4:Extension>"
        "    <com:Extension Category=\"windows.comServer\">"
        "      <com:ComServer>"
        "        <com:SurrogateServer DisplayName=\"WindowsTerminalShellExt\">"
        "          <com:Class Id=\"9f156763-7844-4dc4-b2b1-901f640f5155\" Path=\"WindowsTerminalShellExt.dll\" />"
        "        </com:SurrogateServer>"
        "      </com:ComServer>"
        "    </com:Extension>"
        "  </Extensions></Application></Applications>"
        "</Package>";

    ctxmenu_appx_verb verbs[8];
    size_t n = ctxmenu_parse_appx_context_menus(sample_xml, verbs, 8);
    CHECK(n == 2);
    if (n == 2) {
        CHECK(strcmp(verbs[0].verb_id, "OpenTerminalHere") == 0);
        CHECK(strcmp(verbs[0].clsid, "{9F156763-7844-4DC4-B2B1-901F640F5155}") == 0);
        CHECK(strcmp(verbs[0].item_type, "Directory") == 0);
        CHECK(strcmp(verbs[0].dll_rel_path, "WindowsTerminalShellExt.dll") == 0);
        CHECK(strcmp(verbs[0].identity_name, "Microsoft.WindowsTerminal") == 0);
        CHECK(strcmp(verbs[0].publisher, "Microsoft Corporation") == 0);
        CHECK(strcmp(verbs[1].item_type, "Directory\\Background") == 0);
    }

    CHECK(ctxmenu_target_bit_from_type("Directory\\Background") == (1u << CTXMENU_TARGET_FOLDER_BG));
    CHECK(ctxmenu_target_bit_from_type("*") == (1u << CTXMENU_TARGET_FILES));
    CHECK(ctxmenu_target_bit_from_type(".png") == 0);
}

static void test_json_snapshot_export(void) {
    ctxmenu_verb_list verbs;
    ctxmenu_subitem_list subitems;
    ctxmenu_ext_list exts;
    ctxmenu_sendto_list sendto;
    ctxmenu_shellnew_list shellnew;
    ctxmenu_verb_list_init(&verbs);
    ctxmenu_subitem_list_init(&subitems);
    ctxmenu_ext_list_init(&exts);
    ctxmenu_sendto_list_init(&sendto);
    ctxmenu_shellnew_list_init(&shellnew);

    ctxmenu_verb_item v = {
        .id = "hkcu:DesktopBackground:CreativeTools",
        .key_name = "CreativeTools",
        .display_name = "Creative Tools",
        .command = "Submenu (2 items)",
        .reg_path = "HKCU\\Software\\Classes\\DesktopBackground\\shell\\CreativeTools",
        .target = CTXMENU_TARGET_DESKTOP_BG,
        .hive = CTXMENU_HIVE_HKCU,
        .subitem_count = 2,
        .enabled = true,
        .has_subcommands = true,
        .is_local_submenu = true,
    };
    ctxmenu_verb_list_push(&verbs, &v);

    ctxmenu_subitem sub1 = {
        .id = "hkcu:DesktopBackground:CreativeTools::01_Blender",
        .parent_id = "hkcu:DesktopBackground:CreativeTools",
        .key_name = "01_Blender",
        .display_name = "Blender",
        .command = "\"C:\\Apps\\blender.exe\"",
        .reg_path = "HKCU\\Software\\Classes\\DesktopBackground\\shell\\CreativeTools\\shell\\01_Blender",
        .hive = CTXMENU_HIVE_HKCU,
        .enabled = true,
    };
    ctxmenu_subitem sub2 = {
        .id = "hkcu:DesktopBackground:CreativeTools::02_GIMP",
        .parent_id = "hkcu:DesktopBackground:CreativeTools",
        .key_name = "02_GIMP",
        .display_name = "GIMP",
        .command = "\"C:\\Apps\\gimp.exe\"",
        .reg_path = "HKCU\\Software\\Classes\\DesktopBackground\\shell\\CreativeTools\\shell\\02_GIMP",
        .hive = CTXMENU_HIVE_HKCU,
        .enabled = false,
    };
    ctxmenu_subitem_list_push(&subitems, &sub1);
    ctxmenu_subitem_list_push(&subitems, &sub2);

    ctxmenu_ext_item e = {
        .id = "{23170F69-40C1-278A-1000-000100020000}",
        .clsid = "{23170F69-40C1-278A-1000-000100020000}",
        .name = "7-Zip",
        .targets_mask = (1u << CTXMENU_TARGET_FILES) | (1u << CTXMENU_TARGET_FOLDER),
        .kind = CTXMENU_EXT_CLASSIC_COM,
        .enabled = true,
    };
    ctxmenu_ext_list_push(&exts, &e);

    ctxmenu_sendto_item s = {
        .id = "MediaInfo.lnk",
        .file_name = "MediaInfo.lnk",
        .display_name = "MediaInfo",
        .target_path = "C:\\Program Files\\MediaInfo\\MediaInfo.exe",
        .enabled = true,
        .is_shortcut = true,
    };
    ctxmenu_sendto_list_push(&sendto, &s);

    ctxmenu_shellnew_item sn = {
        .id = "hklm:SOFTWARE\\Classes\\.txt",
        .extension = ".txt",
        .prog_id = "txtfile",
        .display_name = "Text Document",
        .handler_kind = "Empty File",
        .reg_path = "HKLM\\SOFTWARE\\Classes\\.txt\\ShellNew",
        .hive = CTXMENU_HIVE_HKLM,
        .enabled = true,
    };
    ctxmenu_shellnew_list_push(&shellnew, &sn);

    char *json = ctxmenu_export_snapshot_json(true, &verbs, &subitems, &exts, &sendto, &shellnew);
    CHECK(json != NULL);
    if (json) {
        yyjson_doc *doc = yyjson_read(json, strlen(json), 0);
        CHECK(doc != NULL);
        if (doc) {
            yyjson_val *root = yyjson_doc_get_root(doc);
            CHECK(yyjson_is_obj(root));
            CHECK(yyjson_get_bool(yyjson_obj_get(root, "classic_context_menu")) == true);
            yyjson_val *v_arr = yyjson_obj_get(root, "shell_verbs");
            CHECK(yyjson_arr_size(v_arr) == 1);
            yyjson_val *v0 = yyjson_arr_get_first(v_arr);
            CHECK(yyjson_get_bool(yyjson_obj_get(v0, "is_submenu")) == true);
            CHECK(yyjson_arr_size(yyjson_obj_get(v0, "subitems")) == 2);
            CHECK(yyjson_arr_size(yyjson_obj_get(root, "shell_extensions")) == 1);
            CHECK(yyjson_arr_size(yyjson_obj_get(root, "send_to")) == 1);
            CHECK(yyjson_arr_size(yyjson_obj_get(root, "new_menu")) == 1);
            yyjson_doc_free(doc);
        }
        free(json);
    }

    ctxmenu_verb_list_free(&verbs);
    ctxmenu_subitem_list_free(&subitems);
    ctxmenu_ext_list_free(&exts);
    ctxmenu_sendto_list_free(&sendto);
    ctxmenu_shellnew_list_free(&shellnew);
}

static void test_live_readonly_service_scan(void) {
    ctxmenu_service *svc = ctxmenu_service_create(NULL);
    CHECK(svc != NULL);
    if (!svc) return;

    ctxmenu_service_request_scan_all(svc);

    ctxmenu_service_status st;
    for (int i = 0; i < 160; ++i) {
        ctxmenu_service_get_status(svc, &st);
        if (st.verbs_loaded && st.exts_loaded && st.sendto_loaded && st.shellnew_loaded) {
            break;
        }
        Sleep(50);
    }

    CHECK(st.verbs_loaded);
    CHECK(st.exts_loaded);
    CHECK(st.sendto_loaded);
    CHECK(st.shellnew_loaded);

    ctxmenu_verb_list verbs;
    ctxmenu_ext_list exts;
    ctxmenu_sendto_list sendto;
    ctxmenu_shellnew_list shellnew;
    ctxmenu_verb_list_init(&verbs);
    ctxmenu_ext_list_init(&exts);
    ctxmenu_sendto_list_init(&sendto);
    ctxmenu_shellnew_list_init(&shellnew);

    CHECK(ctxmenu_service_copy_verbs(svc, &verbs));
    CHECK(ctxmenu_service_copy_exts(svc, &exts));
    CHECK(ctxmenu_service_copy_sendto(svc, &sendto));
    CHECK(ctxmenu_service_copy_shellnew(svc, &shellnew));

    CHECK(verbs.count > 0);
    CHECK(exts.count > 0);
    CHECK(sendto.count > 0);
    CHECK(shellnew.count > 0);

    ctxmenu_verb_list_free(&verbs);
    ctxmenu_ext_list_free(&exts);
    ctxmenu_sendto_list_free(&sendto);
    ctxmenu_shellnew_list_free(&shellnew);
    ctxmenu_service_destroy(svc);
}

static void test_ctxmenu_page_headless_render(void) {
    ctxmenu_page_state page;
    ctxmenu_page_init(&page, true, NULL);

    page.status.is_admin = true;
    page.status.is_windows11 = true;
    page.status.classic_menu_enabled = true;
    page.status.explorer_restart_recommended = true;
    page.status.verbs_loaded = true;
    page.status.exts_loaded = true;
    page.status.sendto_loaded = true;
    page.status.shellnew_loaded = true;

    ctxmenu_verb_item v1 = {
        .id = "hkcu:Directory\\Background:VSCode",
        .key_name = "VSCode",
        .display_name = "Open with Code",
        .raw_label = "Open with Co&de",
        .command = "\"C:\\Apps\\Code.exe\" \"%V\"",
        .target_path = "C:\\Apps\\Code.exe",
        .publisher = "Microsoft Corporation",
        .reg_path = "HKCU\\Software\\Classes\\Directory\\Background\\shell\\VSCode",
        .subkey_path = "Software\\Classes\\Directory\\Background\\shell\\VSCode",
        .target = CTXMENU_TARGET_FOLDER_BG,
        .hive = CTXMENU_HIVE_HKCU,
        .enabled = true,
    };
    ctxmenu_verb_item v2 = {
        .id = "hklm:Directory\\Background:cmd",
        .key_name = "cmd",
        .display_name = "Open command window here",
        .command = "cmd.exe /s /k pushd \"%V\"",
        .reg_path = "HKLM\\SOFTWARE\\Classes\\Directory\\Background\\shell\\cmd",
        .subkey_path = "SOFTWARE\\Classes\\Directory\\Background\\shell\\cmd",
        .target = CTXMENU_TARGET_FOLDER_BG,
        .hive = CTXMENU_HIVE_HKLM,
        .enabled = true,
        .extended_shift = true,
        .needs_admin = true,
        .is_microsoft = true,
        .is_protected = true,
    };
    ctxmenu_verb_item v3 = {
        .id = "hkcu:DesktopBackground:CreativeTools",
        .key_name = "CreativeTools",
        .display_name = "Creative Tools",
        .command = "Submenu (2 items)",
        .reg_path = "HKCU\\Software\\Classes\\DesktopBackground\\shell\\CreativeTools",
        .subkey_path = "Software\\Classes\\DesktopBackground\\shell\\CreativeTools",
        .target = CTXMENU_TARGET_DESKTOP_BG,
        .hive = CTXMENU_HIVE_HKCU,
        .subitem_count = 2,
        .enabled = true,
        .has_subcommands = true,
        .is_local_submenu = true,
    };
    ctxmenu_verb_list_push(&page.verbs, &v1);
    ctxmenu_verb_list_push(&page.verbs, &v2);
    ctxmenu_verb_list_push(&page.verbs, &v3);

    ctxmenu_subitem s_c1 = {
        .id = "hkcu:DesktopBackground:CreativeTools::01_Blender",
        .parent_id = "hkcu:DesktopBackground:CreativeTools",
        .key_name = "01_Blender",
        .display_name = "Blender 5.3",
        .command = "\"C:\\Program Files\\Blender Foundation\\Blender 5.3\\blender-launcher.exe\"",
        .subkey_path = "Software\\Classes\\DesktopBackground\\shell\\CreativeTools\\shell\\01_Blender",
        .reg_path = "HKCU\\Software\\Classes\\DesktopBackground\\shell\\CreativeTools\\shell\\01_Blender",
        .hive = CTXMENU_HIVE_HKCU,
        .enabled = true,
    };
    ctxmenu_subitem s_c2 = {
        .id = "hkcu:DesktopBackground:CreativeTools::02_VSCode",
        .parent_id = "hkcu:DesktopBackground:CreativeTools",
        .key_name = "02_VSCode",
        .display_name = "VS Code",
        .command = "\"C:\\Apps\\Code.exe\" \"%V\"",
        .subkey_path = "Software\\Classes\\DesktopBackground\\shell\\CreativeTools\\shell\\02_VSCode",
        .reg_path = "HKCU\\Software\\Classes\\DesktopBackground\\shell\\CreativeTools\\shell\\02_VSCode",
        .hive = CTXMENU_HIVE_HKCU,
        .enabled = false,
    };
    ctxmenu_subitem_list_push(&page.subitems, &s_c1);
    ctxmenu_subitem_list_push(&page.subitems, &s_c2);

    ctxmenu_ext_item e1 = {
        .id = "{9F156763-7844-4DC4-B2B1-901F640F5155}",
        .clsid = "{9F156763-7844-4DC4-B2B1-901F640F5155}",
        .name = "Open in Terminal",
        .key_names = "OpenTerminalHere",
        .dll_path = "C:\\Program Files\\WindowsApps\\WindowsTerminal\\WindowsTerminalShellExt.dll",
        .publisher = "Microsoft Corporation",
        .package_name = "Microsoft.WindowsTerminal",
        .reg_locations = "MSIX Package: Microsoft.WindowsTerminal",
        .targets_mask = (1u << CTXMENU_TARGET_FOLDER) | (1u << CTXMENU_TARGET_FOLDER_BG),
        .kind = CTXMENU_EXT_WIN11_PACKAGED,
        .enabled = true,
        .is_microsoft = true,
    };
    ctxmenu_ext_item e2 = {
        .id = "{CB3B0003-8088-4EDE-8769-8B354AB2FF8C}",
        .clsid = "{CB3B0003-8088-4EDE-8769-8B354AB2FF8C}",
        .name = "Ask Copilot",
        .publisher = "Microsoft Corporation",
        .reg_locations = "HKLM\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Blocked",
        .kind = CTXMENU_EXT_BLOCKED_ONLY,
        .enabled = false,
        .blocked_hklm = true,
        .is_microsoft = true,
    };
    ctxmenu_ext_list_push(&page.exts, &e1);
    ctxmenu_ext_list_push(&page.exts, &e2);

    ctxmenu_sendto_item s1 = {
        .id = "Desktop (create shortcut).DeskLink",
        .file_name = "Desktop (create shortcut).DeskLink",
        .display_name = "Desktop (create shortcut)",
        .full_path = "C:\\Users\\Test\\AppData\\Roaming\\Microsoft\\Windows\\SendTo\\Desktop (create shortcut).DeskLink",
        .target_path = "Windows Shell: Desktop Shortcut Handler",
        .publisher = "Microsoft Corporation",
        .enabled = true,
        .is_builtin = true,
    };
    ctxmenu_sendto_list_push(&page.sendto, &s1);

    ctxmenu_shellnew_item n1 = {
        .id = "hklm:SOFTWARE\\Classes\\.txt",
        .extension = ".txt",
        .prog_id = "txtfile",
        .display_name = "Text Document",
        .handler_kind = "Empty File",
        .detail = "Creates a blank .txt file",
        .reg_path = "HKLM\\SOFTWARE\\Classes\\.txt\\ShellNew",
        .parent_subkey = "SOFTWARE\\Classes\\.txt",
        .key_name = "ShellNew",
        .hive = CTXMENU_HIVE_HKLM,
        .enabled = true,
        .needs_admin = true,
    };
    ctxmenu_shellnew_list_push(&page.shellnew, &n1);

    cui_ctx *ui = cui_create(NULL);
    CHECK(ui != NULL);
    cui_set_reduced_motion(ui, true);

    static const float widths[] = { 1120.0f, 520.0f };
    static const cui_theme_mode themes[] = { CUI_THEME_LIGHT, CUI_THEME_DARK };
    for (int t = 0; t < 2; ++t) {
        cui_set_theme(ui, themes[t]);
        for (int w = 0; w < 2; ++w) {
            cui_set_viewport(ui, widths[w], 760.0f, 1.0f);
            for (int tab = 0; tab < CTXMENU_TAB_COUNT; ++tab) {
                page.active_tab = tab;
                cui_begin_frame(ui, 1.0f / 60.0f);
                ctxmenu_page_draw(&page, ui, NULL, widths[w] < 640.0f);
                cui_end_frame(ui);
            }
        }
    }

    /* Render all 4 inspector kinds and all 3 Add dialogs */
    cui_set_viewport(ui, 1120.0f, 760.0f, 1.0f);
    page.inspector_open = true;

    page.inspect_kind = CTXMENU_INSPECT_VERB;
    snprintf(page.inspect_id, sizeof page.inspect_id, "%s", v1.id);
    cui_begin_frame(ui, 1.0f / 60.0f);
    ctxmenu_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    /* Inspect cascading submenu with child items */
    snprintf(page.inspect_id, sizeof page.inspect_id, "%s", v3.id);
    cui_begin_frame(ui, 1.0f / 60.0f);
    ctxmenu_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    page.inspect_kind = CTXMENU_INSPECT_EXT;
    snprintf(page.inspect_id, sizeof page.inspect_id, "%s", e1.id);
    cui_begin_frame(ui, 1.0f / 60.0f);
    ctxmenu_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    page.inspect_kind = CTXMENU_INSPECT_SENDTO;
    snprintf(page.inspect_id, sizeof page.inspect_id, "%s", s1.id);
    cui_begin_frame(ui, 1.0f / 60.0f);
    ctxmenu_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    page.inspect_kind = CTXMENU_INSPECT_SHELLNEW;
    snprintf(page.inspect_id, sizeof page.inspect_id, "%s", n1.id);
    cui_begin_frame(ui, 1.0f / 60.0f);
    ctxmenu_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    page.inspector_open = false;

    page.add_verb_open = true;
    page.add_verb_mode = 0;
    snprintf(page.add_verb_name, sizeof page.add_verb_name, "Open in Blender");
    snprintf(page.add_verb_exe, sizeof page.add_verb_exe,
             "C:\\Program Files\\Blender Foundation\\Blender 5.3\\blender-launcher.exe");
    snprintf(page.add_verb_icon, sizeof page.add_verb_icon,
             "C:\\Program Files\\Blender Foundation\\Blender 5.3\\blender-launcher.exe");
    snprintf(page.add_verb_args, sizeof page.add_verb_args, "%s", "\"%V\"");
    cui_set_viewport(ui, 1080.0f, 680.0f, 1.0f);
    cui_begin_frame(ui, 1.0f / 60.0f);
    ctxmenu_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);
    cui_set_viewport(ui, 520.0f, 500.0f, 1.0f);
    cui_begin_frame(ui, 1.0f / 60.0f);
    ctxmenu_page_draw(&page, ui, NULL, true);
    cui_end_frame(ui);

    /* Cascading submenu creation mode */
    page.add_verb_mode = 1;
    snprintf(page.add_verb_name, sizeof page.add_verb_name, "Creative Tools");
    page.add_subitem_count = 2;
    snprintf(page.add_subitems[0].label, sizeof page.add_subitems[0].label, "Blender 5.3");
    snprintf(page.add_subitems[0].exe, sizeof page.add_subitems[0].exe, "C:\\Apps\\blender.exe");
    snprintf(page.add_subitems[1].label, sizeof page.add_subitems[1].label, "VS Code");
    snprintf(page.add_subitems[1].exe, sizeof page.add_subitems[1].exe, "C:\\Apps\\code.exe");
    cui_set_viewport(ui, 1080.0f, 680.0f, 1.0f);
    cui_begin_frame(ui, 1.0f / 60.0f);
    ctxmenu_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);
    cui_set_viewport(ui, 520.0f, 500.0f, 1.0f);
    cui_begin_frame(ui, 1.0f / 60.0f);
    ctxmenu_page_draw(&page, ui, NULL, true);
    cui_end_frame(ui);
    page.add_verb_open = false;
    cui_set_viewport(ui, 1120.0f, 760.0f, 1.0f);

    /* Add item to existing submenu modal */
    page.add_subitem_open = true;
    snprintf(page.add_subitem_parent_id, sizeof page.add_subitem_parent_id, "%s", v3.id);
    snprintf(page.add_subitem_label, sizeof page.add_subitem_label, "Krita");
    snprintf(page.add_subitem_exe, sizeof page.add_subitem_exe, "C:\\Apps\\krita.exe");
    cui_begin_frame(ui, 1.0f / 60.0f);
    ctxmenu_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);
    page.add_subitem_open = false;

    page.add_sendto_open = true;
    snprintf(page.add_sendto_name, sizeof page.add_sendto_name, "Notes");
    snprintf(page.add_sendto_target, sizeof page.add_sendto_target, "C:\\Notes");
    cui_begin_frame(ui, 1.0f / 60.0f);
    ctxmenu_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);
    page.add_sendto_open = false;

    page.add_new_open = true;
    snprintf(page.add_new_ext, sizeof page.add_new_ext, ".md");
    snprintf(page.add_new_label, sizeof page.add_new_label, "Markdown Document");
    cui_begin_frame(ui, 1.0f / 60.0f);
    ctxmenu_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);
    page.add_new_open = false;

    cui_destroy(ui);
    ctxmenu_page_shutdown(&page);
}

static void test_picker_null_safety(void) {
    bool accepted = true;
    char buf[64] = "stale";
    CHECK(ctxmenu_picker_poll(NULL, &accepted, buf, sizeof buf) == true);
    CHECK(!accepted);
    CHECK(buf[0] == '\0');
    ctxmenu_picker_release(NULL);
}

int main(void) {
    test_clsid_and_mnemonics();
    test_validators_and_command_builder();
    test_appx_manifest_parser();
    test_json_snapshot_export();
    test_live_readonly_service_scan();
    test_ctxmenu_page_headless_render();
    test_picker_null_safety();
    if (failures > 0) {
        fprintf(stderr, "ctxmenu_tests: %d failure(s)\n", failures);
        return 1;
    }
    puts("All context menu tests passed.");
    return 0;
}
