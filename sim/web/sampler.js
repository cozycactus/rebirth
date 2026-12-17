// Studio instrument patches and a single optional one-shot drum. All
// synthesis starts from the simulator's MIDI output. No audio transport.
(function (root) {
  'use strict';
  const byId = id => document.getElementById(id);
  function unpack(text) {
    if (Uint8Array.fromBase64) return Uint8Array.fromBase64(text);
    const raw = atob(text), result = new Uint8Array(raw.length);
    for (let i = 0; i < raw.length; i++) result[i] = raw.charCodeAt(i);
    return result;
  }
  const stamp = s => Math.floor(s / 60) + ':' + String(Math.floor(s % 60)).padStart(2, '0');

  function tempoAt(song, us) {
    let duration = song.tempos[0].us;
    for (const p of song.tempos) {
      if (p.time > us) break;
      duration = p.us;
    }
    return 60e6 / duration;
  }

  function section(song, bar) {
    if (!bar) return song;
    const tick = song.bank.pickup + 4 * bar * song.ppqn;
    if (!Number.isInteger(bar) || bar < 0 || tick >= song.lastTick || song.tempos.length !== 1)
      throw Error('Недоступный такт.');
    const at = { tick, t: song.timeAt(tick) };
    const controls = new Map();
    const events = [];
    for (const e of song.events) {
      if (e.t >= at.t) events.push({ ...e, tick: e.tick - at.tick, t: e.t - at.t });
      else if ((e.status & 240) === 176) controls.set(e.status * 128 + e.d1, { ...e, tick: 0, t: 0 });
    }
    return { ...song, events: [...controls.values(), ...events],
      offset: at.t, lastTick: song.lastTick - at.tick, duration: song.duration - at.t };
  }

  async function catalog() {
    const embedded = byId('sampler-catalog');
    if (embedded) return JSON.parse(embedded.textContent);
    if (!['http:', 'https:'].includes(location.protocol)) return [];
    if (['localhost', '127.0.0.1', '[::1]'].includes(location.hostname)) {
      const local = await fetch('./local-songs/sampler.json', { cache: 'no-store' });
      if (local.ok) return local.json();
      if (local.status !== 404) throw Error('Не удалось открыть локальные инструменты.');
    }
    const version = root.SIM_BUILD ? '?v=' + root.SIM_BUILD.short : '';
    const response = await fetch('./studio.json' + version);
    if (!response.ok) throw Error('Не удалось загрузить партитуру ReBirth Studio.');
    return response.json();
  }

  async function load() {
    const banks = await catalog();
    return banks.map(bank => {
      const song = MidiSongs.read(unpack(bank.midi), bank.title + '.mid');
      if (song.tempos.length !== 1 || !Number.isSafeInteger(bank.pickup) || bank.pickup < 0 ||
          !Number.isSafeInteger(bank.bars) || bank.bars < 1 || !Array.isArray(bank.sections) ||
          bank.sections[0]?.[0] !== 0 || bank.sections.some(([bar]) =>
            !Number.isSafeInteger(bar) || bar < 0 || bar >= bank.bars || bank.pickup + bar*song.ppqn*4 >= song.lastTick)) {
        throw Error('Неверная разметка MIDI-партитуры.');
      }
      return Object.assign(song, { bank, hit: kickPCM(bank.kick) });
    });
  }

  // Small time-domain synth. Every buffer is calculated for a single note
  // from its key, velocity and controller state, at a fixed oscillator rate.
  const RATE = 44100, TAU = 2 * Math.PI;
  const { sin, exp, min, max } = Math;
  const pitch = (key, cents) => 440 * 2 ** ((key - 69 + cents / 100) / 12);
  const frequency = cutoff => 120 * 2 ** (5.4 * cutoff);

  function kickPCM(encoded) {
    // One fixed-pitch mono S16LE drum hit. Never accept a bar, loop or stem.
    if (typeof encoded !== 'string' || encoded.length > RATE / 4 * 8 / 3)
      throw Error('Для бочки нужен один короткий удар до 250 мс.');
    const bytes = unpack(encoded);
    if (!bytes.length || bytes.length % 2 || bytes.length > RATE / 2)
      throw Error('Неверная длина удара бочки.');
    const v = new DataView(bytes.buffer, bytes.byteOffset, bytes.length);
    return Float32Array.from({ length: bytes.length / 2 }, (_, i) => v.getInt16(2*i, true) / 32768);
  }

  function voice(id, duration, stereo = false) {
    const left = new Float32Array(Math.ceil(RATE * duration));
    return { id, left, right: stereo ? new Float32Array(left.length) : null };
  }
  function envelope(t, length, attack, release) {
    return min(1, t / attack, max(0, (length - t) / release));
  }

  function bass(key, velocity, step, cutoff) {
    const length = step * 2, out = voice('bass', length);
    const inc = TAU * pitch(key, -20) / RATE;
    const level = velocity / 110 / 2.66, brightness = min(1.4, cutoff * 2.25);
    for (let i = 0; i < out.left.length; i++) {
      const t = i / RATE, p = inc * i;
      const e = envelope(t, length, .0036, .003) * (.89 + .22*t/length);
      const high = .076*sin(3*p) + .044*sin(4*p) + .03*sin(5*p) +
        .016*sin(6*p) + .010*sin(7*p) + .008*sin(8*p) + .006*sin(9*p) + .005*sin(10*p) + .003*sin(11*p);
      out.left[i] = level * e * (.292*sin(p) + .13*sin(2*p) + high*brightness);
    }
    return out;
  }

  // These taps belong to a single synthesized note. The stereo image and
  // pre-delay are independent of the mixer's tempo-synced ping-pong send.
  function echo(id, left, right, seconds, repeats, amount, feedback, skew, damping, cross) {
    const n = left.length, spacing = Math.round(seconds*RATE);
    const out = voice(id, (n + spacing*repeats + skew + 1)/RATE, true);
    const l = new Float32Array(left), r = new Float32Array(right);
    out.left.set(l, skew);
    out.right.set(r);
    for (let k = 1; k <= repeats; k++) {
      let a = 0, b = 0;
      const first = spacing*k;
      for (let i = 0; i < n; i++) {
        a += damping*(l[i]-a);
        b += damping*(r[i]-b);
        l[i] = a;
        r[i] = b;
        out.left[first+i+skew] += amount*(cross ? b*.06 : a);
        out.right[first+i] += amount*(cross ? a : b);
      }
      amount *= feedback;
    }
    return out;
  }

  // Swept resonator excited by a train of sawtooth edges. The filter
  // rings between cycles. Approximate the impulse with linear interpolation
  // at the wrap time so the top partials don't jump when the key changes.
  function resonator() {
    let x = 0, y = 0, prior = 0;
    return (hz, excite, q) => {
      const f = TAU*min(10000, max(80, hz))/RATE;
      const pole = exp(-f/(2*q));
      const c = Math.cos(f)*pole, s = sin(f)*pole;
      const next = x*c - y*s + excite;
      y = x*s + y*c;
      x = next;
      const ac = y - prior;
      prior += ac*.011;
      return ac;
    };
  }

  function edge(phase, inc) {
    const frac = phase - Math.floor(phase);
    return max(0, 1 - min(frac, 1-frac)/inc);
  }

  function pulse(key, velocity, step, cutoff, resonance, cycle) {
    const length = step*2.06, out = voice('acid1', length, true);
    const base = pitch(key, -14), center = frequency(cutoff);
    const level = velocity / 110 / 2.68;
    const spread = .29 + .045*sin(cycle*.35);
    const color = min(1, center/2600);
    const bp = resonator(), twin = resonator();
    const q = 9 + resonance*(13+color*20);
    const start = cycle*.377;
    let angle = 0;
    for (let i = 0; i < out.left.length; i++) {
      const t = i/RATE, phase = t*base, p = phase*TAU;
      const e = level*envelope(t, length, .0017, .018);
      const hz = min(8030, center*(1 + 2.43*exp(-t/.0165) + .294*exp(-t/.063)));
      angle += TAU*hz/RATE;
      const excite = edge(phase,base/RATE) + .15*edge(phase+.5,base/RATE);
      const a = bp(hz, excite, q);
      const b = twin(hz*(1.017+.006*sin(start)), edge(phase*1.004+.06, base*1.004/RATE), q*.84);
      const amp = (.037 + .179*color + .027*min(1, center/1300))*resonance;
      const low = .179*sin(p)+.064*sin(2*p+.12) + .028*sin(3*p) + .02*sin(4*p);
      const side = spread*(.19*Math.cos(p)+.074*Math.cos(2*p));
      const buzz = amp*(a+.59*b) + .014*sin(angle + .51*sin(p))*exp(-t/.042) + .0127*color*sin(2*angle+.66*sin(p))*exp(-t/.091);
      out.left[i] = e*(low + side + buzz + .016*a);
      out.right[i] = e*(low - side + buzz + .016*b);
    }
    const tap = Math.round(.11363*RATE);
    const result = voice(out.id, length+4*.11363, true);
    for (let i=0; i<out.left.length; i++) {
      const a = out.left[i], b = out.right[i];
      result.left[i] += a;
      result.right[i] += b;
      result.left[tap+i] += a*.575;
      result.right[2*tap+i] += b*.565;
      result.left[3*tap+i] -= a*.13;
      result.right[4*tap+i] -= b*.13;
    }
    return result;
  }

  function formant(key, velocity, step, cutoff, resonance, second, mod, gate) {
    const short = gate < .5, early = resonance < .83;
    const base = pitch(key, early ? 8 : -3);
    const length = step*(short ? .68 : early ? 1.049 : 1.082);
    const out = voice('acid2', length, true);
    const f = frequency(cutoff), g = frequency(second);
    const q = 7 + resonance*10 + min(23,f*.005);
    const level = (velocity/96)**1.09 / 2.27 * (early ? .965 : 1.04);
    const freq = 65.3;
    const peak = max(2, Math.round(f/freq));
    const a = resonator(), b = resonator(), c = resonator();
    const drive = .19 + .11*mod;
    const gain = (early ? .14 : .15) * min(1.57, .71 + f/2310);
    const extra = resonator();
    const w = max(0, min(1, (f-420)/630));
    for (let i = 0; i < out.left.length; i++) {
      const t = i / RATE, phase = t*base, p = phase*TAU;
      const e = level * envelope(t, length, .0012, short ? .017 : .022);
      const slope = min(1, t/.081);
      const f0 = f*(1-slope) + g*slope;
      const hz = f0*(1 + (early ? .29 : .57)*exp(-t/.011) + .056*exp(-t/.04));
      const excite = edge(phase,base/RATE);
      const excite2 = edge(phase*.997 + .071,base*.997/RATE);
      const v1 = a(hz, excite, q);
      const v2 = b(hz*.967, excite2, q*.79);
      const v3 = c(max(320,hz*.61), edge(phase*2,base*2/RATE), q*.65);
      const v4 = extra(min(7200,hz*1.53), excite, q*.74);
      const raw = gain*(v1+.76*v2+.23*v3+.37*v4);
      const air = (.016+.006*mod)*sin(2.01*TAU*freq*peak*t + 1.57*sin(p))*(early ? .57 : .78);
      const sustain = (.025+.017*w) * sin(TAU*freq*peak*t + .41*sin(2*p));
      const body = .015*sin(2*p) + .014*sin(3*p)+.011*sin(4*p)+.01*sin(5*p);
      const y = drive*Math.tanh((raw+sustain+body+air)/drive);
      if (early) {
        out.left[i] = e*(.31*y+.023*v2);
        out.right[i] = e*1.53*y;
      } else {
        out.left[i] = e*1.076*y;
        out.right[i] = e*(.025*y+.009*v2);
      }
    }
    return early
      ? echo('acid2', out.left, out.right, .32945, 5, .51, .56, 0, .6, false)
      : echo('acid2', out.left, out.right, .32945, mod > .59 ? 11 : 7,
        .81+.16*mod, .558+.288*mod, 0, .73, true);
  }

  function pulseWidth(p, color, pwm) {
    const a = sin(p), b = sin(2*p+.27);
    const odd = .52*sin(3*p) + .32*sin(5*p-.32) + .18*sin(7*p-.59);
    const even = .21*b + .24*sin(4*p+.6) + .22*sin(6*p+.84) +
      .16*sin(8*p+1) + .087*sin(10*p+1.14);
    return .86*a + color*(odd + pwm*even + .14*sin(9*p) + .087*sin(11*p)
      + .061*sin(13*p) + .038*sin(15*p));
  }

  function unison(key, velocity, step, cutoff, cycle) {
    const length = step * (key >= 79 ? .85 : .92), out = voice('lead', length, true);
    const cents = 12 + 2.4*sin(cycle*.77);
    const f1 = pitch(key, cents - 6.4), f2 = pitch(key, cents + 7);
    const level = .098*velocity/110/4.65, bright = min(1.28, cutoff*1.56);
    const drift = 2.9*sin(cycle*2.43);
    const pwm = .55 + .54*sin(cycle*.054);
    for (let i = 0; i < out.left.length; i++) {
      const t = i/RATE;
      const e = level * envelope(t, length, .0015, .039) * (.56 + .826*exp(-t/.043));
      const color = bright * (.85 + .53*exp(-t/.031));
      const v = .108*sin(t*37+drift) - .27*exp(-t/.003);
      const a = pulseWidth(TAU*f1*t + v + drift, color, pwm);
      const b = pulseWidth(TAU*f2*t + v + drift + 1.36, color, pwm);
      const c = pulseWidth(TAU*(f1+f2)*.5*t + .25*sin(42*t)+drift, color*.85, pwm);
      out.left[i] = e*(a*.27 + b*.77 + c*.23);
      out.right[i] = e*(a*.78 + b*.28 + c*.22);
    }
    return echo('lead', out.left, out.right, .21291, 7, .707, .615, 1126, .88, false);
  }

  function arp(key, velocity, step, cutoff, cycle) {
    const length = step*.73, out = voice('arp', length, true);
    const level = .057*velocity/93/2.4, f0 = pitch(key,-9);
    const wobble = .49 + .45*sin(.215*cycle);
    for (let i = 0; i < out.left.length; i++) {
      const t=i/RATE, p=TAU*t*f0;
      const e=level * envelope(t, length, .0031, .033)*(.63+.51*exp(-t/.021));
      const c = (cutoff+.18)*(.55 + wobble);
      const lower = .46*sin(TAU*t*259.9);
      const v = sin(p)+c*(.43*sin(2*p)+.27*sin(3*p)+.12*sin(5*p));
      out.left[i] = e*(v+lower);
      out.right[i] = e*(.62*v+.57*sin(p*1.006+.88)+lower);
    }
    return echo('arp', out.left, out.right, .21291, 4, .59, .57, 1126, .68, false);
  }

  // Filtered noise, drum heads, independent wire and metal resonances.
  function kit(key, velocity, step, seed) {
    const roll = key === 40, snare = key === 38 || roll;
    const length = ({37:.084, 38:.175, 40:.12, 42:.079, 46:step*1.39, 47:.155, 50:.17,
      49:1.83, 51:.24, 69:.108, 73:.135, 75:.131, 76:.246})[key];
    const out = voice('drums', length + .026, true);
    // Keep the bass drum centered. Place each percussion voice separately
    // and add a short reflection on the opposite side of the kit.
    const pan = ({37:-.22, 40:.09, 42:.12, 46:.14, 49:-.08, 51:-.31,
      69:.37, 73:-.29, 75:.14, 76:.46})[key] || 0;
    const width = key === 76 ? .49 : roll ? .29 : key === 73 ? .37 : key === 51 || key === 69 ? .39 : .19;
    const lag = Math.round(RATE*(.012 + (key%8)*.00185));
    const count = Math.ceil(length*RATE);
    const level = (velocity/100)**(roll ? 1.15 : 1.11) / .364;
    let lp = 0, upper = 0, prev = 0, prev2 = 0, low = 0, dark = 0, y1 = 0, y2 = 0, tone = 0;
    const size = roll ? 1440 + 5.3*velocity : key === 51 ? 6280 : key === 76 ? 950 + velocity*10 : 3170;
    const ring = 1.953*Math.cos(TAU*size/RATE);
    for (let i=0; i<count; i++) {
      const t=i/RATE, p=TAU*t;
      seed = Math.imul(1664525,seed) + 1013904223 | 0;
      const noise = seed / 2147483648;
      low += .38*(noise-low);
      dark += .156*(low-dark);
      const mid = low-dark;
      const high = .76*(noise-prev2) + .54*(prev-prev2);
      prev2 = prev;
      prev = noise;
      const band = .061*low + ring*y1 - .956*y2;
      y2 = y1;
      y1 = band;
      let v;
      if (snare) {
        const body = .128*sin(p*142 + 1.9*(1-exp(-t/.009)));
        if (roll) {
          const bend = .34*sin(65*p)+.51*sin(3.4*p);
          const head = .105*sin(p*381+bend) + .073*sin(p*556+2*bend)
            + .049*sin(p*692+2.7*bend)+.039*sin(p*289+bend);
          const skin = .059*sin(p*1320+.64*sin(26*p)) + .044*sin(p*1524+.32*sin(31*p))
            + .061*sin(p*1748+.25*sin(47*p))+.043*sin(p*2045+.32*sin(23*p));
          const wires = .26*mid + .205*band + .012*high + .095*noise + .059*sin(p*2820+7*low);
          const rim = max(0,velocity-99)/25 * exp(-t/.026)
            * (.111*sin(p*3016+1.3*sin(p*139))+.087*sin(p*6658)+.052*high);
          const snap = .078*sin(p*2274+3.1*sin(p*143)) + .046*sin(p*4610+4.3*sin(p*198));
          v = rim + (head + skin + wires + snap + .027*sin(p*197))*exp(-t/.078);
        } else {
          v = (body + .075*high + .20*mid + .141*band + .022*sin(p*412) + .052*noise)*exp(-t/.076);
        }
      } else if (key === 47 || key === 50) {
        const deep = key === 47;
        const hz = deep ? 107 : 246;
        const attack = (deep ? .24 : .146) * (velocity > 108 ? 1 : .5);
        tone += TAU*(hz+78*exp(-t/.012))/RATE;
        v = (attack*sin(tone) + .042*sin(2.02*tone) + .114*mid + .071*band)*exp(-t/.055);
      } else if (key === 49) {
        const metal = sin(p*4507)*sin(p*2373) + .68*sin(p*7903)*sin(p*2901);
        v = (.131*high+.31*mid+.14*metal+.104*sin(p*3685)+.063*sin(p*3548)+.081*noise)*exp(-t/.47);
      } else if (key === 37) {
        v = (.082*high + .13*mid + .045*sin(p*3884+.7*sin(422*p)))*exp(-t/.066);
      } else if (key === 51) {
        const metal = .066*sin(p*6530+.8*sin(735*p))+.039*sin(p*3884)+.049*sin(p*7571);
        v = (.185*high + .412*band + 1.54*metal + .066*noise)*exp(-t/.087);
      } else if (key === 69) {
        const grains = .77 + .23*sin(p*62);
        v = (.157*high+.192*mid + .089*sin(p*3936 + .9*sin(p*209)))*grains*exp(-t/.043);
      } else if (key === 73) {
        v = (.206*mid+.26*band+.076*sin(1550*p)+.062*sin(2026*p)+.113*noise)*exp(-t/.064);
      } else if (key === 75) {
        tone += TAU*(176+900*exp(-t/.017))/RATE;
        v = (.103*sin(tone) + .052*sin(2*tone) + .098*mid)*exp(-t/.047);
      } else if (key === 76) {
        const wah = .195*band + .112*mid + .042*sin(size*p+2.8*sin(95*p)+1.01*dark);
        v = wah*(.58+.42*sin(14*p))*exp(-t/.119);
      } else {
        const metal = .044*sin(p*7221)*sin(p*3630) + .024*sin(p*9461);
        v = (.119*high+.094*mid+.165*band+1.4*metal)*exp(-t/(key === 46 ? .092 : .04));
      }
      // Two short averaging stages tame the top end of the noise generator.
      const filtered = v*.55+lp*.45;
      lp = v;
      const amp = (filtered*.56+upper*.44)*level*envelope(t, length, .00076, .007)*.686;
      out.left[i] += amp*(1+pan);
      out.right[i] += amp*(1-pan);
      if (pan < 0) out.left[i+lag] += width*amp;
      else out.right[i+lag] += width*amp;
      upper = filtered;
    }
    if (key === 76 || key === 73 || roll)
      return echo(out.id, out.left, out.right, .165, 3, key === 76 ? .59 : roll ? .28 : .4, .56, 0, .52, true);
    return out;
  }

  class Instruments {
    constructor(bpm, hit) {
      this.step = 15 / bpm;
      this.hit = hit;
      this.sequence = 0;
      this.pulses = 0;
      this.second = .45;
      this.mod = .45;
      this.gate = .76;
      this.arpStep = 0;
    }
    // Take CC1/CC2/CC70 from the live MIDI stream. The other controls are shared
    // with the 303 and SH-101 front panels so manual tuning works too.
    midi(status, key, velocity, rig, useHit) {
      if (status === 0xb4 && key === 70) this.gate = velocity / 127;
      if (status === 0xb4 && key === 1) this.mod = velocity / 127;
      if (status === 0xb4 && key === 2) this.second = velocity / 127;
      if ((status & 240) !== 144 || !velocity) return null;
      const step = this.step, get = id => rig.getParam(id);
      switch (status & 15) {
        case 2: return bass(key, velocity, step, get('bass.cutoff'));
        case 3: return pulse(key, velocity, step, get('acid1.cutoff'), get('acid1.resonance'), this.pulses++);
        case 4: return formant(key, velocity, step, get('acid2.cutoff'), get('acid2.resonance'), this.second, this.mod, this.gate);
        case 5: return unison(key, velocity, step, get('lead.cutoff'), this.sequence++);
        case 6: return arp(key, velocity, step, get('arp.cutoff'), this.arpStep++);
        case 9:
          if (key === 36 && useHit) return { id: 'kick', left: this.hit, gain: velocity/114 };
          if ([37,38,40,42,46,47,49,50,51,69,73,75,76].includes(key)) return kit(key, velocity, step, ++this.sequence);
      }
      return null;
    }
  }

  const groups = [
    ['Бочка', 'kick'], ['Бас', 'bass'], ['Ударные', 'drums'],
    ['Пульс', 'acid1'], ['Резонанс', 'acid2'], ['Мелодия', 'lead'],
    ['Арпеджио', 'arp'], ['Фон и FX', 'pad', 'fx']
  ];

  class Player {
    constructor(ctx, rig, song, controls) {
      this.ctx = ctx;
      this.rig = rig;
      this.bank = song.bank;
      this.controls = controls;
      this.engine = new Instruments(song.bpm, song.hit);
      this.sources = new Set();
      this.count = 0;
      this.hits = 0;
    }

    update() {
      const strips = this.controls.strips;
      const solo = strips.some(s => s.solo);
      strips.forEach((s, i) => {
        const value = s.mute || (solo && !s.solo) ? 0 : s.gain;
        for (const id of groups[i].slice(1)) this.rig.setStripTrim(id, value);
      });
    }

    makeBuffer(note) {
      const b = this.ctx.createBuffer(note.right ? 2 : 1, note.left.length, RATE);
      b.getChannelData(0).set(note.left);
      if (note.right) b.getChannelData(1).set(note.right);
      return b;
    }

    // Return true only when replacing the built-in drum. Other voices
    // layer with the existing rig, through the same mixer and effect sends.
    midi(m, when) {
      if (this.closed) return false;
      const note = this.engine.midi(m.status, m.d1, m.d2, this.rig, this.controls.mode === 'hit');
      if (!note) return false;
      const kick = note.id === 'kick';
      const source = this.ctx.createBufferSource();
      const dest = this.rig.stripInputs.get(note.id);
      let gain;
      if (kick) {
        this.kickBuffer ??= this.makeBuffer(note);
        source.buffer = this.kickBuffer;
        gain = this.ctx.createGain();
        gain.gain.value = note.gain;
        source.connect(gain);
        gain.connect(dest);
        this.hits++;
      } else {
        source.buffer = this.makeBuffer(note);
        source.connect(dest);
      }
      source.onended = () => {
        this.sources.delete(source);
        source.disconnect();
        gain?.disconnect();
      };
      source.start(when);
      this.sources.add(source);
      this.count++;
      return kick;
    }

    stop() {
      this.closed = true;
      const t = this.ctx.currentTime;
      for (const node of this.sources) node.stop(t + .025);
      this.rig.allOff(t);
      this.rig.synthOutput.gain.setTargetAtTime(0, t, .004);
      this.rig.synthOutput.gain.setTargetAtTime(1, t + .6, .05);
      for (const group of groups) for (const id of group.slice(1)) this.rig.setStripTrim(id, 1);
    }
  }

  function controls(song, mode = 'hit') {
    const bank = song.bank;
    const box = byId('bank-panel');
    box.hidden = false;
    const sel = byId('bank-section');
    sel.replaceChildren(...bank.sections.map(([bar, name]) =>
      new Option(stamp(bar ? song.timeAt(bank.pickup + bar*4*song.ppqn) / 1e6 : 0) + ' · ' + name, String(bar))));
    byId('bank-name').textContent = bank.title;
    byId('bank-artist').textContent = bank.artist + ' · ReBirth Studio';
    byId('bank-time').textContent = song.bpm.toFixed(3).replace('.', ',') + ' BPM · ' +
      bank.bars + ' тактов · ' + stamp(song.duration / 1e6);
    const stripBox = byId('bank-strips');
    stripBox.replaceChildren();
    let active;
    const state = {
      mode, strips: [],
      get start() { return Number(sel.value); },
      attach(player) { active = player; sel.disabled = !!player; },
    };
    const modeButtons = box.querySelectorAll('[data-listen]');
    function update() {
      for (const b of modeButtons) b.setAttribute('aria-pressed', String(b.dataset.listen === state.mode));
      byId('bank-synth').textContent = state.mode === 'hit'
        ? 'Сэмплер играет один удар бочки (' + Math.round(1000 * song.hit.length / RATE) + ' мс). Остальные звуки синтезируются.'
        : 'Все инструменты играют по MIDI. Бочку синтезирует 909. Сэмплер выключен.';
      active?.update();
    }
    for (const b of modeButtons) b.onclick = () => { state.mode = b.dataset.listen; update(); };
    groups.forEach(([name], i) => {
      const s = { gain: 1, mute: false, solo: false };
      state.strips.push(s);
      const row = document.createElement('div');
      row.className = 'bank-row';
      const label = document.createElement('label');
      label.textContent = name;
      const slider = document.createElement('input');
      slider.type = 'range'; slider.min = 0; slider.max = 140; slider.value = 100;
      slider.id = label.htmlFor = 'bank-fader-' + i;
      const out = document.createElement('span');
      out.textContent = '100%';
      slider.oninput = () => {
        s.gain = Number(slider.value) / 100;
        out.textContent = slider.value + '%';
        update();
      };
      row.append(label, slider, out);
      for (const mode of ['mute','solo']) {
        const btn = document.createElement('button');
        btn.type = 'button'; btn.className = 'btn';
        btn.textContent = mode === 'mute' ? 'M' : 'S';
        btn.title = (mode === 'mute' ? 'Mute ' : 'Solo ') + name;
        btn.setAttribute('aria-label', btn.title);
        btn.setAttribute('aria-pressed', 'false');
        btn.onclick = () => { s[mode] = !s[mode]; btn.setAttribute('aria-pressed', String(s[mode])); update(); };
        row.appendChild(btn);
      }
      stripBox.appendChild(row);
    });
    byId('bank-info').textContent = 'M — выключить партию, S — послушать соло';
    update();
    return state;
  }

  function controller(status, control, value) {
    if ((status & 240) !== 176) return null;
    const channel = status & 15;
    const voice = [null,null,'bass','acid1','acid2','lead','arp',null,'pad'][channel];
    if (!voice) return null;
    if (channel === 8 && control === 7) return ['pad.level', value / 127 * .52, .72];
    if (control === 74 || control === 71) return [
      voice + (control === 74 ? '.cutoff' : '.resonance'), value / 127, control === 74 ? .115 : .17
    ];
    return null;
  }

  const api = { load, tempoAt, section, Player, Instruments, kickPCM, controls, controller, stamp };
  if (typeof module !== 'undefined' && module.exports) module.exports = api;
  else root.InstrumentBank = api;
})(globalThis);
