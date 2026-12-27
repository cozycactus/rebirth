// Writes the saves in test/fixtures (see its README): formats 4 to 7 byte by
// byte, format 8 with this firmware's own save. Build with -fshort-enums: the
// records then have the RP2040's layout.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fakes/fake_hardware.h"
#include "../../src/flash_storage.c"
#include "saved_images.h"

sequencer_state_t g_seq;
void panel_input_resync(void) {}
void mcp23017_resync(void) {}
void encoder_resync(void) {}

_Static_assert(sizeof(pattern_v5_t) == 459, "build with -fshort-enums");
_Static_assert(sizeof(pattern_v6_t) == 972, "build with -fshort-enums");
_Static_assert(sizeof(pattern_t) == 4108, "build with -fshort-enums");

static void put_file(const char *dir, const char *name, const uint8_t *bytes, size_t size) {
    while (size && bytes[size - 1] == 0xff) size--;     // erased flash
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *file = fopen(path, "wb");
    if (!file || fwrite(bytes, 1, size, file) != size || fclose(file)) {
        perror(path);
        exit(1);
    }
    printf("%s: %zu bytes\n", name, size);
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    static flat_project_t f;
    uint8_t *slot = fake_flash + STORE_OFFSET, *old = fake_flash + OLD_STORE;
    static const char *const names[] = { "v4.bin", "v5.bin", "v6.bin" };
    for (uint8_t version = 4; version <= 6; version++) {
        fill_fixture_project(&f, version);
        write_eight_track_image(old, &f, version);
        put_file(argv[1], names[version - 4], old, 128u * 1024);
    }
    fill_fixture_project(&f, 7);
    write_dense_image(slot, &f, 7);
    put_file(argv[1], "v7-arm.bin", slot, STORE_ERASE);

    seq_lock_init();
    midi_init();
    g_seq.transport.bpm = DEFAULT_BPM;
    sequencer_init();
    fill_fixture_project(&f, 8);
    memcpy(g_seq.patterns, f.patterns, sizeof(f.patterns));
    memcpy(&g_seq.song, &f.song, sizeof(f.song));
    memcpy(g_seq.kit_config, f.kits, sizeof(f.kits));
    if (!flash_storage_save()) return 1;
    put_file(argv[1], "v8-arm.bin", slot, STORE_ERASE);
    // The writer the tests use agrees with the firmware.
    static uint8_t ours[STORE_ERASE];
    write_dense_image(ours, &f, 8);
    if (memcmp(ours, slot, STORE_ERASE)) {
        fprintf(stderr, "write_dense_image() differs from the save\n");
        return 1;
    }
    return 0;
}
