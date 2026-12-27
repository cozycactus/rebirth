#ifndef SEQ_TYPES_H
#define SEQ_TYPES_H

// The constants and types shared by the sequencer (sequencer.h) and the clip
// store (clip.h).
#include <stdint.h>
#include <stdbool.h>

#define PANEL_TRACKS        8
#define NUM_TRACKS          64
typedef uint64_t track_mask_t;
#define TRACK_BIT(track) (UINT64_C(1) << (track))
#define ALL_TRACKS UINT64_MAX
#define PATTERN_BANKS       4
#define PATTERNS_PER_BANK   8
#define MAX_PATTERNS        (PATTERN_BANKS * PATTERNS_PER_BANK)

// A clip is one track at one location. Its steps are stored a bar at a time.
#define MAX_CLIP_STEPS      512
#define STEPS_PER_BAR       16      // one bar on the step buttons, a Song entry's bar
#define CLIP_BARS           (MAX_CLIP_STEPS / STEPS_PER_BAR)
#define POOL_BLOCKS         2048    // 64-byte blocks for the steps of all clips
#define BLOCK_NONE          0xFFFFu // no block
#define ROOT_TABLE          0x8000u // a root that names a table of bars, not a bar
#define STEP_NONE           0xFFFFu // no step: a playhead that shows nowhere

typedef enum {
    TRACK_TYPE_SYNTH,       // Melodic — uses note field
    TRACK_TYPE_DRUM,        // Percussive — fixed note per track
    TRACK_TYPE_KIT,         // 909 drum machine over MIDI — 12 lanes per step
} track_type_t;

// Kit lanes: 0 AC, 1 BD, 2 SD, 3 LT, 4 MT, 5 HT, 6 RS, 7 CP, 8 CH, 9 OH, 10 CC, 11 RC.
// Voice v is lane v + 1. A step word holds lane i in bits 2i..2i+1.
#define KIT_LANES       12
#define KIT_VOICES      11
#define KIT_LANE_AC     0
#define KIT_LANE_BD     1
#define KIT_LANE_SD     2
#define KIT_LANE_CH     8
#define KIT_LANE_OH     9
#define KIT_TRACK_SLOTS 8
#define MAX_KIT_TRACKS  2
#define KIT_FLAM_MIN    1
#define KIT_FLAM_MAX    12

typedef enum { KIT_OFF = 0, KIT_NOTE = 1, KIT_ACCENT = 2, KIT_FLAM = 3 } kit_value_t;

typedef struct {
    uint8_t note[KIT_VOICES];          // lane order BD..RC
    uint8_t vel_normal, vel_accent, vel_max;
    uint8_t flam_pulses;
} kit_config_t;

typedef enum {
    OUTPUT_MIDI_ONLY,
    OUTPUT_CV_GATE,
    OUTPUT_BOTH,
} output_mode_t;

typedef struct {
    track_type_t type;
    uint8_t      midi_channel;      // 0–15
    uint8_t      drum_note;         // Fixed note for drum tracks
    output_mode_t output_mode;
    uint8_t      cv_channel;        // 0–3 (which CV/Gate pair)
    uint8_t      gate_length_pct;   // Gate length as % of step (10–100)
    bool         muted;
} track_config_t;

#endif
