#include "diag_model.h"
#include "diag_service.h"
#include "diag_page.h"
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

static void write_u16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void write_u32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void write_u64_le(uint8_t *p, uint64_t v) {
    write_u32_le(p, (uint32_t)(v & 0xFFFFFFFFULL));
    write_u32_le(p + 4, (uint32_t)((v >> 32) & 0xFFFFFFFFULL));
}

static size_t write_utf16le_ascii(uint8_t *dst, size_t cap, const char *s) {
    size_t slen = strlen(s);
    size_t pos = 0;
    for (size_t i = 0; i < slen && pos + 2 <= cap; ++i) {
        dst[pos++] = (uint8_t)s[i];
        dst[pos++] = 0;
    }
    return pos;
}

static void test_bugcheck_catalog(void) {
    size_t n = diag_bugcheck_catalog_count();
    CHECK(n >= 50);

    for (size_t i = 0; i < n; ++i) {
        const diag_bugcheck_desc *d = diag_bugcheck_catalog_at(i);
        CHECK(d != NULL);
        if (!d) continue;
        CHECK(d->code != 0);
        CHECK(d->name != NULL && d->name[0] != '\0');
        CHECK(d->category != NULL && d->category[0] != '\0');
        CHECK(d->summary != NULL && d->summary[0] != '\0');
        CHECK(d->advice != NULL && d->advice[0] != '\0');
        /* Ensure lookup returns the same entry (and no duplicate codes) */
        CHECK(diag_bugcheck_info(d->code) == d);
    }

    const diag_bugcheck_desc *irql = diag_bugcheck_info(0x0000000Au);
    CHECK(irql != NULL && strcmp(irql->name, "IRQL_NOT_LESS_OR_EQUAL") == 0);

    const diag_bugcheck_desc *mem = diag_bugcheck_info(0x0000001Au);
    CHECK(mem != NULL && strcmp(mem->name, "MEMORY_MANAGEMENT") == 0);

    const diag_bugcheck_desc *tdr = diag_bugcheck_info(0x00000116u);
    CHECK(tdr != NULL && strcmp(tdr->name, "VIDEO_TDR_FAILURE") == 0);

    const diag_bugcheck_desc *whea = diag_bugcheck_info(0x00000124u);
    CHECK(whea != NULL && strcmp(whea->name, "WHEA_UNCORRECTABLE_ERROR") == 0);

    const diag_bugcheck_desc *cpd = diag_bugcheck_info(0x000000EFu);
    CHECK(cpd != NULL && strcmp(cpd->name, "CRITICAL_PROCESS_DIED") == 0);

    const diag_bugcheck_desc *dpc = diag_bugcheck_info(0x00000133u);
    CHECK(dpc != NULL && strcmp(dpc->name, "DPC_WATCHDOG_VIOLATION") == 0);

    const diag_bugcheck_desc *kscf = diag_bugcheck_info(0x00000139u);
    CHECK(kscf != NULL && strcmp(kscf->name, "KERNEL_SECURITY_CHECK_FAILURE") == 0);

    const diag_bugcheck_desc *ntfs = diag_bugcheck_info(0x00000024u);
    CHECK(ntfs != NULL && strcmp(ntfs->name, "NTFS_FILE_SYSTEM") == 0);

    CHECK(diag_bugcheck_info(0xDEADBEEFu) == NULL);

    const diag_bugcheck_desc *av = diag_usermode_exception_info(0xC0000005u);
    CHECK(av != NULL && strcmp(av->name, "ACCESS_VIOLATION") == 0);
}

