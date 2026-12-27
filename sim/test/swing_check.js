// Swing on the running device, without a browser: set from the panel (step 16
// held in the pattern selector, VALUE turned), heard on the MIDI wire, kept by
// SAVE and LOAD, and gone again at 50 %.   node sim/test/swing_check.js
'use strict';
const assert = require('node:assert/strict');
const Core = require('../web/core.js');
const { Device } = require('../web/device.js');

const PULSE_US = 5208;                    // at 120 BPM

(async () => {
  const device = new Device(await Core());
  const out = [];
  const advance = us => {
    device.runUntil(device.now() + us);
    for (const e of device.drain()) if (e.type === 'midi') out.push(e);
  };
  const tap = (key, held = 80000) => { key(true); advance(held); key(false); advance(120000); };
  const selector = () => tap(down => device.encoderSwitch(1, down), 700000);
  const play = () => tap(down => device.play(down));
  const turnValue = detents => {
    for (let d = 0; d < Math.abs(detents); d++) {
      const start = device.now();
      for (let edge = 0; edge < 4; edge++) device.encoderEdge(1, Math.sign(detents), start + 1000 + edge * 4000);
      advance(90000);
    }
  };
  const swing = detents => {
    device.step(15, true);
    advance(80000);
    turnValue(detents);
    device.step(15, false);
    advance(120000);
  };
  const lit = () => (device.stepLeds() >>> 15) & 1;

  // The power-up demo's closed hat plays on every step: how late the second one
  // of each pair comes, in pulses. Up to 2,560 us (half a pulse) of that is the wire:
  // the bytes queued ahead of the hat, and the stamp is the end of its last byte.
  const lateness = () => {
    out.length = 0;
    play();
    advance(2000000);
    play();
    const start = out.find(e => e.status === 0xFA).t;
    const hats = out.filter(e => e.status === 0x99 && e.d1 === 42 && e.d2 > 0);
    assert.ok(hats.length >= 16, 'the demo plays a hat on every step');
    const odd = [];
    for (let i = 0; i < 16; i++) {
      const late = (hats[i].t - start) / PULSE_US - i * 24;
      if (i % 2) odd.push(late);
      else assert.ok(late > -0.5 && late < 1.5, 'step ' + (i + 1) + ' is on the grid: ' + late.toFixed(2));
    }
    const clocks = out.filter(e => e.status === 0xF8).slice(0, 48);
    for (let i = 1; i < clocks.length; i++) {
      const gap = clocks[i].t - clocks[i - 1].t;
      assert.ok(Math.abs(gap - 4 * PULSE_US) <= 1280, 'the MIDI Clock stays straight: ' + gap);
    }
    return odd;
  };
  const allNear = (values, want) => values.forEach(v =>
    assert.ok(v > want - 0.5 && v < want + 1.5, 'late by ' + v.toFixed(2) + ' pulses, want ' + want));

  advance(300000);
  allNear(lateness(), 0);
  selector();
  assert.equal(lit(), 0, 'step 16 is dark on a straight pattern');
  swing(8);
  assert.equal(lit(), 1, 'step 16 is lit on a swung pattern');
  allNear(lateness(), 8);                 // 67 %

  tap(down => device.step(8, down));      // SAVE
  advance(1500000);
  device.boot(true);
  advance(300000);
  allNear(lateness(), 0);
  selector();
  tap(down => device.step(9, down));      // LOAD
  advance(1500000);
  assert.equal(lit(), 1, 'the swing survives SAVE, a power cycle and LOAD');
  allNear(lateness(), 8);
  swing(-8);
  assert.equal(lit(), 0);
  allNear(lateness(), 0);
  assert.equal(device.inspect().fatal, null);
  console.log('PASS swing: 67 % plays every second 16th 8 pulses late, MIDI Clock straight, SAVE and LOAD keep it');
})().catch(error => { console.error(error); process.exitCode = 1; });
