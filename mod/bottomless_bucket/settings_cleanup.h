#pragma once
#include <stdbool.h>
#include <stddef.h>

/* The loader adds rows for new [[setting]]s but never removes a row a mod stops declaring, never updates the note
   (help) it wrote above a row, and the SDK has no call for either. So the mod tidies its own mod_configs file once
   per start (0.6.6). */

typedef struct {
    const char* name;
    const char* help;  /* must equal the help in mod.toml; the smoke test checks */
} CurrentSetting;

extern const CurrentSetting current_settings[];
extern const size_t current_setting_count;

/* True if name is a setting an older version declared and this one no longer reads. Matching is as loose as the
   loader's: case, extra spaces and '_' versus space do not matter. */
bool settings_is_retired(const char* name, size_t length);

typedef struct {
    int dropped, refreshed;
    char dropped_names[256], refreshed_names[256];  /* "a, b, c", cut to fit */
} TidyReport;

/* Copies in to out with two changes; every other byte is kept as it was.
   - A retired row goes, with the comment lines directly above it and one blank line after it.
   - A current row whose comment lines directly above it are not "# <help>" gets that one line instead.
   False if out (out_size bytes) is too small. Nothing to change: report counts are 0. */
bool settings_tidy(const char* in, size_t length, char* out, size_t out_size, size_t* out_length, TidyReport* report);
