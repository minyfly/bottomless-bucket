#include "modloader.h"
#include "pad.h"
#include "refill.h"
#include "settings_cleanup.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char mod_id[] = "bottomless_bucket";
static const char mod_version[] = "1.0.0";
static const char toggle_setting[] = "toggle bottomless bucket";
static const char pad_setting[] = "controller toggle";
static const char developer_setting[] = "developer mode";
static const char batch_setting[] = "grains per batch";

static const MLApi* loader;
static uintptr_t active_site;
static bool wanted;   /* the player's on/off choice, kept while out of the loader (0.6.5) */
static bool enabled;  /* running: wanted and driving a large loader */
static ULONGLONG next_options_read;
static char toggle_key[32];
static PadBinding pad;
static char pad_text[64] = "\x01";  /* last parsed setting text; starts unmatchable so the first read parses */
static bool pad_missing_logged;

static bool setting_text(const char* name, char* text, int size) {
    text[0] = '\0';
    return loader->Setting(mod_id, name, text, size) && text[0];
}

static bool setting_on(const char* name, bool fallback) {
    char text[32];
    if (!setting_text(name, text, sizeof text)) {
        return fallback;
    }
    if (!_stricmp(text, "on") || !_stricmp(text, "true") || !_stricmp(text, "yes") || !strcmp(text, "1")) {
        return true;
    }
    if (!_stricmp(text, "off") || !_stricmp(text, "false") || !_stricmp(text, "no") || !strcmp(text, "0")) {
        return false;
    }
    return fallback;
}

static float setting_number(const char* name, float fallback, float low, float high) {
    char text[32];
    char* end = NULL;
    if (!setting_text(name, text, sizeof text)) {
        return fallback;
    }
    float value = strtof(text, &end);
    return end != text && value >= low && value <= high ? value : fallback;
}

/* Re-parse the controller binding only when its text changes, so a held button keeps its press state. */
static void read_pad_setting(void) {
    char text[64];
    setting_text(pad_setting, text, sizeof text);
    if (!strcmp(text, pad_text)) {
        return;
    }
    snprintf(pad_text, sizeof pad_text, "%s", text);
    if (pad_parse(text, &pad)) {
        loader->Log(mod_id, "controller=%s", pad.count ? pad.label : "none");
    } else {
        loader->Log(mod_id, "controller=unreadable text=\"%s\" (use names like Down, Back+A, hold Y, none)", text);
    }
}

/* The loader reads the INI live. Pick up edits about once a second and log what changed. */
static void read_options(bool force) {
    ULONGLONG now = GetTickCount64();
    if (!force && now < next_options_read) {
        return;
    }
    next_options_read = now + 1000;
    RefillOptions next = refill_options;
    next.developer = setting_on(developer_setting, next.developer);
    next.batch_size = (int)setting_number(batch_setting, (float)next.batch_size, 1.0f, 256.0f);
    if (force || next.developer != refill_options.developer || next.batch_size != refill_options.batch_size) {
        refill_options = next;
        loader->Log(mod_id, "options grains_per_batch=%d developer_mode=%s", next.batch_size,
                    next.developer ? "on" : "off");
    }
    read_pad_setting();
    loader->KeyName(mod_id, toggle_setting, toggle_key, sizeof toggle_key);
}

/* Remove rows of retired settings from mod_configs\bottomless_bucket.ini and refresh out-of-date notes above the
   current ones (settings_cleanup.c). The loader keeps
   the file beside dirttown.exe and rereads it on change. Runs on the first tick, after the loader has written its
   rows; a failure only logs, and the rows stay harmless. Writes a temp file and swaps it in, so the loader never
   reads half a file. */
static void tidy_settings_file(void) {
    enum { max_size = 64 * 1024 };
    wchar_t path[MAX_PATH], temp[MAX_PATH + 8];
    DWORD length = GetModuleFileNameW(NULL, path, MAX_PATH);
    wchar_t* slash = length && length < MAX_PATH ? wcsrchr(path, L'\\') : NULL;
    if (!slash || _snwprintf(slash + 1, MAX_PATH - (size_t)(slash + 1 - path), L"mod_configs\\%hs.ini", mod_id) < 0 ||
        _snwprintf(temp, sizeof temp / sizeof temp[0], L"%ls.tmp", path) < 0) {
        return;
    }
    path[MAX_PATH - 1] = temp[MAX_PATH + 7] = L'\0';

    static char in[max_size], out[2 * max_size];  /* notes can grow */
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return;  /* no file yet: nothing to tidy */
    }
    DWORD size = 0;
    BOOL read = ReadFile(file, in, max_size, &size, NULL);
    CloseHandle(file);
    if (!read || size >= max_size) {
        return;
    }
    size_t kept = 0;
    static TidyReport report;
    if (!settings_tidy(in, size, out, sizeof out, &kept, &report) || (!report.dropped && !report.refreshed)) {
        return;
    }
    file = CreateFileW(temp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD wrote = 0;
    BOOL ok = file != INVALID_HANDLE_VALUE && WriteFile(file, out, (DWORD)kept, &wrote, NULL) && wrote == kept;
    if (file != INVALID_HANDLE_VALUE) {
        CloseHandle(file);
    }
    if (ok && MoveFileExW(temp, path, MOVEFILE_REPLACE_EXISTING)) {
        loader->Log(mod_id, "settings: removed=%d (%s) notes_refreshed=%d (%s)", report.dropped,
                    report.dropped ? report.dropped_names : "none", report.refreshed,
                    report.refreshed ? report.refreshed_names : "none");
    } else {
        loader->Log(mod_id, "settings: could not tidy the file (error %lu); old rows are ignored", GetLastError());
        DeleteFileW(temp);
    }
}

