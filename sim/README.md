# Simulator

The whole device in a browser page: the firmware from `src/` runs unmodified
on a virtual board, the panel is drawn from what the firmware drives, and a
set of software synths plays its MIDI and CV/Gate outputs. A scripted Goa trance
artist can program the device from power-up and play one of fifteen songs on it.

The public page, https://cozycactus.github.io/rebirth/, always runs `master`
(see "The public page" below). To run it locally:

```bash
sim/build.sh native        # native core + smoke test, needs only a C compiler
sim/build.sh web           # WebAssembly cores and version.js, needs sim/emsdk (see the script)
sim/check.sh               # every check for every score this firmware takes, then the clock check; `quick` skips the artist
node sim/test/artist_check.js       # every song in every arrangement; SONG=3 FORM=sunrise plays one
python3 -m http.server 8765 --bind 127.0.0.1 --directory sim/web   # then open http://localhost:8765
```

Run `sim/build.sh web` to generate `sim/web/core.js`, `sim/web/sh101_cpu.js`
and `sim/web/version.js`. The page shows which commit its firmware is from.
`sim/web/index.html` also opens straight from disk. It uses classic scripts
with the WebAssembly embedded in the respective core scripts. When an
AudioWorklet cannot load, including when opening the page from disk, the
303s and SH-101 use the same renderers on the main thread. Serving the page
over localhost or HTTPS allows the worklets to run on the audio thread.

The page links to the user manual, `manual-ru.pdf` beside it. On the public
page it is there; in a checkout it is not, unless built: `tools/build_manual_pdf.py`
builds it from `docs/manual-ru.md` on macOS (it reads the system fonts).
Hovering over a control of the panel or the page shows what it does.

## The public page

CI (`.github/workflows/ci.yml`, job Simulator) builds the simulator on every
push and pull request with Emscripten 7.0.0 and runs `sim/check.sh`: the device
check and the artist check (every song in every arrangement) for every score
the firmware takes, plus the offline SH-101 audio checks, and, for a firmware
that follows an external clock, the clock check (`sim/test/clock_check.js`:
Clocks at 145 BPM on the DIN input, the shown tempo, Start, one Clock out per
Clock in, Stop, Continue after an SPP, a lost clock in EXT and in AUTO). A
firmware change that breaks the artist's gestures shows
there, on its own pull request. On a push to
`master` it also packages the page with `sim/publish.sh package`: the page,
its scripts asked for with the commit (so a browser never mixes two builds),
and in `source/` the GPL-3.0 corresponding source of `core.js`.

When CI has succeeded on master's tip, `.github/workflows/publish-simulator.yml`
lays that package over the site repository, cozycactus/cozycactus.github.io,
with `sim/publish.sh apply`, and pushes it to `main`; GitHub Pages serves it a
minute later. It writes only the page's own files and `rebirth/source/`, never
the manual or the rest of the site. A failed check publishes nothing, and the
last good page stays. It needs the secret `SITE_DEPLOY_KEY` (a deploy key with
write access on the site repository) and the repository variable
`SIM_PUBLISH=on`; run it by hand to publish master's tip again.

## What is real and what is modelled

