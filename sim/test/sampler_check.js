'use strict';
const assert = require('node:assert/strict');
const { section, tempoAt, controller, Player, Instruments, kickPCM } = require('../web/sampler.js');
const hit = kickPCM(Buffer.from([0,128,0,0,255,127]).toString('base64'));
assert.deepEqual([...hit], [-1,0,32767/32768]);
for (const n of [0,1,22052,44100]) {
  assert.throws(() => kickPCM(Buffer.alloc(n).toString('base64')));
}
assert.equal(kickPCM(Buffer.alloc(22050).toString('base64')).length, 11025);
assert.equal(tempoAt({ tempos: [{ time: 0, us: 500000 }, { time: 5e5, us: 400000 }] }, 5e5), 150);
assert.deepEqual(controller(0xb3, 74, 127), ['acid1.cutoff', 1, .115]);
assert.deepEqual(controller(0xb5, 71, 0), ['lead.resonance', 0, .17]);
assert.equal(controller(0xb9, 74, 127), null);
const song = {
  bank: { pickup: 100 }, ppqn: 1000, hit, bpm: 120, timeAt: n => n * 500,
  duration: 4.05e6, lastTick: 8100, tempos: [{ time: 0, us: 5e5 }],
  events: [
    { t: 50000, tick: 100, status: 0x93, d1: 36, d2: 102 },
    { t: 1e5, tick: 200, status: 0xb5, d1: 71, d2: 11 },
    { t: 2e5, tick: 400, status: 0xb5, d1: 71, d2: 27 },
    { t: 2050000, tick: 4100, status: 0x99, d1: 36, d2: 114 },
  ]
};
assert.equal(section(song, 0), song);
assert.throws(() => section(song, 2));
const tail = section(song, 1);
assert.equal(tail.events.length, 2);
assert.equal(tail.events[0].d2, 27);
assert.equal(tail.events[1].t, 0);
assert.equal(tail.duration, 2e6);
assert.equal(song.events[3].t, 2050000);
const starts = [], stops = [], trims = new Map();
const ctx = {
  currentTime: 0,
  createBuffer(n, length, rate) {
    assert.equal(rate, 44100);
    const data = Array.from({ length:n }, () => new Float32Array(length));
    return { data, getChannelData: i => data[i] };
  },
  createGain() {
    return { gain: { setTargetAtTime(v) { this.value = v; } }, connect() {}, disconnect() {} };
  },
  createBufferSource() {
    return { connect() {}, disconnect() {}, start(t) { starts.push([t,this.buffer]); },
      stop(t) { stops.push(t); this.onended(); } };
  }
};
const rig = { synthOutput: ctx.createGain(), stripInputs: new Map(), getParam: () => .65,
  setStripTrim: (id, value) => trims.set(id, value), allOff() {} };
