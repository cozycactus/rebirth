#ifndef FLASH_STORAGE_H
#define FLASH_STORAGE_H

#include <stdbool.h>

// What a load did. RAM is untouched unless it loaded a save (flash_loaded()).
typedef enum {
    FLASH_LOAD_FAILED = 0,
    FLASH_LOAD_OK,          // a save in the current slot: version 9, 8 or 7
    FLASH_LOAD_OLD_SAVE,    // the eight-track save: no valid current one exists
    FLASH_LOAD_POOL_FULL,   // a valid save with more bars than the clip store holds
} flash_load_t;

static inline bool flash_loaded(flash_load_t result) {
    return result == FLASH_LOAD_OK || result == FLASH_LOAD_OLD_SAVE;
}

// Check whether flash holds a save that flash_storage_load() would load.
bool flash_storage_is_valid(void);

// Core 0 only: save while stopped, drain MIDI, then pause Core 1 for the write.
// Returns true after verifying the saved checksum. New saves use version 9.
bool flash_storage_save(void);

// Core 0 only, while stopped. Validates before replacing RAM and refreshing
// the clip mask. Loads the version 9 save when the slot holds a valid one, else a
// version 8 or 7 one (each clip's 16 steps become its first bar), else the
// eight-track save: a save cut short cannot be told from a slot that was never
// written. Eight-track version 6 saves keep their kit data. Version 5 and
// version 4 saves still load: kit steps come back empty and kit settings at
// their defaults.
flash_load_t flash_storage_load(void);

#endif // FLASH_STORAGE_H
