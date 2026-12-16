// Offline Web Audio API Retro Arcade Synthesizer + Safe Haptics
window.SFX = (() => {
  let ctx = null;
  let muted = localStorage.getItem('arcade_mute') === '1';
  let vibeOn = localStorage.getItem('arcade_vibe') !== '0';

  function ensureCtx() {
    if (muted) return null;
    if (!ctx) {
      const AC = window.AudioContext || window.webkitAudioContext;
      if (!AC) return null;
      ctx = new AC();
    }
    if (ctx.state === 'suspended') {
      ctx.resume().catch(() => {});
    }
    return ctx;
  }

  const unlock = () => ensureCtx();
  window.addEventListener('pointerdown', unlock, { passive: true });
  window.addEventListener('touchstart', unlock, { passive: true });

  function tone(freq, dur, type = 'square', vol = 0.12, endFreq = null, delay = 0) {
    const c = ensureCtx();
    if (!c) return;
    const t = c.currentTime + delay;
    const osc = c.createOscillator();
    const gain = c.createGain();
    osc.type = type;
    osc.frequency.setValueAtTime(freq, t);
    if (endFreq !== null) {
      osc.frequency.exponentialRampToValueAtTime(Math.max(20, endFreq), t + dur);
    }
    gain.gain.setValueAtTime(0.001, t);
    gain.gain.linearRampToValueAtTime(vol, t + 0.008);
    gain.gain.exponentialRampToValueAtTime(0.001, t + dur);
    osc.connect(gain);
    gain.connect(c.destination);
    osc.start(t);
    osc.stop(t + dur + 0.02);
  }

  function noise(dur, vol = 0.25, cutoff = 900) {
    const c = ensureCtx();
    if (!c) return;
    const len = Math.floor(c.sampleRate * dur);
    const buf = c.createBuffer(1, len, c.sampleRate);
    const data = buf.getChannelData(0);
    for (let i = 0; i < len; i++) data[i] = Math.random() * 2 - 1;
    const src = c.createBufferSource();
    src.buffer = buf;
    const filter = c.createBiquadFilter();
    filter.type = 'lowpass';
    filter.frequency.setValueAtTime(cutoff, c.currentTime);
    filter.frequency.exponentialRampToValueAtTime(90, c.currentTime + dur);
    const gain = c.createGain();
    gain.gain.setValueAtTime(vol, c.currentTime);
    gain.gain.exponentialRampToValueAtTime(0.001, c.currentTime + dur);
    src.connect(filter);
    filter.connect(gain);
    gain.connect(c.destination);
    src.start();
  }

  return {
    isMuted: () => muted,
    toggleMute: () => {
      muted = !muted;
      localStorage.setItem('arcade_mute', muted ? '1' : '0');
      if (!muted) tone(660, 0.06, 'sine', 0.1);
      return muted;
    },
    isVibeOn: () => vibeOn,
    toggleVibe: () => {
      vibeOn = !vibeOn;
      localStorage.setItem('arcade_vibe', vibeOn ? '1' : '0');
      if (vibeOn) {
        try { if (navigator.vibrate) navigator.vibrate(25); } catch {}
      }
      return vibeOn;
    },
    vibe: (pattern = 25) => {
      if (!vibeOn) return;
      try { if (navigator.vibrate) navigator.vibrate(pattern); } catch {}
    },
    click: () => tone(580, 0.045, 'triangle', 0.1, 820),
    place: () => tone(380, 0.07, 'sine', 0.12, 540),
    paddle: () => tone(720, 0.05, 'triangle', 0.13, 360),
    hit: () => { tone(240, 0.16, 'sawtooth', 0.16, 70); noise(0.14, 0.15, 1200); },
    miss: () => tone(160, 0.11, 'sine', 0.1, 95),
    beep: (lvl = 1) => {
      const f = 420 + (lvl - 1) * 175;
      tone(f, 0.075, lvl >= 4 ? 'sawtooth' : 'square', 0.11 + lvl * 0.015, f * 1.1);
    },
    boom: () => {
      tone(140, 0.55, 'sawtooth', 0.24, 30);
      noise(0.6, 0.35, 1600);
    },
    draw: () => {
      tone(880, 0.09, 'square', 0.16, 1320, 0);
      tone(1320, 0.18, 'square', 0.16, 1760, 0.07);
    },
    foul: () => {
      tone(190, 0.18, 'sawtooth', 0.18, 120, 0);
      tone(130, 0.25, 'sawtooth', 0.18, 80, 0.16);
    },
    goal: () => {
      tone(523, 0.09, 'triangle', 0.14, null, 0);
      tone(659, 0.09, 'triangle', 0.14, null, 0.08);
      tone(1046, 0.22, 'triangle', 0.16, null, 0.16);
    },
    win: () => {
      [523, 659, 784, 1046].forEach((f, i) => tone(f, 0.14, 'triangle', 0.15, null, i * 0.09));
    },
    lose: () => {
      [392, 330, 262].forEach((f, i) => tone(f, 0.18, 'sawtooth', 0.11, f * 0.9, i * 0.13));
    },
    creak: (lvl = 1) => {
      const f = 185 + lvl * 28;
      tone(f, 0.11, 'sawtooth', 0.12, f * 1.35);
    },
    glitch: () => {
      tone(980, 0.06, 'square', 0.14, 240, 0);
      tone(310, 0.08, 'sawtooth', 0.14, 880, 0.06);
      noise(0.12, 0.14, 2400);
    },
    zap: (pitch = 1) => {
      tone(260 * pitch, 0.055, 'sawtooth', 0.11, 540 * pitch);
    },
    pop: () => {
      tone(520, 0.09, 'sine', 0.28, 70);
      noise(0.24, 0.35, 3200);
    }
  };
})();