static void test_pagedu64_and_pagedump_parser(void) {
    /* Synthetic 64-bit Kernel Dump (PAGEDU64) */
    uint8_t *buf = calloc(1, 0x1400);
    CHECK(buf != NULL);
    if (!buf) return;

    memcpy(buf, "PAGEDU64", 8);
    write_u32_le(buf + 0x008, 15u);          /* MajorVersion */
    write_u32_le(buf + 0x00C, 26100u);       /* MinorVersion / Build */
    write_u32_le(buf + 0x030, 0x8664u);      /* x64 */
    write_u32_le(buf + 0x034, 16u);          /* NumberProcessors */
    write_u32_le(buf + 0x038, 0x00000116u);  /* VIDEO_TDR_FAILURE */
    write_u64_le(buf + 0x040, 0xFFFF880112345678ULL);
    write_u64_le(buf + 0x048, 0xFFFFF802ABCDEF01ULL);
    write_u64_le(buf + 0x050, 0xFFFFFFFFC000009AULL);
    write_u64_le(buf + 0x058, 0x0000000000000004ULL);

    /* 2026-04-12 14:23:05 UTC -> Unix 1776003785 */
    int64_t expected_ts = 0;
    char ts_str[32] = { 0 };
    CHECK(diag_parse_iso8601_utc("2026-04-12T14:23:05.1234567Z", &expected_ts, ts_str, sizeof ts_str));
    CHECK(strcmp(ts_str, "2026-04-12 14:23:05") == 0);
    uint64_t filetime = ((uint64_t)expected_ts + 11644473600ULL) * 10000000ULL;
    write_u64_le(buf + 0xFA8, filetime);

    /* Embed UTF-16LE core binary + GPU driver + ASCII driver */
    size_t off = 0x1100;
    off += write_utf16le_ascii(buf + off, 0x1400 - off, "\\SystemRoot\\System32\\ntoskrnl.exe");
    off += 4;
    off += write_utf16le_ascii(buf + off, 0x1400 - off, "\\SystemRoot\\System32\\drivers\\nvlddmkm.sys");
    off += 4;
    memcpy(buf + off, "dxgkrnl.sys", 12);

    diag_crash_item item;
    memset(&item, 0, sizeof item);
    CHECK(diag_parse_dump_buffer(buf, 0x1400, &item));
    CHECK(item.dump_format == DIAG_DUMP_PAGEDU64);
    CHECK(!item.is_usermode_dump);
    CHECK(item.header_parsed);
    CHECK(item.bugcheck_code == 0x00000116u);
    CHECK(strcmp(item.bugcheck_hex, "0x00000116") == 0);
    CHECK(strcmp(item.bugcheck_name, "VIDEO_TDR_FAILURE") == 0);
    CHECK(item.param1 == 0xFFFF880112345678ULL);
    CHECK(item.param2 == 0xFFFFF802ABCDEF01ULL);
    CHECK(item.param3 == 0xFFFFFFFFC000009AULL);
    CHECK(item.param4 == 0x0000000000000004ULL);
    CHECK(item.os_major == 15u);
    CHECK(item.os_build == 26100u);
    CHECK(item.num_processors == 16u);
    CHECK(strcmp(item.arch, "x64") == 0);
    CHECK(item.timestamp == expected_ts);
    CHECK(strcmp(item.time_display, "2026-04-12 14:23:05") == 0);
    /* Non-core .sys driver must be prioritized over ntoskrnl.exe */
    CHECK(winkit_str_eq_ci(item.probable_driver, "nvlddmkm.sys"));
    CHECK(winkit_str_contains_ci(item.modules_list, "nvlddmkm.sys"));
    CHECK(winkit_str_contains_ci(item.modules_list, "dxgkrnl.sys"));
    CHECK(winkit_str_contains_ci(item.modules_list, "ntoskrnl.exe"));

    /* Synthetic 32-bit Kernel Dump (PAGEDUMP) */
    memset(buf, 0, 0x1400);
    memcpy(buf, "PAGEDUMP", 8);
    write_u32_le(buf + 0x008, 15u);
    write_u32_le(buf + 0x00C, 19045u);
    write_u32_le(buf + 0x020, 0x014Cu);     /* x86 */
    write_u32_le(buf + 0x024, 4u);
    write_u32_le(buf + 0x028, 0x0000000Au); /* IRQL_NOT_LESS_OR_EQUAL */
    write_u32_le(buf + 0x02C, 0x00000010u);
    write_u32_le(buf + 0x030, 0x00000002u);
    write_u32_le(buf + 0x034, 0x00000001u);
    write_u32_le(buf + 0x038, 0x804F1234u);
    write_u64_le(buf + 0xF98, filetime);
    memcpy(buf + 0x1100, "rt640x86.sys", 13);

    memset(&item, 0, sizeof item);
    CHECK(diag_parse_dump_buffer(buf, 0x1400, &item));
    CHECK(item.dump_format == DIAG_DUMP_PAGEDUMP);
    CHECK(item.bugcheck_code == 0x0000000Au);
    CHECK(strcmp(item.bugcheck_name, "IRQL_NOT_LESS_OR_EQUAL") == 0);
    CHECK(strcmp(item.arch, "x86") == 0);
    CHECK(item.os_build == 19045u);
    CHECK(item.param1 == 0x10ULL);
    CHECK(item.param4 == 0x804F1234ULL);
    CHECK(winkit_str_eq_ci(item.probable_driver, "rt640x86.sys"));

    free(buf);
}

