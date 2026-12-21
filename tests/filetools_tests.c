#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0A00
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>
#include "filetools_model.h"
#include "filetools_service.h"
#include "winkit_common.h"

#include <direct.h>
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

static void test_protected_path_guard(void) {
    char reason[192];

    CHECK(filetools_is_protected_path(NULL, reason, sizeof reason));
    CHECK(filetools_is_protected_path("", reason, sizeof reason));
    CHECK(filetools_is_protected_path("C:\\", reason, sizeof reason));
    CHECK(filetools_is_protected_path("C:", reason, sizeof reason));
    CHECK(filetools_is_protected_path("D:\\", reason, sizeof reason));
    CHECK(filetools_is_protected_path("C:\\Windows", reason, sizeof reason));
    CHECK(filetools_is_protected_path("c:/windows/", reason, sizeof reason));
    CHECK(filetools_is_protected_path("C:\\Windows\\System32", reason, sizeof reason));
    CHECK(filetools_is_protected_path("C:\\Users", reason, sizeof reason));
    CHECK(filetools_is_protected_path("C:\\Users\\Alice", reason, sizeof reason));
    CHECK(filetools_is_protected_path("C:\\Program Files", reason, sizeof reason));
    CHECK(filetools_is_protected_path("C:\\Program Files (x86)", reason, sizeof reason));
    CHECK(filetools_is_protected_path("C:\\Program Files\\WindowsApps", reason, sizeof reason));
    CHECK(filetools_is_protected_path("C:\\ProgramData", reason, sizeof reason));
    CHECK(filetools_is_protected_path("C:\\ProgramData\\Microsoft", reason, sizeof reason));
    CHECK(filetools_is_protected_path("C:\\System Volume Information", reason, sizeof reason));
    CHECK(filetools_is_protected_path("C:\\$Recycle.Bin", reason, sizeof reason));
    CHECK(filetools_is_protected_path("C:\\pagefile.sys", reason, sizeof reason));
    CHECK(filetools_is_protected_path("\\\\?\\C:\\Windows", reason, sizeof reason));

    CHECK(filetools_is_protected_path("relative\\folder", reason, sizeof reason));
    CHECK(filetools_is_protected_path("\\\\server\\share\\file.txt", reason, sizeof reason));
    CHECK(filetools_is_protected_path("C:\\Users\\Alice\\Games\\..\\..\\Windows", reason, sizeof reason));

    CHECK(!filetools_is_protected_path("C:\\Users\\Alice\\Games", reason, sizeof reason));
    CHECK(!filetools_is_protected_path("C:\\Users\\Alice\\Downloads\\locked.dll", reason, sizeof reason));
    CHECK(!filetools_is_protected_path("C:\\Users\\Alice\\AppData\\Local\\Temp\\test_dir", reason, sizeof reason));
    CHECK(!filetools_is_protected_path("D:\\Projects\\WinKit", reason, sizeof reason));
    CHECK(!filetools_is_protected_path("C:\\Program Files\\MyGame", reason, sizeof reason));
    CHECK(!filetools_is_protected_path("C:\\Temp\\sample.bin", reason, sizeof reason));
}

static void test_critical_process_guard(void) {
    const uint32_t self_pid = 4242;

    CHECK(filetools_is_critical_process(0, self_pid, "System Idle Process", "", FILETOOLS_PROC_APPLICATION));
    CHECK(filetools_is_critical_process(4, self_pid, "System", "", FILETOOLS_PROC_APPLICATION));
    CHECK(filetools_is_critical_process(self_pid, self_pid, "winkit.exe", "C:\\WinKit\\winkit.exe", FILETOOLS_PROC_APPLICATION));
    CHECK(filetools_is_critical_process(1234, self_pid, "Anything", "C:\\app.exe", FILETOOLS_PROC_CRITICAL));
    CHECK(filetools_is_critical_process(500, self_pid, "csrss.exe", "C:\\Windows\\System32\\csrss.exe", FILETOOLS_PROC_APPLICATION));
    CHECK(filetools_is_critical_process(501, self_pid, "wininit.exe", "", FILETOOLS_PROC_APPLICATION));
    CHECK(filetools_is_critical_process(502, self_pid, "Local Security Authority", "C:\\Windows\\System32\\lsass.exe", FILETOOLS_PROC_SERVICE));
    CHECK(filetools_is_critical_process(503, self_pid, "smss.exe", "", FILETOOLS_PROC_APPLICATION));
    CHECK(filetools_is_critical_process(504, self_pid, "System", "", FILETOOLS_PROC_UNKNOWN));
    CHECK(filetools_is_critical_process(505, self_pid, "winlogon.exe", "", FILETOOLS_PROC_APPLICATION));
    CHECK(filetools_is_critical_process(506, self_pid, "services.exe", "", FILETOOLS_PROC_SERVICE));

    CHECK(!filetools_is_critical_process(8000, self_pid, "Notepad", "C:\\Windows\\System32\\notepad.exe", FILETOOLS_PROC_APPLICATION));
    CHECK(!filetools_is_critical_process(8001, self_pid, "Visual Studio Code", "C:\\Users\\Alice\\AppData\\Local\\Programs\\VSCode\\Code.exe", FILETOOLS_PROC_APPLICATION));
    CHECK(!filetools_is_critical_process(8002, self_pid, "Windows Explorer", "C:\\Windows\\explorer.exe", FILETOOLS_PROC_EXPLORER));
}

static void test_live_lock_scan(void) {
    const char *tmp = getenv("TEMP");
    if (!tmp || !tmp[0]) tmp = ".";

    char root[512];
    snprintf(root, sizeof root, "%s\\winkit_ft_test_%d_%lu",
             tmp, (int)_getpid(), (unsigned long)GetTickCount());
    CHECK(_mkdir(root) == 0);

    char test_file[600];
    snprintf(test_file, sizeof test_file, "%s\\payload.bin", root);
    FILE *fp = fopen(test_file, "wb");
    CHECK(fp != NULL);
    if (fp) {
        fwrite("abc", 1, 3, fp);
        fclose(fp);
    }

    char err[256] = { 0 };
    HANDLE h_lock = CreateFileA(test_file, GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE,
                                NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(h_lock != INVALID_HANDLE_VALUE);
    if (h_lock != INVALID_HANDLE_VALUE) {
        filetools_lock_list locks;
        filetools_lock_list_init(&locks);
        size_t scanned = 0;
        bool truncated = false;
        CHECK(filetools_scan_locks_sync(test_file, &locks, &scanned, &truncated, err, sizeof err));
        CHECK(scanned == 1);
        uint32_t my_pid = (uint32_t)GetCurrentProcessId();
        for (size_t i = 0; i < locks.count; ++i) {
            if (locks.items[i].pid == my_pid) {
                CHECK(locks.items[i].is_critical_blocked);
            }
        }
        filetools_lock_list_free(&locks);
        CloseHandle(h_lock);
    }

    remove(test_file);
    _rmdir(root);
}

int main(void) {
    test_protected_path_guard();
    test_critical_process_guard();
    test_live_lock_scan();

    if (failures > 0) {
        fprintf(stderr, "filetools_tests: %d failure(s)\n", failures);
        return 1;
    }
    printf("filetools_tests: all passed\n");
    return 0;
}
