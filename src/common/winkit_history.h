#ifndef WINKIT_HISTORY_H
#define WINKIT_HISTORY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    WINKIT_HISTORY_MAX_ENTRIES = 500,
};

typedef struct {
    uint64_t id;
    int64_t timestamp;
    char time_display[32];
    char module[32];
    char page_slug[32];
    char action[96];
    char detail[256];
    char undo_hint[160];
    bool success;
} winkit_history_entry;

/* Initialize persistent history storage in settings_dir (creates history.json on write). */
void winkit_history_init(const char *settings_dir);
void winkit_history_shutdown(void);

/* Append a completed action to the in-memory log and persist atomically to disk.
 * Safe to call from any worker or UI thread (no-op if not initialized, still keeps in-memory ring). */
void winkit_history_record(const char *module,
                           const char *page_slug,
                           const char *action,
                           const char *detail,
                           const char *undo_hint,
                           bool success);

/* Copy up to cap newest-first entries into out. Returns count copied.
 * If total_out is non-NULL, stores the total stored entry count. */
size_t winkit_history_snapshot(winkit_history_entry *out, size_t cap, size_t *total_out);

/* Monotonically increasing revision counter bumped on record/clear/init. */
uint64_t winkit_history_generation(void);

/* Clear all history entries and persist empty log. */
void winkit_history_clear(void);

/* Export full history as pretty-printed JSON (caller must free()). */
char *winkit_history_export_json(void);

/* Pure JSON helpers (unit-testable). */
char *winkit_history_serialize_json(const winkit_history_entry *entries, size_t count);
size_t winkit_history_parse_json(const char *json, winkit_history_entry *out, size_t cap);

#endif