/* One poll of the controller binding. True on a press (or completed hold). */
static bool pad_pressed(void) {
    if (!pad.count) {
        return false;
    }
    uint16_t buttons;
    uint8_t left, right;
    if (!pad_read(&buttons, &left, &right)) {
        if (!pad_missing_logged) {
            pad_missing_logged = true;
            loader->Log(mod_id, "controller=unavailable reason=xinput-not-found; keyboard toggle still works");
        }
        return false;
    }
    return pad_step(&pad, buttons, left, right, GetTickCount64());
}

static void apply_mode(ModeChange change, const char* reason, const char* machine_name) {
    const char* machine = machine_name[0] ? machine_name : "none";
    switch (change) {
    case mode_switched_on:
    case mode_switched_off:
        reset_refill();
        loader->Toast(enabled ? "Bottomless Bucket on" : "Bottomless Bucket off");
        loader->Log(mod_id, "mode=%s reason=%s controlled=%s refill=%s", enabled ? "on" : "off", reason, machine,
                    enabled ? "waiting-for-bucket" : "inactive");
        break;
    case mode_paused:
        // A fresh target on return: the load may have changed while away.
        reset_refill();
        loader->Log(mod_id, "mode=paused reason=left-loader controlled=%s refill=inactive", machine);
        break;
    case mode_resumed:
        reset_refill();
        loader->Log(mod_id, "mode=on reason=back-in-loader controlled=%s refill=waiting-for-bucket", machine);
        break;
    case mode_needs_loader:
        // Silent: D-pad Down has its own default uses outside the loader (stake height on foot,
        // dozer blade pitch, lean, photo zoom), so a press there must not show anything.
    case mode_unchanged:
        break;
    }
}

static void format_count(size_t value, char* out, size_t size) {
    if (value >= 1000) {
        snprintf(out, size, "%zu,%03zu", value / 1000, value % 1000);
    } else {
        snprintf(out, size, "%zu", value);
    }
}

/* The player card: shown every tick while ON, so it doubles as the "mod is on" indicator. */
static void show_player_card(void) {
    static char state[96];
    size_t count, target;
    char have[24], want[24];
    RefillStatus status = refill_status(&count, &target);
    format_count(count, have, sizeof have);
    format_count(target, want, sizeof want);
    switch (status) {
    case status_settling: snprintf(state, sizeof state, "Hold the bucket still"); break;
    case status_wrong_machine: snprintf(state, sizeof state, "Drive the large loader"); break;
    case status_ready: snprintf(state, sizeof state, "Ready: %s grains", want); break;
    case status_refilling: snprintf(state, sizeof state, "Refilling: %s of %s", have, want); break;
    case status_full: snprintf(state, sizeof state, "Full - tip to pour"); break;
    case status_unavailable: snprintf(state, sizeof state, "Not available in this game version"); break;
    default: snprintf(state, sizeof state, "Scoop a load to start"); break;
    }
    MLCard card = {.title = "Bottomless Bucket", .state = state};
    if (toggle_key[0]) {
        card.key[card.keys] = toggle_key;
        card.what[card.keys++] = "Turn off";
    }
    if (pad.count) {
        card.key[card.keys] = pad.label;
        card.what[card.keys++] = "Turn off";
    }
    loader->Card(&card);
}

