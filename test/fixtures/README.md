# Saves written by earlier firmware

Input for `test_storage` (`test_fixtures_v4_to_v8_load`). They have the RP2040's
layout, one-byte enums, so only a build with `-fshort-enums` reads them; other
builds skip the test with a message. Each file starts at its flash slot (header
page first) and ends at the last byte that is not erased flash.

| File | Slot | Written by |
|---|---|---|
| `v4.bin`, `v5.bin`, `v6.bin` | eight-track, `0x1E0000` | `write_eight_track_image()` |
| `v7-arm.bin` | 64-track, `0x0B0000` | `write_dense_image()` |
| `v8-arm.bin` | 64-track, `0x0B0000` | `flash_storage_save()` of `master` 33f0ddd, equal byte for byte to `write_dense_image()` |

All hold the project of `fill_fixture_project()` in `test/saved_images.h`; its
fields vary with the location, the track and the step:

- **Steps**: all 16 steps of tracks 1-48 at all 32 locations (tracks 1-8 in v4-v6);
  tracks 49-64 are empty.
- **Lengths** 1-15, so every clip has hidden steps. Location 3 (A3), track 1 has 12
  steps; location 4 (A4), track 6 has length 0, "the location's length", which is 4.
- **Kits** (v6 and later): tracks 2 and 5 are kits everywhere; tracks 1-8 have kit
  words on all 16 steps; kit settings differ per track.
- **Song**: 384 rows in v8, 256 in the others; it ends with STOP and is named
  `SONGNAME`.

Made with `test/tools/make_fixtures.c` (target `make_fixtures`, configured with
`-DCMAKE_C_FLAGS=-fshort-enums`) from the commit that added them. Do not make them
again: a later firmware no longer writes these formats.
