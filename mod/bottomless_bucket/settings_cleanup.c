#include "settings_cleanup.h"
#include <stdio.h>
#include <string.h>

/* The settings in mod.toml, with the same help text: the note a fresh file gets above each row. When a setting's
   help changes in mod.toml, change it here too (the smoke test fails until both match). */
const CurrentSetting current_settings[] = {
    {"toggle bottomless bucket", "Keyboard key that turns Bottomless Bucket on and off in a single-player site."},
    {"controller toggle",
     "Controller button that turns Bottomless Bucket on and off. Buttons: A B X Y LB RB LT RT Back Start LS RS Up Down "
     "Left Right (Up/Down/Left/Right are the D-pad). Join buttons with + (Back+Down), offer choices with or (Down or "
     "Y), put hold in front to need a half-second hold (hold Down), or none to turn it off."},
    {"grains per batch",
     "1-256. How fast the bucket refills: new grains added about every 33 ms. Lower refills more gently."},
    {"developer mode",
     "on/off. For troubleshooting: shows a numbers card instead of the player card and writes detailed refill lines "
     "to mods/modloader.log."},
};
const size_t current_setting_count = sizeof current_settings / sizeof current_settings[0];

/* Every setting a released version declared and a later one dropped. When a setting is removed or renamed in
   mod.toml, add its old name here, so players' files lose the row instead of keeping a line that does nothing. */
static const char* const retired_settings[] = {
    "debug card",                      /* 0.3.3-0.3.8, became developer card */
    "pocket clearance cells",          /* 0.3.3, replaced by hole size in 0.3.4 */
    "only fill holes under gravel",    /* 0.3.4, replaced by placement rule in 0.3.6 */
    "occupancy includes loose grains", /* 0.3.3-0.5.2, fixed in code in 0.6.0 */
    "inherit bucket velocity",         /* 0.3.3-0.5.2, fixed in code in 0.6.0 */
    "ejection speed m/s",              /* 0.3.3-0.5.2, fixed in code in 0.6.0 */
    "hole size",                       /* 0.3.4-0.5.2, fixed in code in 0.6.0 */
    "placement rule",                  /* 0.3.6-0.5.2, fixed in code in 0.6.0 */
    "developer card",                  /* 0.4.0-0.5.2, became developer mode in 0.6.0 */
    "toggle developer card",           /* 0.4.0-0.5.2, dropped with developer card */
};

/* Lower case, '_' and tabs as spaces, runs of spaces as one, ends trimmed. False if it does not fit. */
static bool normalize(const char* name, size_t length, char* out, size_t size) {
    size_t n = 0;
    bool space = false;
    for (size_t i = 0; i < length; ++i) {
        char c = name[i];
        if (c == ' ' || c == '_' || c == '\t') {
            space = n > 0;
            continue;
        }
        if (n + (space ? 2 : 1) >= size) {
            return false;
        }
        if (space) {
            out[n++] = ' ';
            space = false;
        }
        out[n++] = c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
    }
    out[n] = '\0';
    return true;
}

bool settings_is_retired(const char* name, size_t length) {
    char key[64];
    if (!normalize(name, length, key, sizeof key)) {
        return false;
    }
    for (size_t k = 0; k < sizeof retired_settings / sizeof retired_settings[0]; ++k) {
        if (!strcmp(key, retired_settings[k])) {
            return true;
        }
    }
    return false;
}

static const CurrentSetting* find_current(const char* name, size_t length) {
    char key[64];
    if (!normalize(name, length, key, sizeof key)) {
        return NULL;
    }
    for (size_t k = 0; k < current_setting_count; ++k) {
        if (!strcmp(key, current_settings[k].name)) {
            return &current_settings[k];
        }
    }
    return NULL;
}

static bool is_blank(const char* line, size_t length) {
    for (size_t i = 0; i < length; ++i) {
        if (line[i] != ' ' && line[i] != '\t' && line[i] != '\r' && line[i] != '\n') {
            return false;
        }
    }
    return true;
}

static bool is_comment(const char* line, size_t length) {
    size_t i = 0;
    while (i < length && (line[i] == ' ' || line[i] == '\t')) ++i;
    return i < length && (line[i] == '#' || line[i] == ';');
}

static void add_name(char* list, size_t size, int count, const char* name, size_t length) {
    size_t used = strlen(list);
    while (length && (name[length - 1] == ' ' || name[length - 1] == '\t')) --length;
    if (used + 1 < size) {
        snprintf(list + used, size - used, "%s%.*s", count ? ", " : "", (int)length, name);
    }
}

typedef struct {
    char* out;
    size_t size, written;
    bool full;
} Output;

static void put(Output* o, const char* text, size_t length) {
    if (o->written + length > o->size) {
        o->full = true;
        return;
    }
    memcpy(o->out + o->written, text, length);
    o->written += length;
}

bool settings_tidy(const char* in, size_t length, char* out, size_t out_size, size_t* out_length, TidyReport* report) {
    Output o = {out, out_size, 0, false};
    size_t at = 0, comments_from = 0, comments_in = 0;
    bool in_comments = false, skip_blank = false;
    memset(report, 0, sizeof *report);
    while (at < length) {
        const char* line = in + at;
        const char* newline = memchr(line, '\n', length - at);
        size_t size = newline ? (size_t)(newline - line) + 1 : length - at;
        at += size;

        if (is_blank(line, size)) {
            in_comments = false;
            if (skip_blank) {
                skip_blank = false;
                continue;
            }
            put(&o, line, size);
            continue;
        }
        skip_blank = false;
        if (is_comment(line, size)) {
            if (!in_comments) {
                in_comments = true;
                comments_from = o.written;
                comments_in = (size_t)(line - in);
            }
            put(&o, line, size);
            continue;
        }
        const char* equals = memchr(line, '=', size);
        size_t name_length = equals ? (size_t)(equals - line) : 0;
        if (equals && settings_is_retired(line, name_length)) {
            if (in_comments) {
                o.written = comments_from;
            }
            in_comments = false;
            skip_blank = true;
            add_name(report->dropped_names, sizeof report->dropped_names, report->dropped++, line, name_length);
            continue;
        }
        const CurrentSetting* current = equals ? find_current(line, name_length) : NULL;
        if (current && in_comments) {
            /* The note as the loader writes it, with this file's line ending. */
            const char* eol = size >= 2 && line[size - 2] == '\r' ? "\r\n" : "\n";
            char note[1024];
            int n = snprintf(note, sizeof note, "# %s%s", current->help, eol);
            size_t old_length = (size_t)(line - in) - comments_in;
            if (n > 0 && (size_t)n < sizeof note &&
                (old_length != (size_t)n || memcmp(in + comments_in, note, (size_t)n))) {
                o.written = comments_from;
                put(&o, note, (size_t)n);
                add_name(report->refreshed_names, sizeof report->refreshed_names, report->refreshed++, line,
                         name_length);
            }
        }
        in_comments = false;
        put(&o, line, size);
    }
    *out_length = o.written;
    return !o.full;
}