static void on_tick(uintptr_t site) {
    static bool settings_tidied;
    if (!settings_tidied) {
        settings_tidied = true;
        tidy_settings_file();
    }
    read_options(false);
    bool pad_toggle = pad_pressed();

    if (!site || loader->Session(NULL)) {
        if (active_site) {
            loader->Log(mod_id, "mode=off reason=%s refill=inactive",
                        site ? "multiplayer-session" : "left-site");
        }
        active_site = 0;
        wanted = false;
        enabled = false;
        reset_refill_site();
        // Consume the press edge so a key used here cannot activate the next site.
        loader->KeyPressed(mod_id, toggle_setting);
        return;
    }

    if (site != active_site) {
        active_site = site;
        wanted = false;
        enabled = false;
        reset_refill_site();
        loader->Log(mod_id, "mode=off reason=entered-site refill=inactive");
    }

    // Only runs while driving a large loader; the choice is kept while out of it (0.6.5).
    char machine_name[64] = "";
    uintptr_t controlled = loader->Controlled(site);
    if (controlled) {
        loader->MachineName(controlled, machine_name, sizeof machine_name);
    }
    bool key_toggle = loader->KeyPressed(mod_id, toggle_setting);
    // No machine at all (0) is treated as no change, so a moment without one cannot reset a refill mid-pour.
    bool driving = controlled ? refill_is_large_loader(machine_name) : enabled;
    ModeChange change = mode_step(&wanted, &enabled, driving, key_toggle || pad_toggle);
    apply_mode(change, key_toggle ? "hotkey" : "controller", machine_name);

    if (enabled) {
        update_refill(loader, site, mod_id);
        if (refill_options.developer) {
            show_dev_card(loader, toggle_key);
        } else {
            show_player_card();
        }
    }
}

/* Find the game addresses (scan.c, about 0.1-0.3 s) off the loader's thread, so DllMain stays light. Each item
   comes from the scan; a build with a table entry falls back to the table for an item the scan misses, and keeps
   the table value if the scan disagrees (the table is what was tested on that build). Logs one "scan:" line. */
static DWORD WINAPI scan_game(LPVOID unused) {
    (void)unused;
    ULONGLONG start = GetTickCount64();
    GameLayout found, table, use;
    int count = scan_image(loader->game, 0, &found, NULL);
    bool have_table = known_layout(loader->game_id, &table);
    char line[768];
    int at = snprintf(line, sizeof line, "scan: found=%d/%d ms=%llu table=%s", count, layout_items,
                      GetTickCount64() - start, have_table ? loader->game_id : "none");
    int missing = 0;
    for (int item = 0; item < layout_items; ++item) {
        use.value[item] = found.value[item];
        use.by[item] = found.by[item];
        const char* how = "pattern";
        if (have_table && (found.by[item] == found_none || found.value[item] != table.value[item])) {
            use.value[item] = table.value[item];
            use.by[item] = found_table;
            how = found.by[item] == found_none ? "table" : "table-pattern-differs";
        }
        if (use.by[item] == found_none) {
            ++missing;
            at += snprintf(line + at, sizeof line - at, " %s=missing", layout_name(item));
        } else if (use.by[item] == found_table && found.by[item] != found_none) {
            at += snprintf(line + at, sizeof line - at, " %s=0x%x/%s(0x%x)", layout_name(item), use.value[item], how,
                           found.value[item]);
        } else {
            at += snprintf(line + at, sizeof line - at, " %s=0x%x/%s", layout_name(item), use.value[item], how);
        }
        if (at >= (int)sizeof line) {
            at = (int)sizeof line - 1;
        }
    }
    refill_set_layout(&use);
    loader->Log(mod_id, "%s refill=%s", line, missing ? "unavailable" : "addresses-ready");
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason != DLL_PROCESS_ATTACH) {
        return TRUE;
    }

    DisableThreadLibraryCalls(instance);
    loader = MLBind();
    if (!loader) {
        return TRUE;
    }
    if (loader->version < 5) {
        loader->Log(mod_id, "inactive: mod=%s loader API=%d, expected API 5 or newer",
                    mod_version, loader->version);
        return TRUE;
    }

    const char* game_id = loader->game_id && loader->game_id[0] ? loader->game_id : "unknown";
    const char* branch = loader->steam_branch && loader->steam_branch[0] ? loader->steam_branch : "unknown";
    if (!loader->engine) {
        loader->Log(mod_id, "inactive: mod=%s loader=%s game=%s branch=%s engine=0; loader events unavailable",
                    mod_version, loader->loader_version, game_id, branch);
        return TRUE;
    }
    if (!loader->Subscribe(mod_id, ML_TICK, (void*)&on_tick)) {
        loader->Log(mod_id, "inactive: mod=%s game=%s tick subscription failed; check mod.toml events",
                    mod_version, game_id);
        return TRUE;
    }

    loader->KeyName(mod_id, toggle_setting, toggle_key, sizeof toggle_key);
    loader->Log(mod_id, "ready: mod=%s loader=%s api=%d game=%s branch=%s key=%s mode=off refill=inactive",
                mod_version, loader->loader_version, loader->version, game_id, branch,
                toggle_key[0] ? toggle_key : "unbound");
    read_options(true);
    HANDLE scanner = CreateThread(NULL, 0, scan_game, NULL, 0, NULL);
    if (scanner) {
        CloseHandle(scanner);
    } else {
        GameLayout none = {0};
        refill_set_layout(&none);
        loader->Log(mod_id, "scan: could not start (error %lu) refill=unavailable", GetLastError());
    }
    return TRUE;
}