static void test_mdmp_parser_and_bounds(void) {
    uint8_t buf[1024];
    memset(buf, 0, sizeof buf);

    /* MINIDUMP_HEADER at 0x00 (32 bytes) */
    memcpy(buf, "MDMP", 4);
    write_u16_le(buf + 0x04, 0xA793u);
    write_u32_le(buf + 0x08, 3u);            /* NumberOfStreams */
    write_u32_le(buf + 0x0C, 0x20u);         /* StreamDirectoryRva */
    write_u32_le(buf + 0x14, 1776245400u);   /* 2026-04-15 09:30:00 UTC */

    /* Directory at 0x20: 3 entries x 12 bytes = 36 bytes (0x20..0x44) */
    /* Stream 0: SystemInfoStream (7) at 0x50, size 32 */
    write_u32_le(buf + 0x20, 7u);
    write_u32_le(buf + 0x24, 32u);
    write_u32_le(buf + 0x28, 0x50u);

    /* Stream 1: ExceptionStream (6) at 0x80, size 64 */
    write_u32_le(buf + 0x2C, 6u);
    write_u32_le(buf + 0x30, 64u);
    write_u32_le(buf + 0x34, 0x80u);

    /* Stream 2: ModuleListStream (4) at 0x100, size 4 + 2*108 = 220 */
    write_u32_le(buf + 0x38, 4u);
    write_u32_le(buf + 0x3C, 220u);
    write_u32_le(buf + 0x40, 0x100u);

    /* SystemInfoStream payload at 0x50 */
    write_u16_le(buf + 0x50, 9u);            /* PROCESSOR_ARCHITECTURE_AMD64 */
    buf[0x50 + 6] = 8u;                      /* NumberOfProcessors */
    write_u32_le(buf + 0x50 + 8, 10u);       /* MajorVersion */
    write_u32_le(buf + 0x50 + 12, 0u);       /* MinorVersion */
    write_u32_le(buf + 0x50 + 16, 22631u);   /* BuildNumber */

    /* ExceptionStream payload at 0x80 */
    write_u32_le(buf + 0x80 + 8, 0xC0000005u);          /* ACCESS_VIOLATION */
    write_u64_le(buf + 0x80 + 24, 0x00007FF712345678ULL); /* ExceptionAddress */
    write_u32_le(buf + 0x80 + 32, 2u);                  /* NumberParameters */
    write_u64_le(buf + 0x80 + 40, 0x0000000000000001ULL);
    write_u64_le(buf + 0x80 + 48, 0x0000000000000000ULL);

    /* ModuleListStream payload at 0x100 */
    write_u32_le(buf + 0x100, 2u);
    /* Module 0: ntdll.dll name at 0x200 */
    write_u32_le(buf + 0x104 + 20, 0x200u);
    const char *m0 = "C:\\Windows\\System32\\ntdll.dll";
    write_u32_le(buf + 0x200, (uint32_t)(strlen(m0) * 2));
    write_utf16le_ascii(buf + 0x204, 120, m0);

    /* Module 1: renderer.dll name at 0x280 */
    write_u32_le(buf + 0x104 + 108 + 20, 0x280u);
    const char *m1 = "C:\\Program Files\\MyApp\\renderer.dll";
    write_u32_le(buf + 0x280, (uint32_t)(strlen(m1) * 2));
    write_utf16le_ascii(buf + 0x284, 120, m1);

    diag_crash_item item;
    memset(&item, 0, sizeof item);
    CHECK(diag_parse_dump_buffer(buf, sizeof buf, &item));
    CHECK(item.dump_format == DIAG_DUMP_MDMP);
    CHECK(item.is_usermode_dump);
    CHECK(item.bugcheck_code == 0xC0000005u);
    CHECK(strcmp(item.bugcheck_name, "ACCESS_VIOLATION") == 0);
    CHECK(item.param1 == 0x00007FF712345678ULL);
    CHECK(item.param2 == 1ULL);
    CHECK(item.os_build == 22631u);
    CHECK(item.num_processors == 8u);
    CHECK(strcmp(item.arch, "x64") == 0);
    CHECK(strcmp(item.time_display, "2026-04-15 09:30:00") == 0);
    CHECK(winkit_str_eq_ci(item.probable_driver, "renderer.dll"));
    CHECK(winkit_str_contains_ci(item.modules_list, "ntdll.dll"));
    CHECK(winkit_str_contains_ci(item.modules_list, "renderer.dll"));

    /* Strict bounds checks on truncated / malicious buffers */
    uint8_t tiny[16] = "PAGEDU641234567";
    CHECK(!diag_parse_dump_buffer(tiny, sizeof tiny, &item));
    CHECK(!diag_parse_dump_buffer(tiny, 4, &item));
    CHECK(!diag_parse_dump_buffer(NULL, 100, &item));

    uint8_t bad_mdmp[32];
    memset(bad_mdmp, 0, sizeof bad_mdmp);
    memcpy(bad_mdmp, "MDMP", 4);
    write_u32_le(bad_mdmp + 0x08, 0xFFFFFFFFu); /* Huge stream count */
    write_u32_le(bad_mdmp + 0x0C, 0xFFFFFFF0u); /* Overflowing RVA */
    CHECK(diag_parse_dump_buffer(bad_mdmp, sizeof bad_mdmp, &item));
    CHECK(item.dump_format == DIAG_DUMP_MDMP);
}

