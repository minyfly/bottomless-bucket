/* Offline check of the address scanner: map a dirttown.exe the way Windows does and scan it.
   Usage: scan-smoke.exe [dirttown.exe] [game_id] [-v]
   With a game_id that has a table entry (5c25db8fe242), every item must be found by pattern and equal the table,
   or the test fails. With any other id it only reports what was found. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "../mod/bottomless_bucket/scan.h"

static bool verbose;

static void trace(const char* fmt, ...) {
    if (!verbose) {
        return;
    }
    va_list args;
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
    printf("\n");
}

static uint8_t* map_image(const char* path, size_t* size) {
    FILE* f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t* file = malloc((size_t)n);
    if (!file || fread(file, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        return NULL;
    }
    fclose(f);
    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)file;
    const IMAGE_NT_HEADERS64* nt = (const IMAGE_NT_HEADERS64*)(file + dos->e_lfanew);
    *size = nt->OptionalHeader.SizeOfImage;
    uint8_t* image = calloc(1, *size);
    memcpy(image, file, nt->OptionalHeader.SizeOfHeaders);
    const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        DWORD raw = s[i].SizeOfRawData < s[i].Misc.VirtualSize ? s[i].SizeOfRawData : s[i].Misc.VirtualSize;
        memcpy(image + s[i].VirtualAddress, file + s[i].PointerToRawData, raw);
    }
    free(file);
    return image;
}

int main(int argc, char** argv) {
    const char* path = "C:\\Program Files (x86)\\Steam\\steamapps\\common\\Dirt Town\\dirttown.exe";
    const char* game_id = "5c25db8fe242";
    int positional = 0;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "-v")) {
            verbose = true;
        } else if (positional++ == 0) {
            path = argv[i];
        } else {
            game_id = argv[i];
        }
    }
    size_t size = 0;
    uint8_t* image = map_image(path, &size);
    if (!image) {
        printf("FAIL: cannot read %s\n", path);
        return 1;
    }
    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    GameLayout found;
    int count = scan_image(image, size, &found, trace);
    QueryPerformanceCounter(&t1);
    printf("scan: found=%d/%d in %.0f ms\n", count, layout_items,
           1000.0 * (double)(t1.QuadPart - t0.QuadPart) / (double)freq.QuadPart);

    GameLayout table;
    bool have_table = known_layout(game_id, &table);
    int failures = 0;
    for (int i = 0; i < layout_items; ++i) {
        bool ok = !have_table || (found.by[i] == found_pattern && found.value[i] == table.value[i]);
        printf("  %-16s %s", layout_name(i), found.by[i] == found_pattern ? "" : "not-found");
        if (found.by[i] == found_pattern) {
            printf("0x%x", found.value[i]);
        }
        if (have_table) {
            printf("  table=0x%x %s", table.value[i], ok ? "ok" : "MISMATCH");
        }
        printf("\n");
        failures += !ok;
    }
    if (have_table && !failures) {
        /* A changed or doubled prologue must give "not found", never a guess. */
        uint32_t queue = table.value[layout_queue_routine];
        uint8_t saved[22];
        memcpy(saved, image + queue, sizeof saved);
        image[queue + 10] ^= 0xff; /* break the divide-by-3 constant */
        GameLayout broken;
        bool ok = scan_image(image, size, &broken, NULL) == 0 && broken.by[layout_queue_routine] == found_none;
        printf("  changed prologue: %s\n", ok ? "not found (ok)" : "FOUND (bad)");
        failures += !ok;
        memcpy(image + queue, saved, sizeof saved);
        /* Copy the prologue over the int3 padding of another function start. */
        const IMAGE_NT_HEADERS64* nt = (const IMAGE_NT_HEADERS64*)(image + ((const IMAGE_DOS_HEADER*)image)->e_lfanew);
        const IMAGE_DATA_DIRECTORY* ex = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
        const RUNTIME_FUNCTION* fn = (const RUNTIME_FUNCTION*)(image + ex->VirtualAddress);
        uint32_t copy = fn[1000].BeginAddress;
        uint8_t displaced[22];
        memcpy(displaced, image + copy, sizeof displaced);
        memcpy(image + copy, saved, sizeof saved);
        ok = scan_image(image, size, &broken, NULL) == 0 && broken.by[layout_queue_routine] == found_none;
        printf("  doubled prologue: %s\n", ok ? "not found (ok)" : "FOUND (bad)");
        failures += !ok;
        memcpy(image + copy, displaced, sizeof displaced);
        /* Restored image scans as before. */
        ok = scan_image(image, size, &broken, NULL) == layout_items &&
             !memcmp(broken.value, found.value, sizeof found.value);
        printf("  restored image: %s\n", ok ? "same values (ok)" : "DIFFERENT (bad)");
        failures += !ok;
    }
    if (have_table) {
        printf("%s: scanner %s the %s table\n", failures ? "FAIL" : "PASS",
               failures ? "differs from or misreads" : "reproduces", game_id);
    }
    return failures ? 1 : 0;
}