| Part | In the simulator |
|---|---|
| Sequencer, UI, MIDI queue, panel input, OLED drawing, LED frames, flash storage, CV/gate (`src/*.c` except the two below) | The firmware itself, compiled to WebAssembly |
| `src/main.c` | Compiled inside `sim/core/sim_main.c`: its `init_defaults()` and `g_seq` are the real ones; its endless loop is repeated by `core0_pass()` |
| `src/rgb_leds.c` (PIO + DMA) | `sim/core/sim_rgb_leds.c`: same interface, same refusal of a frame within 3 ms of the last |
| Five MCP23017: step buttons (0x20, steps 8/16 on 0x24), step LEDs (0x21), the key matrix (0x22 rows, 0x23 SCENE/MUTE columns) | Register models on a virtual I2C bus (`sim/core/hal.c`): IPOL, directions, pull-ups, output latches; a matrix row reads low through a closed key in a column driven low, and low too with its pull-up off (a chip that reset); chip reset, bus faults |
| UART | A PL011 with its FIFO off: 320 us a byte, TX interrupt when the holding register empties |
| Timer | One virtual microsecond clock; alarm 0 fires the real `sequencer_timer_isr`; a forced alarm 1 interrupt (INTF bit 1, the external clock's doorbell) runs the real `sequencer_clock_in_isr` at once |
| OLED | The 1024 bytes of each `ssd1309_flush()` |
| Encoders, PLAY, gates, tempo LED | GPIO levels; an encoder detent is four quadrature edges |
| MIDI IN | Bytes arrive on the UART's one-byte receiver, 320 us apart; a byte that finds the last one unread is lost, as when a flash erase keeps interrupts off. A byte arrives at its own time also while core 0 waits out a bus timeout |
| MCP4822 | Decoded SPI words |
| Flash | A 2 MiB array; erase and program take typical (not measured) times and stall both cores |

## What it does not show

- **Timing noise.** Interrupts run at the instant they are due, between core 0
  passes. Lock waits, flash cache misses and I2C or SPI transfer times are not
  modelled, so the jitter figures of the real board cannot be read from here
  (see `JITTER_MEASUREMENT.md`).
- **Two cores racing.** Everything runs on one thread. A lock taken twice is
  reported as a simulator error, not as a wait.
- **The core 0 loop rate.** A pass every 1 ms is an assumption (`SIM_UI_PASS_US`).
- **Electrical behaviour.** No bounce, no brown-out, no analogue CV settling.
- **The sound of real gear.** The synths in `sim/web/rig.js` play the
  device's MIDI output. The 303s and the SH-101 voices use the circuit models
  described below.

## The 303s

`sim/web/dsp.js` is the model of the x0xb0x filter, envelope, accent, VCA and
oscillator from [x0xb0x VCF Bench](https://github.com/cozycactus/x0xb0x-vcf-bench),
copied unchanged from commit `8384696` (CC0; `cmp` it against that repository
to check, and replace the file to update). It is a model of an ngspice
simulation of one x0xb0x build, not of a measured instrument; its README says
what it was fitted to.

`sim/web/acid.js` is the only glue. The model has its own sequencer, which is
not used: the device is the sequencer. A Note On becomes the lines a x0xb0x's
firmware drives: the CV is latched and the gate rises; a note that starts
while another is held raises SLIDE and moves the CV with the gate still up; a
velocity of 120 or more raises ACCENT. The seven knobs (Tune, Cutoff,
Resonance, Env Mod, Decay, Accent, Volume) and the waveform switch are the
model's own, 0 to 1 of a turn, and start where the Bench page starts them; the
channel strip in `rig.js` brings the level up to the rest of the rig.

The effects of the Bench page are ported from that page's `buildFx` into
`rig.js`. Each 303 keeps the distortion (`Distortion`: Drive and Color) in its
channel, before the fader. The tempo-synced ping-pong delay and the reverb
with a generated tail (`SendFx`) are the rig's send effects, shared by every
instrument: each mixer strip has a delay send and a reverb send, taken after
its fader, and the delay's echoes also reach the reverb. The delay follows the
device's MIDI Clock, down to its slowest tempo (a 1/2 note at 20 BPM is 6 s).
The two returns and the feedback glide when the artist moves them over bars;
Time, Size, Tone, Drive and Color act when they are turned. The returns are
set so that the mix is as loud as with the rig's earlier delay and reverb
(checked by rendering the same bars of a set through both).

On the page each 303 is drawn as the Bench page draws its one: the panel with
its knobs, switch and ladder-current meter, and its Distortion board; the
shared Effects board is drawn the same way above them, in that page's colours
and type (three fonts from Google Fonts; without a network the fallbacks are
used). Above it is a small mixer: a fader, a mute, delay and reverb sends and
a pan for every instrument, a lamp that shows the device sending it a note,
and the master with a peak meter. The mixer's mute is not the device's MUTE;
as on a console, it silences the strip and its sends, and what is already in
the delay and the reverb rings out. The sends and pans start where the mix
had them fixed; the 909's reverb send reaches the snare, clap and crash only.
The pad synth has no strip.

## MIDI Song

Open **Импорт MIDI и пресетов TAL** and select a folder with Standard MIDI
Files and optional TAL-BassLine-101 `.bassline` presets. Each file appears in
Songs with its original tempo. **Полная MIDI-аранжировка** plays separate
source tracks and allocates multiple virtual SH-101 voices for chords. Tracks
named for percussion use the drum models. Exact name matches use the
corresponding TAL preset's SH-101 controls. User imports stay in the browser.
GitHub Pages includes the eight songs and presets in the authorized Twisted
library. The URL parameter `?song=01%20Contains%20LSD` selects that song at
load time. A local checkout can also preload an ignored local library from
`sim/web/local-songs/twisted/catalog.json`. [Library credits](web/songs/twisted/CREDITS.md)
The physical panel displays firmware LEDs. Use the imported track list or mixer
to open the SH-101 controls for a part. In Session, TRACK moves through T1–T64
in eight-column pages. Each column holds the eight clips of the current bank.
SCENE launches the chosen slot on all 64 tracks.
FREQ, resonance and the other panel controls edit that part during playback.
The part's gain can be adjusted independently of the mixer strip.
Opening a synth from the mixer starts with all imported parts on that
strip selected. The panel indicates when its selection has sounding notes.

**MIDI Song · выходы ReBirth** runs the firmware player in the simulator.
The routing table offers MIDI channel remapping and four direct CV/Gate
pairs. Each pair takes one monophonic source track. The pitch offset puts
the part inside notes 24–48 at the stock 1 V/oct and 2.048 V DAC setting.
The original MIDI output channel is used for each track until remapped.
Imported MIDI files can use the same channel on several tracks. DIN MIDI
has 16 channels, so channel assignment determines which external instruments
play those parts. Pitch bend and controllers remain in the MIDI stream.
The CV/Gate route uses pitch and Gate.

Choose **Pico · RP2040** or **Pico 2 · RP2350** under **Плата для UF2**.
**Скачать MIDI Song UF2** writes the selected song to the fixed flash slot at
`0x100e0000`. Pico uses the RP2040 UF2 family. Pico 2 uses the absolute data address
with the Raspberry Pi `absolute` family. The ReBirth firmware uses an unpartitioned flash layout.
Install firmware with MIDI Song support first. Copy the song UF2 to the
Pico's BOOTSEL drive. Hold VALUE to enter SELECT PATTERN and press step 14
to open MIDI SONG. PLAY starts and stops. TRACK changes the page of eight
source tracks. Steps 1–8 mute, holding a step solos, and VALUE returns to
SELECT PATTERN. The slot holds up to 1 MiB, 64 source tracks, and
2,147,483,647 microseconds. The v8 clip save area precedes the MIDI slot. Eight-track v4–v6 saves remain at the end of flash.
MUTE and SOLO address the tracks on the page selected with TRACK.

The timed player preserves note and controller events at their original
deadlines. The physical DIN output serializes simultaneous events at its
wire rate. Hardware synth patches are set on the instruments themselves.

### Clips on the pads

**Клипы на падах · песня из клипов прибора** lays the song out as the
device's own clips (`midi_clips.js`) and lets the firmware play it from them,
so every part sits on the pads to launch and MUTE by hand afterwards:

- Each source track with notes becomes a device track: a polyphonic part one
  track per voice, a drum part one track per drum sound (the General MIDI
  note the full arrangement plays it with). A note goes to the lowest voice
  that is free when it starts: whose last note ends by then on the grid, or
  in the file at most half a step later (legato); two notes one after the
  other inside one step stay one voice, and the grid keeps the louder. A
  part with more than 31 distinct bars goes on in a track of its own right
  after it (`+2`); bars that a tied note crosses into stay on one track, so
  the tie holds.
- Each bar is a 16-step clip. A track's distinct bars are its locations in
  the order they first play, and the first free location after them is an
  empty clip, the one a silent bar plays (bank A for most tracks). Notes are
  quantised to the 1/16 grid; a note of n steps is n steps of its pitch, tied
  but for the last, whose length is the track's gate (the median of its
  notes' last steps). Two notes on one step of one track keep the louder.
  Controllers and pitch bend are not carried over. The song's bars run to
  the end of its track chunks, and further if a note is quantised past it.
- The bars in their order are the Song-mode chain, consecutive equal bars one
  row with repeats. The chain holds as many rows as the core does
  (`Device.songEntries()`: 384, or 256 in a core built before the export); a
  longer song plays up to the bar where the row past them would begin, and
  the log says how far. All eight Twisted songs fit 384 rows (Sham, the
  longest, needs 355); at 256, five of them stopped 6–99 bars before their
  end (Sham at bar 262 of 361).
- MIDI channels: the drums on 10, the Midi Gate part on 16, every other part
  on 1–9 or 11–15. The busiest parts get a channel each while there are
  channels left, a part with its own TAL preset too; the others share one
  with parts of their role that play neither in their bars nor next to them,
  and never with a part gated otherwise when another channel will do.
  The page sounds each channel through one SH-101 voice with the preset,
  knobs and level of its busiest part, and gates the voices of gated parts
  with channel 16, as the full arrangement does.

The page writes the result into the simulated flash as a version 8 save, or
version 7 for a 256-row core (`Device.writeStore`), and the artist turns VALUE to the song's tempo (the
device plays one: the tempo the song keeps longest, all its stretches summed,
within 20–300 BPM; the song list shows the same tempo), loads
the save with LOAD (step 10 in SELECT PATTERN), switches to Song mode in the
song editor (step 2) and presses PLAY. After the song the clips stay on the
pads, and the channel voices stay until the next start or a reboot. The
device is still in Song mode then, where pads are refused: step 3 in the song
editor (VALUE long, then TRACK long) brings Pattern mode back, and each pad
launches its part's clip. Only the song's channels go to its voices; the
others keep the rig's instruments.

The save is laid out as the simulator's wasm32 build lays out the firmware's
records (4-byte enums). The RP2040 build packs enums into a byte, so the
image is for the simulator only: a song for the board needs that layout
(and a way to put it there, as the MIDI Song UF2 does for its slot).

`sim/test/midi_clips_check.js` checks the save layout against one the
firmware writes, LOAD of every Twisted song at 384 rows, SAVE after a load,
and that two of them (Contains LSD; Sham whole, and again cut at 256 rows from
a version 7 image through the format 7 fallback) sound every note start at
its step on its channel,
as the plan has it and as the MIDI file has it, read apart: some note of
each part at each of its steps, and no note the file does not start there.
It also launches another clip from a part's pad after the chain and hears
one bar of it.

### Clips performed with MUTE

**Клипы на падах · артист играет MUTE** (offered when the firmware's MUTE
waits for the bar line) loads the song the same way and then performs it:
while the device plays the chain in Song mode, the artist takes tracks out
with MUTE and brings them back on a downbeat, as a live act works a
finished track. The moves come from the layout (`MidiClips.mutes`, spec
`docs/superpowers/specs/2026-11-25-sham-live-mutes-design.md`):

- Phrase lines: every 8 bars, on the offset where most tracks start or stop
  at once, per stretch of 4/4 bars (the file's time signatures; Are You
  Sponged's two 6/4 bars get no move around them).
- A **kick roll** (the kick out for the bar before a section line), a
  **drop** (kick and bass out for the two bars before a big one, at most one
  every 64 bars), a **hats cut** (four bars) or the **snare out** (two bars)
  inside a steady groove, taken in turn.
- A move mutes every track of its group (by role or drum note, a `+2`
  continuation too) that plays from the bar the key is pressed in to the
  return, and each of them must play in all of those bars and sit on pages
  1–2; no section change inside it, no tied note at its edges; returns at
  least 8 bars apart (16 before a hats or snare move), none in the last 8.
  A time signature that makes no bar counts as 4/4.
- The keys are pressed on beat 4 of the bar before (beat 2 for a page turn,
  or for the return of a one-bar move) with a little jitter; the quantised
  MUTE lands them on the downbeat. The bass is on page 2: a drop turns TRACK
  by 8 tracks and back.
- In 384 rows every Twisted song plays whole and the set runs to the song's
  end. A chain cut short (an older core's 256 rows) is cut further at its
  last phrase line (if that line is in its last 8 bars), so the device stops
  itself on a phrase (Sham in 256 rows: after bar 257); the plain mode keeps
  every row the chain holds.

Sham gets 14 moves over its 361 bars (40 MUTE presses, 4 page turns; 10 in
256 rows), the eight songs 7–18.
The hands play this mode, loading included. `sim/test/midi_live_check.js`
checks the time signatures, Sham's moves against the spec's tables (384 and
256 rows) and the rules on all eight songs, that the plain mode's show and save are
unchanged, and on the core that every change lands on its downbeat, the
mutes of every bar, every note start of the plan less the muted bars and
nothing else, and the stop; it also reads `app.js` for the mode's wiring.

### Part sounds by ear

In **Полная MIDI-аранжировка**, a part's panel (the SH-101 panel of its role,
part chosen under **MIDI-партия**) changes its knobs and its level while the
song plays; **соло** next to the level leaves that part alone (with the
gate) from its next note on: what already sounds plays to its end, and solo
ends with the song or when the panel's part changes. **Начать с такта**
starts the arrangement at a bar, counting bars of four beats (a 6/4 bar, as
in Are You Sponged, shifts the count) and without the notes held into it.
Whatever a panel changes is kept in the browser (localStorage) per song and
part, only the knobs and level the user moved, and applies on the next load
over `songs/twisted/parts.json`, the library's tuned sounds, which in turn
apply over the TAL presets. **Скачать звуки партий** saves everything tuned,
both merged, as a `parts.json` to put in the library; **Сбросить звуки этой
песни** drops this browser's edits of the selected song: the knobs change at
once, a level goes back to the automatic one at the next start. The clips on
the pads take the same sounds.

## ReBirth Studio

Select **Electronic Pulsation** by Electric Universe under **Виртуальные инструменты**.
The page also accepts [a direct link](https://cozycactus.github.io/rebirth/?song=electronic-pulsation)
or [the same score with a synthesized kick](https://cozycactus.github.io/rebirth/?song=electronic-pulsation&kick=909).
The Studio arrangement contains a MIDI transcription, synth settings, 20 start
positions and one isolated 215 ms kick. **Начать с** selects a
section while stopped. Press **Сыграть**. Toggle between **Синтез + бочка**
(single kick) and **Только синтез** (909 kick) at any time. Use M/S to mute
or solo a group. Its trim applies to the native and extra voices before
the mixer fader and effect sends. Normal MIDI imports keep their own routing.

The firmware plays one MIDI Song in both modes. On the simulated DIN output,
channel 3 drives the SH-101 bass and additive oscillator, 4 and 5 drive the
303s and swept resonances, 6 doubles the SH-101 lead in stereo, 7 adds
a second arpeggio voice, 8 and 9 play FX and pad, and 10 plays drums.
CC 74 and 71 automate the instrument panels (switchable). On channel 5,
CC 1 controls drive and echo feedback, CC 2 sets the filter sweep target,
and CC 70 selects a short or long gate. CC 7 on channel 9 adjusts pad level.

The extra voices synthesize individual notes with tempo-based envelopes.
The lead and arpeggio have a 213 ms echo with a 25.5 ms stereo offset.
The second 303 has a separate 329 ms echo. The drum voices synthesize
their own stereo reflections. These effects are part of each voice, ahead
of the mixer pan and sends. A UF2 carries only MIDI and needs external instruments.

The public catalog is `web/studio.json`. On loopback, an optional
`web/local-songs/sampler.json` overrides the catalog for local development.
Both contain an array of patches.
Each has `title`, `artist`, `midi` (base64 constant-tempo SMF), `patch` (Rig
knob values), `pickup` (ticks before the first bar), `bars`, `sections`
(pairs of zero-based 4/4 bar index and label, starting at zero), and `kick`
(one mono S16LE 44.1 kHz drum hit in base64, 250 ms maximum). Only channel
10 key 36 can trigger this hit. The player does not accept audio blocks,
loops or stems. Files under `local-songs/` are ignored by Git and excluded from the site
package. Run `node sim/test/sampler_check.js` without any local music.

## SH-101

BASS (MIDI channel 3), LEAD (channel 6), ARP (channel 7), FX (channel 8) and
PAD (channel 9) each have an independent SH-101 voice, patch and 80C49 board. Select a strip
name in the mixer to open its panel. Several panels can stay open. Each
strip has its own fader, pan, mute and sends. The score's cutoff ranges in Hz
are mapped onto the BASS and LEAD FREQ sliders.

The **Вход** switch selects the source of pitch and Gate for that voice.
**MIDI** accepts the full MIDI note range. **CV/Gate 1–4** connect BASS,
LEAD, ARP and FX respectively to the DAC and Gate pin events from the
virtual ReBirth. **Клавиатура · ROM** connects the panel's
keyboard, arpeggiator and sequencer to the same voice and mixer strip.
Playing the virtual keys or pressing ROM buttons selects the internal input.
On the original instrument, external CV/GATE plugs disconnect the internal
CV and Gate. [Roland SH-101 Owner's Manual, p. 37](https://cdn.roland.com/assets/media/pdf/SH-101_OM.pdf)

The panels follow the hardware layout with vertical synth faders, rotary
TUNE, WAVE and RANGE controls, the switch row above the 32 keys and BENDER
at the left. D30/D31 and the virtual CV/GATE and EXT CLK connections sit
above each panel. [Photo of the original panel](https://commons.wikimedia.org/wiki/File:SH-101.jpg)

A plain FX trigger sweeps pitch and cutoff down. An accent runs a noise and
VCO riser for the number of bars shown on the FX panel, using MIDI Clock.
The FX panel has its own source mixer, PWM, resonance, diode selector and
volume. In the external input mode, it also lets you choose **ReBirth FX**
and audition either sound.

The four original songs Под током, После света, Сдвиг фазы and Ионный фронт
program the CV/Gate assignments through TRACK CONFIG. BASS uses RANGE 16′.
LEAD and ARP use 2′ with their clips pitched down to fit the DAC. FX uses
RANGE 4′ and GATE with portamento. Its rise and fall are pitch contours
with legato CV steps. PAD plays sustained MIDI channel 9 phrases from
the browser score alongside the eight firmware tracks.

The voice in `sim/web/sh101.js` uses the CEM3340 saw and PWM pulse, the
4013's three sub modes and a noise source. The C59 ADSR uses exponential
charge and discharge. GATE+TRIG uses last-note priority, while GATE and
LFO use low-note priority. AUTO portamento follows overlapping MIDI notes.
VCO MOD and MOD VCF take the selected LFO waveform. PWM taps the triangle
directly. BASS starts with static PWM and a stronger sub; LEAD starts with
LFO PWM. ARP starts with a short-decay pulse and saw patch. The **Строй A4**
selector sets each voice's VCO reference. It starts at 440 Hz to match the
rig. Select **442 Гц · Roland** and center **TUNE** for the service test.

- **D30/D31** selects the diode pair per voice. All four start with Roland's
  1S2473 and can be switched to Rev-A's 1N4148. The 1N4148
  fit uses the 25 °C curve from 10 µA to 1 mA.
  [Vishay 1N4148, Fig. 2](https://www.vishay.com/docs/81857/1n4148.pdf)
- Roland's circuit drawing gives the mixer resistors, four 240 pF IR3109
  integrators with 68 kΩ and 560 Ω local networks, and the TR26/TR27
  resonance path through C52, R129, D30/D31 and R113. The diode pair is
  solved inside the filter's trapezoidal step. The TR26 emitter path
  adds signal ahead of the BA662A VCA via R132 at higher resonance.
  [Roland SH-101 Service Notes, printed pp. 1, 2, 7](https://manuals.fdiskc.com/flat/Roland%20SH101%20Service%20Manual.pdf)
- Roland documents four OTAs, four buffers and the shared exponential
  control block. The model uses their nominal small-signal behavior.
  ALFA's diagram of one AS3109 stage illustrates the analogous input and
  buffer topology. Transistor parameters and buffer asymmetry of the
  original chip, device tolerances and the panel tapers remain
  approximations or outside this model. [Roland Juno-6 Service Notes, p. 6](https://www.synfo.nl/servicemanuals/Roland/JUNO-6_SERVICE_NOTES.pdf#page=6)
  · [ALFA AS3109, Fig. 2](https://www.alfatriode.lv/eng/sc/AS3109.pdf#page=3)
- The 1S2473 option uses a nominal fit to the ROHM forward curve at 25 °C.
  The owner's manual supplies switch behavior. [ROHM 1S2473, Fig. 2](https://datasheet.octopart.com/1S2471-Rohm-datasheet-101927.pdf#page=2)
  · [Roland SH-101 Owner's Manual, pp. 25–31](https://cdn.roland.com/assets/media/pdf/SH-101_OM.pdf)

`node sim/test/sh101_check.js` checks the four-pole response against the
analytical curve, the increasing resonance peak and pulse-edge ringing in
Roland's drawings, bounded self-oscillation, divider pitch, note priority,
cancellation of queued MIDI and the two FX sweeps. Calibrating the RES
slider taper and oscillation amplitude requires measurements from a real
SH-101. [Roland SH-101 Owner's Manual, p. 27](https://cdn.roland.com/assets/media/pdf/SH-101_OM.pdf#page=27)

### Original 80C49 ROM

The page automatically fetches the 2048-byte 80C49-6-7301 image at startup,
verifies its SHA-256 and passes it to four separate WebAssembly instances
of the MCS-48 decoder from `cozycactus/sh101_midi` at 6 MHz. Each board has
its own CPU state, sequence RAM, clock and panel inputs.
[Pinned ROM source](https://github.com/joebritt/SH101_Disassembled/blob/708cde01906312de7801204989628aa4610a4e45/80C49_SH101.bin)

The 32-key matrix, panel buttons, HOLD pedal and LFO or manual EXT CLK feed
the virtual U6. Its keyboard CV, oscillator RANGE, random DAC, Gate, portamento and
clock-reset outputs drive the same SH-101 audio model. [MCS-48 decoder source](https://github.com/cozycactus/sh101_midi/blob/8142852/src/mcs48_core.h)

Use **SH-101 · ARPEGGIO** to open the ARP channel and select its ROM input.
Select **DOWN**, **U&D** or **UP**, then Shift-click a chord. With **HOLD** on,
short taps also latch notes. **LFO/CLK RATE** sets the speed and its LED
shows the internal clock. The spring-return **BENDER** has independent VCO
and VCF sensitivities. Hold **LFO MOD** to send triangle modulation to both
paths. The modulation amplitude is nominal. **POWER** restarts the ROM with
that channel's sequence RAM retained in the open page.
[Photo of the original panel](https://commons.wikimedia.org/wiki/File:SH-101.jpg)

For a tied sequencer note, hold HOLD while entering the new note and
select the GATE envelope mode for playback. KEY TRANSPOSE enters a rest
while LOAD is active. Shift-click holds a virtual key or switch and a
second click releases it.
[Roland SH-101 Owner's Manual, pp. 33–38](https://cdn.roland.com/assets/media/pdf/SH-101_OM.pdf)

To enter the service test, switch a voice's POWER off, hold LOAD and KEY
TRANSPOSE with Shift-click, then turn POWER on. Release the two buttons and
select a test output using the function buttons. The displayed KCV, RANGE
and Gate follow the service table. Press HOLD to exit.
[Roland SH-101 Service Notes, printed p. 2](https://manuals.fdiskc.com/flat/Roland%20SH101%20Service%20Manual.pdf#page=4)

With the 442 Hz reference, **U&D** checks VCO TUNE and **UP** uses the
alternate RANGE CV to produce the same pitch. The original-ROM regression
also verifies the F3–F5 VCO interval and the F4–F5 VCF tracking check, with
the filter set to 1 kHz at A4. [Roland SH-101 Service Notes, printed p. 4](https://manuals.fdiskc.com/flat/Roland%20SH101%20Service%20Manual.pdf#page=6)

The Rev-A netlist has active-low Gate through Q9, P24 wired to the Q7/Q6
reset circuit and separate sample-and-hold outputs from U10. U14 has
four 240 pF integrators with 68 kΩ and 560 Ω feedback. The resonance path
uses Q26/Q27 (2SC1815), C52 (10 µF), R129 (5.6 kΩ), R113 (15 kΩ), and
the antiparallel 1N4148 pair. The DSP models Q26/Q27 by their nominal
gain and follower behavior. [SH-101 schematic at tag Rev-A, 68f0691](https://github.com/cozycactus/sh-101/blob/Rev-A/sh-101.kicad_sch)

If the download fails, the SH-101 panels offer a shared file picker. For local use,
`?sh101=local` on a loopback server loads `sh101.rom` beside `index.html`.
To extract the file from a sibling `sh101_midi` checkout and exercise the
original ROM regression:

```sh
python3 - ../sh101_midi/src/sh101_rom.h sim/web/sh101.rom <<'PY'
from pathlib import Path
import re, sys

array = Path(sys.argv[1]).read_text().split('{', 1)[1].split('}', 1)[0]
image = bytes(int(hex_byte, 16) for hex_byte in re.findall(r'0x[0-9a-fA-F]{2}\b', array))
assert len(image) == 2048
Path(sys.argv[2]).write_bytes(image)
PY
SH101_ROM=sim/web/sh101.rom node sim/test/sh101_rom_check.js
```

## The artist

`sim/web/artist.js` is a score of finger movements: key and button levels,
quadrature edges, and knob moves on the synths. It never reads or writes the
device's memory. `sim/test/artist_check.js` runs it against the firmware in
Node and checks afterwards that the device holds the clips the score meant to
program, plays the clips each section expects, and sends well-formed MIDI.

Everything the artist does on the synths (filter sweeps, delay, reverb) is
labelled as such on the page: the sequencer sends no CC.

The fifteen original songs (`Artist.SONGS`, `options.song`) include four
written for the four SH-101 voices. «Под током» leads with octave bass,
«После света» opens with LEAD, «Сдвиг фазы» layers a seven-step ARP over
sixteen-step drums and «Ионный фронт» brings FX sweeps and a noise riser
forward. All four use every mixer track. Each song defines the notes of
its clips, three live edits and the synth settings. The scale-degree score
is validated when the module loads.

The web page accepts a song id in `?song=`, for example `?song=livewire`.

Every song fills the same clip slots, so any song can be played in any of the
four arrangements (`Artist.FORMS`, `options.form`; each song names the one it
was written for):

- `classic`: from the kick alone to a peak, a break with a riser, the return,
  the tracks leaving one or two at a time;
- `sunrise`: no kick at first, the melody alone in reverb, then the kick and
  the bass together; the melody leads and leaves last;
- `twopeaks`: the kick and the bass from the first bar, a short break, a
  first peak, a long break and a second peak;
- `hypnotic`: no long break; the acid leads, the kick drops out for a bar
  now and then, and once, with the bass, for two.

A clip on the device has at most 16 steps. The arrangements make longer
phrases the way the device does: two clips of a track taken in turn, a clip of
10 to 14 steps against the bar (an arp of 3 to 7), MUTE and SCENE. An
arrangement is a list of the artist's moves written with the helpers of
`stage()`; it also records what the check should find: the rows and mutes at
chosen bars and, for a change on the beat, at chosen beats; the clips that
play whole in a bar; the notes changed live; a kick fill on the wire; and the
tracks muted for good, silent to the end of the set.

The score has four variants, chosen by what the firmware under test can do
(`Artist.buildShow(seed, options)`; the checks read `FW2=1`, `KEYS=1` and
`PADS=1`). `sim/build.sh` reads what the firmware can do from its source and
the page offers only the variants that fit (`Device.features()`):

- default: every note dialled from C4, every clip typed in every row;
- `fw2`: a new step starts at the track's last note, and clips are copied by
  holding a pad and pressing another pad of the track;
- `keys` (with `fw2`): a MIDI keyboard on the input gives a held step its
  pitch.
- `pads` (with `fw2`): no keyboard; while a step is held the pads are a
  four-octave piano and the artist takes each pitch from one pad (the encoder
  only for a pitch outside the window).

On a firmware where MUTE waits for the launch point, every variant is played
with `quantMutes` (`QMUTE=1`: `sim/check.sh` sets it for every score, and the
page passes it from `Device.features()`). Each MUTE press keeps its moment
just ahead of the downbeat, and the captions say that it lands there. Where
the two bars before a pair's downbeat are free, the pair is a mute group
instead of two fingers: the first MUTE held from beat 2 of the bar before
the last, the second pressed 650 ms later, the first let go 120 ms before the
downbeat. The check adds the mutes alone 25 ms before and 40 ms after every
MUTE's downbeat (an immediate MUTE fails the first, a late one the second),
and for a group the mutes after the downbeat its hold crosses (unchanged)
and both MUTE lights bright white while it is held, at two moments a
sixteenth apart (one of them is an even sixteenth, where a change that only
waits shows its normal light). With `QMUTE=1` the artist check also fails an
arrangement none of whose shows played a group. `device_check.js` takes what
a MUTE tap does from the core, not from `QMUTE`: on a firmware where MUTE
waits it presses MUTE in the middle of a bar and expects no change until the
next downbeat, so it passes with either score.

The page has an on-screen keyboard, computer keys and Web MIDI for the same
input. With a firmware that does not listen on its DIN input it says so.

## The hands

Two hands drawn over the panel play what the artist does: they press and
hold the keys, hold steps while the other hand turns an encoder, press two
MUTE keys at once, copy a clip with index and thumb, and turn the encoders in
a pinch and press them. At normal speed a fingertip lands on its control when
the firmware sees the press and leaves when it sees the release; between
gestures the hands lift and leave the panel. They only watch the score:
nothing they do reaches the device. They do not play the synths' knobs, the
MIDI keyboard card, or the user's own presses. They play the artist's sets
and a song performed with MUTE over its clips ("Клипы на падах · артист
играет MUTE"), but not a MIDI Song, nor the plain clips mode ("Клипы на
падах", which presses the panel: the ring marks those presses even with the
box ticked, and the hands are not built while it loads), nor the PAD phrases
of the four SH-101 songs (MIDI the score sends straight to the synth, with no
hand on the panel).

`sim/web/handplan.js` turns the show's actions into a plan per hand (which
hand and finger, where, when); `handrig.js` builds a hand from the model,
poses it and fits its fingertips onto the controls, and its driver samples
the plan into poses at the device's time; `handlayer.js` draws them in a
WebGL2 canvas over the panel, only while a hand moves. `app.js` loads these
scripts, with `three.js` and `handmodel.js`, only once the box is ticked, one
after another after the device is up, so the hands hold up neither the device
nor the sound; from disk too.
Building the hands from them (the canvas, the two rigs, shaders compiled and
textures uploaded) is one task of 0.2–0.3 s, so it never runs while a live
set plays: when the box is first ticked during a set (the hands not built on
the page yet), or the scripts arrive after "Сыграть" with the preparation
skipped, the ring stays until the set ends or is stopped, and the hands are
there from the next show on. Once built, unticking and ticking the box hides
and shows them at once. The build also waits while a MIDI Song loads or
plays (its task would stall the device's tick beyond the 60 ms look-ahead):
ticked then, the hands are built when the song ends or is stopped. A song
performed with MUTE may build them while it loads, before anything is
scheduled (the device stopped, silent), for up to 4 s; if they are not
ready by then, that show gets the ring. It may
run in a preparation (silent, as it is played faster than real time) and on
an idle page, and so also while the device sounds there, after a click on
the panel has taken a set over (the artist stops, the sequencer plays on)
or while the user plays the device. Its task then holds up the main thread
once while the music plays, which may be heard (from disk the 303s and the
SH-101s run on that thread).

The checkbox "показывать руки" in the artist's card shows and hides them,
and the browser keeps the choice. It is off until the user ticks it: by
default the page shows the ring. On the page opened from disk the 303s run
on the main thread and the hands' heaviest frames delay them (see the frame
cost below), so ticked there the hands are drawn lighter (a 1024 px shadow
map and a pixel ratio of at most 1.5, instead of 2048 and 2). Without the hands a ring marks the control under the artist's finger, as
before. The ring is also what shows when the browser has no WebGL2 or would
draw it in software, when the hands' scripts fail to load, while the WebGL
context is lost (the hands come back when the browser restores it), for the
rest of a show whose hands failed, and in a preparation shown at x40. At x8 and x16
the hands play the preparation approximately: the fingertips are exact at
normal speed only.

`node sim/test/hands_unit.js` checks the assets, the rig, the planner and
the driver, and that the panel `app.js` draws is the one the hands aim at;
`node sim/test/hands_check.js` plans every song in every arrangement in all
four scores and poses 32 of those shows (every press on its control, the
hand rules and the order of a hand's fingers across held keys, the grip
turning with the knob, nothing of the hand's mesh through a control or the
plate, the hands' speed), 4 of them also every 20 ms of the live set;
`HANDS_FULL=1` poses every show, and `QMUTE=1` builds the scores with
`quantMutes`, so a MUTE group is held as the page plays it. It also poses
the eight Twisted songs performed with MUTE, each in full and every 20 ms,
the whole show held to the live set's limits (it plays at speed 1); that
adds about 35 s. `sim/check.sh` runs both, passing `QMUTE` as for the
artist check.

The frame cost was measured on an Apple M1 (headless Chrome 157, WebGL
through ANGLE on Metal), the page at 1500 × 1000 and a pixel ratio of 2, the
sound on, over 60 s of a live set with pad launches, two MUTE pairs and held
steps edited with the encoder (the fw2 score, song 3), with and without the
hands, three runs each over HTTP and six from disk:

- Over HTTP the hands take 0.1 ms of the main thread per frame (median; p99
  1 ms) and draw about one frame in four. Frame times are the same with and
  without them (median 16.7 ms, p95 16.8 ms), and no task over 50 ms came in
  that minute in any run, from disk either. The heaviest frames, 10–11 ms,
  are the first poses of a pinch or of held steps, when the fingers are
  fitted to them for the first time.
- From disk the 303s' callbacks (every 21.3 ms) came at worst 24.1–26.7 ms
  apart without the hands and 27.5–33.6 ms with them, the late ones at those
  first poses. One interval passed 32 ms (1.5 buffers): 33.6 ms, in one of
  the six runs with the hands; none did in the runs without them. (An
  earlier round, before the last fixes to the hands, had 3 such intervals
  in 2 of 6 runs with the hands, none without.) Hence the lighter drawing
  there.
- Once per page, building the hands is one task of 0.2–0.3 s, its warm-up
  (shaders compiled, textures uploaded) included, and never inside a live
  set (see above); planning a show takes 13–18 ms at its start.

These were measured before the SH-101 voices came to the page. From disk
they too run on the main thread, which the numbers above do not include.

Where the hands come from:

- `sim/web/three.js`: three.js 0.187.0 (MIT), only the parts the hands use,
  bundled into one classic script with esbuild 0.25.0.
- `sim/web/handmodel.js`: the hands of
  [Godot XR Tools](https://github.com/GodotVR/godot-xr-tools) at commit
  `6fc5361` (CC0 1.0, DigitalN8m4r3; the mesh is MakeHuman output, CC0):
  their mesh and skeleton, and their three textures as JPEG, embedded as
  base64.
- `sim/web/notices.txt`: the notices of both, published with the page.

Both are committed as built. `sim/vendor/README.md` says how they are built
and holds the SHA-256 of every source file; to build them again:

```bash
sim/vendor/build-three.sh                     # needs Node, npm and a network
python3 sim/vendor/build-handmodel.py [DIR]   # macOS (sips), Python 3.9+; downloads the sources, or reads them from DIR
```