static void test_event_xml_parser_and_classifier(void) {
    diag_event_item ev;

    /* 1. Kernel-Power 41 with BugcheckCode=278 (0x116 VIDEO_TDR_FAILURE) */
    const char *xml_kp41 =
        "<Event xmlns='http://schemas.microsoft.com/win/2004/08/events/event'>"
        "  <System>"
        "    <Provider Name='Microsoft-Windows-Kernel-Power' Guid='{331c3b3a-2005-44c2-ac5e-77220c37d6b4}'/>"
        "    <EventID>41</EventID>"
        "    <Level>1</Level>"
        "    <TimeCreated SystemTime='2026-04-12T14:23:05.1234567Z'/>"
        "    <EventRecordID>18492</EventRecordID>"
        "    <Channel>System</Channel>"
        "    <Computer>WORKSTATION</Computer>"
        "  </System>"
        "  <EventData>"
        "    <Data Name='BugcheckCode'>278</Data>"
        "    <Data Name='BugcheckParameter1'>0xffffc00100000001</Data>"
        "    <Data Name='PowerButtonTimestamp'>0</Data>"
        "  </EventData>"
        "</Event>";
    CHECK(diag_parse_event_xml(xml_kp41, &ev));
    CHECK(ev.event_id == 41u);
    CHECK(ev.level == DIAG_LEVEL_CRITICAL);
    CHECK(ev.record_id == 18492u);
    CHECK(ev.category == DIAG_CAT_UNEXPECTED_SHUTDOWN);
    CHECK(strcmp(ev.channel, "System") == 0);
    CHECK(strcmp(ev.computer, "WORKSTATION") == 0);
    CHECK(strcmp(ev.time_display, "2026-04-12 14:23:05") == 0);
    CHECK(ev.bugcheck_code == 0x00000116u);
    CHECK(ev.bugcheck_param1 == 0xFFFFC00100000001ULL);
    CHECK(strstr(ev.summary, "VIDEO_TDR_FAILURE") != NULL);

    /* 2. Application Error 1000 (positional unnamed Data + entity unescaping) */
    const char *xml_app1000 =
        "<Event xmlns=\"http://schemas.microsoft.com/win/2004/08/events/event\">"
        "  <System>"
        "    <Provider Name=\"Application Error\"/>"
        "    <EventID Qualifiers=\"0\">1000</EventID>"
        "    <Level>2</Level>"
        "    <TimeCreated SystemTime=\"2026-04-13T08:15:30.0000000Z\"/>"
        "    <EventRecordID>9021</EventRecordID>"
        "    <Channel>Application</Channel>"
        "    <Computer>WORKSTATION</Computer>"
        "  </System>"
        "  <EventData>"
        "    <Data>MyGame&amp;Co.exe</Data>"
        "    <Data>1.4.2.0</Data>"
        "    <Data>65a1b2c3</Data>"
        "    <Data>nvwgf2umx.dll</Data>"
        "    <Data>31.0.15.5123</Data>"
        "    <Data>65a1b000</Data>"
        "    <Data>c0000005</Data>"
        "  </EventData>"
        "</Event>";
    CHECK(diag_parse_event_xml(xml_app1000, &ev));
    CHECK(ev.event_id == 1000u);
    CHECK(ev.level == DIAG_LEVEL_ERROR);
    CHECK(ev.category == DIAG_CAT_APP_CRASH);
    CHECK(strcmp(ev.fault_app, "MyGame&Co.exe") == 0);
    CHECK(strcmp(ev.fault_module, "nvwgf2umx.dll") == 0);
    CHECK(strcmp(ev.fault_exception, "c0000005") == 0);
    CHECK(strstr(ev.summary, "MyGame&Co.exe") != NULL);
    CHECK(strstr(ev.summary, "nvwgf2umx.dll") != NULL);

    /* 3. Disk bad block Error (EventID 7) */
    const char *xml_disk =
        "<Event><System>"
        "  <Provider Name='disk'/>"
        "  <EventID Qualifiers='49156'>7</EventID>"
        "  <Level>2</Level>"
        "  <TimeCreated SystemTime='2026-04-14T01:02:03Z'/>"
        "  <EventRecordID>5501</EventRecordID>"
        "  <Channel>System</Channel>"
        "</System><EventData>"
        "  <Data>\\Device\\Harddisk0\\DR0</Data>"
        "</EventData></Event>";
    CHECK(diag_parse_event_xml(xml_disk, &ev));
    CHECK(ev.event_id == 7u);
    CHECK(ev.category == DIAG_CAT_DISK_NTFS);
    CHECK(strstr(ev.summary, "Bad block") != NULL);
    CHECK(strstr(ev.summary, "Harddisk0") != NULL);

    /* 4. WHEA-Logger Hardware Error (EventID 18) */
    const char *xml_whea =
        "<Event><System>"
        "  <Provider Name='Microsoft-Windows-WHEA-Logger'/>"
        "  <EventID>18</EventID>"
        "  <Level>2</Level>"
        "  <TimeCreated SystemTime='2026-04-14T02:00:00Z'/>"
        "  <EventRecordID>5502</EventRecordID>"
        "  <Channel>System</Channel>"
        "</System><EventData>"
        "  <Data Name='ApicId'>12</Data>"
        "</EventData></Event>";
    CHECK(diag_parse_event_xml(xml_whea, &ev));
    CHECK(ev.category == DIAG_CAT_HARDWARE_WHEA);
    CHECK(strstr(ev.summary, "Machine Check") != NULL);
    CHECK(strstr(ev.summary, "12") != NULL);

    /* 5. BugCheck 1001 + conversion to diag_crash_item */
    const char *xml_bc1001 =
        "<Event><System>"
        "  <Provider Name='Microsoft-Windows-WER-SystemErrorReporting'/>"
        "  <EventID Qualifiers='16384'>1001</EventID>"
        "  <Level>2</Level>"
        "  <TimeCreated SystemTime='2026-04-14T03:04:05Z'/>"
        "  <EventRecordID>5503</EventRecordID>"
        "  <Channel>System</Channel>"
        "</System><EventData>"
        "  <Data Name='param1'>0x0000001a (0x0000000000041792, 0xfffff78000000000, 0x0000000000000004, 0x0000000000000000)</Data>"
        "  <Data Name='param2'>C:\\Windows\\Minidump\\041426-12345-01.dmp</Data>"
        "  <Data Name='param3'>8d5a1234-9b00-4c11-a222-112233445566</Data>"
        "</EventData></Event>";
    CHECK(diag_parse_event_xml(xml_bc1001, &ev));
    CHECK(ev.event_id == 1001u);
    CHECK(ev.category == DIAG_CAT_UNEXPECTED_SHUTDOWN);
    CHECK(ev.bugcheck_code == 0x0000001Au);
    CHECK(ev.bugcheck_param1 == 0x41792ULL);
    CHECK(ev.bugcheck_param2 == 0xFFFFF78000000000ULL);
    CHECK(ev.bugcheck_param3 == 4ULL);
    CHECK(strstr(ev.summary, "MEMORY_MANAGEMENT") != NULL);

    diag_crash_item bc_crash;
    CHECK(diag_event_to_bugcheck_crash(&ev, &bc_crash));
    CHECK(bc_crash.source == DIAG_CRASH_EVENTLOG_BUGCHECK);
    CHECK(bc_crash.bugcheck_code == 0x0000001Au);
    CHECK(strcmp(bc_crash.bugcheck_name, "MEMORY_MANAGEMENT") == 0);
    CHECK(strcmp(bc_crash.dump_filename, "041426-12345-01.dmp") == 0);
    CHECK(strcmp(bc_crash.report_id, "8d5a1234-9b00-4c11-a222-112233445566") == 0);

    /* 6. Service Control Manager 7031 */
    const char *xml_scm =
        "<Event><System>"
        "  <Provider Name='Service Control Manager'/>"
        "  <EventID Qualifiers='49152'>7031</EventID>"
        "  <Level>2</Level>"
        "  <TimeCreated SystemTime='2026-04-14T04:05:06Z'/>"
        "  <EventRecordID>5504</EventRecordID>"
        "  <Channel>System</Channel>"
        "</System><EventData>"
        "  <Data Name='param1'>Print Spooler</Data>"
        "  <Data Name='param2'>1</Data>"
        "</EventData></Event>";
    CHECK(diag_parse_event_xml(xml_scm, &ev));
    CHECK(ev.category == DIAG_CAT_DRIVER_SERVICE);
    CHECK(strstr(ev.summary, "Print Spooler") != NULL);

    /* 7. Classifier matrix & invalid XML rejection */
    CHECK(diag_classify_event("System", "Microsoft-Windows-Kernel-Power", 41u) == DIAG_CAT_UNEXPECTED_SHUTDOWN);
    CHECK(diag_classify_event("Application", "Application Hang", 1002u) == DIAG_CAT_APP_CRASH);
    CHECK(diag_classify_event("System", "stornvme", 129u) == DIAG_CAT_DISK_NTFS);
    CHECK(diag_classify_event("System", "Display", 4101u) == DIAG_CAT_DRIVER_SERVICE);
    CHECK(diag_classify_event("Application", "RandomApp", 999u) == DIAG_CAT_OTHER);

    CHECK(!diag_parse_event_xml("", &ev));
    CHECK(!diag_parse_event_xml("<NotAnEvent/>", &ev));
    CHECK(!diag_parse_event_xml(NULL, &ev));
}