const instruments = new Instruments(120, hit);
for (const [channel,key,id] of [[2,36,'bass'],[3,36,'acid1'],[4,48,'acid2'],[5,72,'lead'],
    [6,64,'arp'], ...[37,38,40,42,46,47,49,50,51,69,73,75,76].map(k => [9,k,'drums'])]) {
  const note = instruments.midi(144+channel, key, 110, rig, false);
  assert.equal(note.id,id);
  assert.ok(note.left.every(Number.isFinite) && note.left.some(x => x !== 0));
  assert.notEqual(note.left,hit);
  if (id !== 'bass') {
    assert.ok(note.right.every(Number.isFinite));
    assert.ok(note.right.some((v,i) => v !== note.left[i]));
  }
  assert.equal(instruments.midi(128+channel, key, 0, rig, true), null);
  assert.equal(instruments.midi(144+channel, key, 0, rig, true), null);
}
// The lead starts on the right, has an offset left voice and repeats
// independently of the much longer resonator delay.
const lead = instruments.midi(0x95, 72, 110, rig, false);
assert.equal(lead.left.findIndex(Boolean) - lead.right.findIndex(Boolean), 1126);
assert.ok(lead.right.subarray(6500,9389).every(v => v === 0));
assert.ok(lead.right.subarray(9390,9520).some(Boolean));
const bright = { ...rig, getParam: k => k.endsWith('.resonance') ? .9 : .55 };
const acid = () => instruments.midi(0x94, 36, 100, bright, false);
instruments.midi(0xb4, 70, 39, bright, true);
const short = acid();
instruments.midi(0xb4, 70, 92, bright, true);
const long = acid();
assert.ok(short.left.subarray(3900,5000).every(v => v === 0));
assert.ok(long.left.subarray(3900,5000).some(Boolean));
assert.ok(long.right.subarray(6000,14529).every(v => v === 0));
assert.ok(long.right.subarray(14530,14630).some(Boolean));
instruments.midi(0xb4, 1, 120, bright, true);
assert.ok(acid().right.length > long.right.length);
assert.equal(instruments.midi(0x99, 36, 114, rig, false), null);
for (let i = 0; i < 16; i++) {
  const n = instruments.midi(144+i, 36, 114, rig, true);
  assert.equal(n?.left === hit, i === 9);
}
const ctl = { mode: 'hit', strips: Array.from({ length: 8 }, () => ({ gain:1, mute:false, solo:false })) };
const p = new Player(ctx, rig, song, ctl);
ctl.strips[1].solo = true;
p.update();
assert.equal(trims.get('bass'),1);
assert.equal(trims.get('drums'),0);
ctl.strips[1].mute = true;
p.update();
assert.equal(trims.get('bass'),0);
const bd = song.events[3];
assert.equal(p.midi(bd,.2),true);
assert.equal(p.midi(bd,.5),true);
assert.equal(starts[0][1],starts[1][1]);
assert.deepEqual(starts[0][1].data[0],hit);
ctl.mode = 'synth';
assert.equal(p.midi(bd,1),false);
assert.equal(p.midi(song.events[0],1),false);
assert.equal(p.hits,2);
assert.equal(starts.length,3);
p.stop();
assert.equal(stops.length,3);
assert.equal(trims.get('bass'),1);
assert.equal(p.midi(bd,2),false);
console.log('MIDI instruments, pickup, CC, isolated kick, synth fallback, group trims and stop OK');

// Load exactly the versioned file a public visitor gets. The local directory
// must never be probed off loopback, even when the site hosts other projects.
async function checkStudio() {
  global.MidiSongs = require('../web/midi_songs.js');
  global.SIM_BUILD = { short: '1234abc' };
  global.location = { protocol: 'https:', hostname: 'cozycactus.github.io' };
  global.document = { getElementById: () => null };
  const requests = [];
  global.fetch = async url => {
    requests.push(url);
    return { ok: true, json: () => require('../web/studio.json') };
  };
  const bank = require('../web/sampler.js');
  const songs = await bank.load();
  assert.deepEqual(requests, ['./studio.json?v=1234abc']);
  const studio = songs.find(s => s.bank.id === 'electronic-pulsation');
  assert.equal(studio.title, 'Electronic Pulsation');
  assert.equal(studio.hit.length, 9500);
  assert.equal(studio.bank.bars, 315);
  assert.equal(studio.bank.sections.length, 20);
  assert.equal(studio.events.filter(MidiSongs.noteOn).length, 16050);
  assert.equal(studio.events.filter(e => e.status === 0x99 && e.d1 === 36 && e.d2 > 0).length, 1023);
  for (const [bar] of studio.bank.sections) {
    const from = section(studio, bar);
    assert.equal(from.duration + (from.offset || 0), studio.duration);
    assert.ok(MidiSongs.image(from).length <= 1024 * 1024);
  }
  console.log('Studio catalog, MIDI Song, 20 section starts and isolated 215 ms kick OK');
}
checkStudio().catch(error => { console.error(error); process.exitCode = 1; });