static void test_summary_and_report_exports(void) {
    diag_crash_list crashes;
    diag_event_list events;
    diag_crash_list_init(&crashes);
    diag_event_list_init(&events);

    diag_crash_item c1 = { 0 };
    snprintf(c1.id, sizeof c1.id, "C:\\Windows\\Minidump\\041426-1000-01.dmp");
    c1.source = DIAG_CRASH_MINIDUMP;
    c1.dump_format = DIAG_DUMP_PAGEDU64;
    c1.bugcheck_code = 0x00000133u;
    c1.param1 = 0x1ULL;
    c1.param2 = 0x1E00ULL;
    c1.os_build = 26100u;
    c1.num_processors = 16u;
    c1.timestamp = 1776150000;
    snprintf(c1.time_display, sizeof c1.time_display, "2026-04-14 07:00:00");
    snprintf(c1.arch, sizeof c1.arch, "x64");
    snprintf(c1.probable_driver, sizeof c1.probable_driver, "stornvme.sys");
    snprintf(c1.modules_list, sizeof c1.modules_list, "stornvme.sys, ntoskrnl.exe");
    snprintf(c1.dump_path, sizeof c1.dump_path, "C:\\Windows\\Minidump\\041426-1000-01.dmp");
    snprintf(c1.dump_filename, sizeof c1.dump_filename, "041426-1000-01.dmp");
    c1.dump_size_bytes = 1048576u;
    c1.dump_exists = true;
    diag_crash_populate_bugcheck_meta(&c1);
    CHECK(diag_crash_list_push(&crashes, &c1));

    diag_event_item e1 = { 0 };
    snprintf(e1.id, sizeof e1.id, "System:100");
    e1.record_id = 100u;
    e1.event_id = 41u;
    e1.level = DIAG_LEVEL_CRITICAL;
    e1.category = DIAG_CAT_UNEXPECTED_SHUTDOWN;
    e1.timestamp = 1776150010;
    snprintf(e1.time_display, sizeof e1.time_display, "2026-04-14 07:00:10");
    snprintf(e1.channel, sizeof e1.channel, "System");
    snprintf(e1.provider, sizeof e1.provider, "Microsoft-Windows-Kernel-Power");
    snprintf(e1.summary, sizeof e1.summary, "Unexpected reboot after BugCheck 0x00000133");
    CHECK(diag_event_list_push(&events, &e1));

    diag_event_item e2 = { 0 };
    snprintf(e2.id, sizeof e2.id, "Application:200");
    e2.record_id = 200u;
    e2.event_id = 1000u;
    e2.level = DIAG_LEVEL_ERROR;
    e2.category = DIAG_CAT_APP_CRASH;
    e2.timestamp = 1776150020;
    snprintf(e2.time_display, sizeof e2.time_display, "2026-04-14 07:00:20");
    snprintf(e2.channel, sizeof e2.channel, "Application");
    snprintf(e2.provider, sizeof e2.provider, "Application Error");
    snprintf(e2.fault_app, sizeof e2.fault_app, "app.exe");
    snprintf(e2.summary, sizeof e2.summary, "Faulting app: app.exe");
    CHECK(diag_event_list_push(&events, &e2));

    diag_summary sum;
    diag_compute_summary(&crashes, &events, true, 512ULL * 1024ULL * 1024ULL, &sum);
    CHECK(sum.total_minidumps == 1);
    CHECK(sum.memory_dmp_exists);
    CHECK(sum.total_crashes == 1);
    CHECK(strcmp(sum.last_bsod_display, "2026-04-14 07:00:00") == 0);
    CHECK(strcmp(sum.last_bsod_name, "DPC_WATCHDOG_VIOLATION") == 0);
    CHECK(sum.kp41_count == 1);
    CHECK(sum.app_crash_count == 1);
    CHECK(sum.critical_events == 1);
    CHECK(sum.error_events == 1);
    CHECK(sum.warning_events == 0);

    /* JSON Export round-trip check */
    char *json = diag_export_report_json(&sum, &crashes, &events);
    CHECK(json != NULL);
    if (json) {
        yyjson_doc *doc = yyjson_read(json, strlen(json), 0);
        CHECK(doc != NULL);
        if (doc) {
            yyjson_val *root = yyjson_doc_get_root(doc);
            CHECK(yyjson_get_int(yyjson_obj_get(root, "schema_version")) == 1);
            yyjson_val *jsum = yyjson_obj_get(root, "summary");
            CHECK(yyjson_get_uint(yyjson_obj_get(jsum, "total_minidumps")) == 1);
            CHECK(yyjson_get_uint(yyjson_obj_get(jsum, "kernel_power_41_count")) == 1);
            CHECK(yyjson_get_bool(yyjson_obj_get(jsum, "memory_dmp_exists")) == true);
            yyjson_val *jc = yyjson_obj_get(root, "crashes");
            CHECK(yyjson_arr_size(jc) == 1);
            yyjson_val *je = yyjson_obj_get(root, "events");
            CHECK(yyjson_arr_size(je) == 2);
            yyjson_doc_free(doc);
        }
        free(json);
    }

    /* Markdown Export check */
    char *md = diag_export_report_markdown(&sum, &crashes, &events);
    CHECK(md != NULL);
    if (md) {
        CHECK(strstr(md, "# WinKit Crash & Event Log Diagnostics Report") != NULL);
        CHECK(strstr(md, "DPC_WATCHDOG_VIOLATION") != NULL);
        CHECK(strstr(md, "stornvme.sys") != NULL);
        CHECK(strstr(md, "Microsoft-Windows-Kernel-Power") != NULL);
        CHECK(strstr(md, "MEMORY.DMP present:** Yes") != NULL);
        free(md);
    }

    /* Clipboard formatters */
    char *clip_c = diag_format_crash_clipboard(&c1);
    CHECK(clip_c != NULL && strstr(clip_c, "DPC_WATCHDOG_VIOLATION") != NULL &&
          strstr(clip_c, "stornvme.sys") != NULL);
    free(clip_c);

    char *clip_e = diag_format_event_clipboard(&e1);
    CHECK(clip_e != NULL && strstr(clip_e, "Microsoft-Windows-Kernel-Power") != NULL &&
          strstr(clip_e, "41") != NULL);
    free(clip_e);

    diag_crash_list_free(&crashes);
    diag_event_list_free(&events);
}

static void test_service_and_page_lifecycle(void) {
    /* Screenshot mode must not auto-start background scanning */
    diag_page_state page;
    diag_page_init(&page, true, NULL);
    CHECK(page.service != NULL);
    CHECK(!diag_service_is_busy(page.service));
    CHECK(diag_page_sidebar_badge(&page) == NULL);
    diag_page_focus_search(&page);
    CHECK(page.focus_search_pending);
    diag_page_shutdown(&page);

    /* Real live scan smoke test (exercises wevtapi EvtQuery/EvtNext/EvtRender cleanly) */
    diag_service *svc = diag_service_create(NULL);
    CHECK(svc != NULL);
    if (svc) {
        diag_service_request_scan_all(svc);
        ULONGLONG start = GetTickCount64();
        diag_service_status st = { 0 };
        for (;;) {
            diag_service_get_status(svc, &st);
            if (st.crashes_loaded && st.events_loaded && !diag_service_is_busy(svc)) break;
            if (GetTickCount64() - start > 8000ULL) break;
            Sleep(25);
        }
        CHECK(st.crashes_loaded);
        CHECK(st.events_loaded);
        CHECK(!diag_service_is_busy(svc));

        diag_crash_list crashes;
        diag_event_list events;
        diag_crash_list_init(&crashes);
        diag_event_list_init(&events);
        CHECK(diag_service_copy_crashes(svc, &crashes));
        CHECK(diag_service_copy_events(svc, &events));
        CHECK(events.count <= 250);
        diag_crash_list_free(&crashes);
        diag_event_list_free(&events);
        diag_service_destroy(svc);
    }
}

static void test_diag_page_headless_render(void) {
    diag_page_state page;
    diag_page_init(&page, true, NULL);
    page.status.crashes_loaded = true;
    page.status.events_loaded = true;

    cui_ctx *ui = cui_create(NULL);
    CHECK(ui != NULL);
    if (!ui) {
        diag_page_shutdown(&page);
        return;
    }
    cui_set_reduced_motion(ui, true);

    /* Render empty states on both tabs */
    cui_set_viewport(ui, 1120.0f, 760.0f, 1.0f);
    for (int tab = 0; tab < DIAG_TAB_COUNT; ++tab) {
        page.active_tab = tab;
        cui_begin_frame(ui, 1.0f / 60.0f);
        diag_page_draw(&page, ui, NULL, false);
        cui_end_frame(ui);
    }

    /* Populate synthetic crashes and events */
    diag_crash_item c1 = { 0 };
    snprintf(c1.id, sizeof c1.id, "C:\\Windows\\Minidump\\041426-1000-01.dmp");
    c1.source = DIAG_CRASH_MINIDUMP;
    c1.dump_format = DIAG_DUMP_PAGEDU64;
    c1.bugcheck_code = 0x00000116u;
    c1.param1 = 0xFFFF880100000001ULL;
    c1.os_build = 26100u;
    c1.num_processors = 16u;
    c1.timestamp = 1776150000;
    snprintf(c1.time_display, sizeof c1.time_display, "2026-04-14 07:00:00");
    snprintf(c1.arch, sizeof c1.arch, "x64");
    snprintf(c1.probable_driver, sizeof c1.probable_driver, "nvlddmkm.sys");
    snprintf(c1.modules_list, sizeof c1.modules_list, "nvlddmkm.sys, dxgkrnl.sys");
    snprintf(c1.dump_path, sizeof c1.dump_path, "C:\\Windows\\Minidump\\041426-1000-01.dmp");
    snprintf(c1.dump_filename, sizeof c1.dump_filename, "041426-1000-01.dmp");
    c1.dump_size_bytes = 2097152u;
    c1.dump_exists = true;
    c1.header_parsed = true;
    diag_crash_populate_bugcheck_meta(&c1);
    diag_crash_list_push(&page.crashes, &c1);

    diag_crash_item c2 = { 0 };
    snprintf(c2.id, sizeof c2.id, "C:\\Windows\\Minidump\\041026-9999-01.dmp");
    c2.source = DIAG_CRASH_MINIDUMP;
    c2.access_denied = true;
    c2.dump_exists = true;
    c2.timestamp = 1775800000;
    snprintf(c2.time_display, sizeof c2.time_display, "2026-04-10 05:46:40");
    snprintf(c2.dump_path, sizeof c2.dump_path, "C:\\Windows\\Minidump\\041026-9999-01.dmp");
    snprintf(c2.dump_filename, sizeof c2.dump_filename, "041026-9999-01.dmp");
    diag_crash_populate_bugcheck_meta(&c2);
    diag_crash_list_push(&page.crashes, &c2);

    diag_event_item e1 = { 0 };
    const char *xml_kp41 =
        "<Event><System><Provider Name='Microsoft-Windows-Kernel-Power'/>"
        "<EventID>41</EventID><Level>1</Level>"
        "<TimeCreated SystemTime='2026-04-14T07:01:00Z'/>"
        "<EventRecordID>401</EventRecordID><Channel>System</Channel>"
        "<Computer>TEST-PC</Computer></System>"
        "<EventData><Data Name='BugcheckCode'>278</Data></EventData></Event>";
    CHECK(diag_parse_event_xml(xml_kp41, &e1));
    diag_event_list_push(&page.events, &e1);

    diag_event_item e2 = { 0 };
    const char *xml_app =
        "<Event><System><Provider Name='Application Error'/>"
        "<EventID>1000</EventID><Level>2</Level>"
        "<TimeCreated SystemTime='2026-04-14T08:00:00Z'/>"
        "<EventRecordID>402</EventRecordID><Channel>Application</Channel>"
        "<Computer>TEST-PC</Computer></System>"
        "<EventData><Data Name='AppName'>editor.exe</Data>"
        "<Data Name='ModuleName'>ui.dll</Data></EventData></Event>";
    CHECK(diag_parse_event_xml(xml_app, &e2));
    diag_event_list_push(&page.events, &e2);

    diag_compute_summary(&page.crashes, &page.events, true, 128ULL * 1024ULL * 1024ULL, &page.summary);
    const char *badge = diag_page_sidebar_badge(&page);
    CHECK(badge != NULL && strcmp(badge, "3") == 0); /* 2 crashes + 1 critical event */

    /* Render wide & narrow in light & dark themes across both tabs */
    static const float widths[] = { 1120.0f, 520.0f };
    static const cui_theme_mode themes[] = { CUI_THEME_LIGHT, CUI_THEME_DARK };
    for (int t = 0; t < 2; ++t) {
        cui_set_theme(ui, themes[t]);
        for (int w = 0; w < 2; ++w) {
            cui_set_viewport(ui, widths[w], 760.0f, 1.0f);
            for (int tab = 0; tab < DIAG_TAB_COUNT; ++tab) {
                page.active_tab = tab;
                cui_begin_frame(ui, 1.0f / 60.0f);
                diag_page_draw(&page, ui, NULL, widths[w] < 640.0f);
                cui_end_frame(ui);
            }
        }
    }

    /* Render Crash Inspector sheet */
    cui_set_viewport(ui, 1120.0f, 760.0f, 1.0f);
    page.inspector_open = true;
    page.inspect_kind = DIAG_INSPECT_CRASH;
    snprintf(page.inspect_id, sizeof page.inspect_id, "%s", c1.id);
    cui_begin_frame(ui, 1.0f / 60.0f);
    diag_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    /* Render Access-Denied Crash Inspector sheet */
    snprintf(page.inspect_id, sizeof page.inspect_id, "%s", c2.id);
    cui_begin_frame(ui, 1.0f / 60.0f);
    diag_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    /* Render Event Detail Inspector sheet with Raw XML expanded */
    page.active_tab = DIAG_TAB_EVENTS;
    page.inspect_kind = DIAG_INSPECT_EVENT;
    snprintf(page.inspect_id, sizeof page.inspect_id, "%s", e1.id);
    page.event_raw_xml_open = true;
    cui_begin_frame(ui, 1.0f / 60.0f);
    diag_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    cui_destroy(ui);
    diag_page_shutdown(&page);
}

int main(void) {
    test_bugcheck_catalog();
    test_pagedu64_and_pagedump_parser();
    test_mdmp_parser_and_bounds();
    test_event_xml_parser_and_classifier();
    test_summary_and_report_exports();
    test_service_and_page_lifecycle();
    test_diag_page_headless_render();

    if (failures > 0) {
        fprintf(stderr, "diag_tests: %d failure(s)\n", failures);
        return 1;
    }
    printf("diag_tests: all tests passed!\n");
    return 0;
}
