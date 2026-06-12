#!/usr/bin/env python3
"""
Adversarial test-corpus generator for the Dialog Bias detector
(source/dsp/AgcLoop.h). Produces the seven cases from the corpus brief at
48 kHz and 96 kHz, 24-bit PCM WAV, peak-normalized to -3 dBFS.

Design constraint: every asset must put energy in the bands the detector
actually measures, with the feature signature the case is meant to test:

  CASE_01 guitar      fingerpicked acoustic: tonal flatness (LOW) in 500-4k,
                      single-string events at 2-4 Hz for real envelope
                      modulation, soft pick clicks >4 kHz. (Strummed guitar
                      was measured at flatness ~0.15 / modAvg ~0.28 -- it
                      passes the detector trivially; fingerpicked is the
                      adversarial variant.)
  CASE_02 piano       tonal flatness with NO HF bursts -- targets the
                      crestGate blind spot of the harmonicity gate. Note
                      rate in the syllabic band, rests for envelope depth.
  CASE_03 percussion  broadband flatness (HIGH), syllabic-rate hits, almost
                      no >5 kHz energy (applause path stays far below its
                      0.22 hiFrac floor -- boundary NOT stressed here).
                      Expectation: should NOT read as dialog; measures
                      whether it does. Quiet 100-600 Hz room bed keeps the
                      -45 LUFS gate open so this measures classification,
                      not gate chatter.
  CASE_04 remote      real TTS speech band-limited 300-3400 Hz. NOTE: the
                      AgcLoop presence numerator is a one-pole HP at 4 kHz
                      whose skirt leaks 1-3.4 kHz speech into hfMs, so
                      presence reads ~0.02-0.03 (intimate band), NOT <0.005.
                      Expectation: still detected as dialog, floor at the
                      intimate (more-lift) end. The hfGuard region is
                      unreachable by bandlimiting alone.
  CASE_05 flute       3 s true silence -> tonal melodic phrases with note
                      onsets at syllabic rate (the v0.8.5 regression shape).
                      Long legato notes, >=4 s phrases, short gaps: the
                      1.5 s flatness EMA must settle tonal-low inside a
                      phrase (digital-silence frames read flatness 1.0).
  CASE_06 whisper     real whispered TTS (macOS "Whisper" voice): unvoiced
                      speech, no harmonic core -- the safety case that must
                      KEEP reading as dialog.
  CASE_07 continuity  TTS speech (~18 s) butt-spliced into fingerpicked
                      guitar (32 s), same channel, no gap. Tests section
                      inheritance AND release: the 20 s section-release
                      boundary lands inside the guitar tail.

Instruments are physical-model/additive synthesis (Karplus-Strong strings,
inharmonic piano partials, modal cajon) because naive sine+noise stand-ins
put no tonal energy in the 500-4000 Hz analysis band and test nothing.
Speech cases use macOS `say` so the syllabic 2-8 Hz modulation is real.

Reproducibility: musical decisions and sr-dependent noise draws use
SEPARATE rng streams, so the 48 kHz and 96 kHz renders of a case are the
same musical content (same notes, timing, velocities).

Usage:  python3 generate_corpus.py [outdir]      (default: ./out, gitignored)
Requires: numpy, scipy, macOS `say` + `afconvert`, voices Samantha + Whisper.
"""

import subprocess
import sys
import tempfile
import wave
from pathlib import Path

import numpy as np
from scipy import signal

RATES = [48000, 96000]
PEAK_DBFS = -3.0


# ---------------------------------------------------------------------------
# I/O helpers
# ---------------------------------------------------------------------------

def db_to_amp(db):
    return 10.0 ** (db / 20.0)


def write_wav24(path, sr, data):
    """data: float array, shape (N,) mono or (N, 2) stereo, range ~[-1, 1]."""
    data = np.asarray(data, dtype=np.float64)
    if data.ndim == 1:
        nch = 1
        interleaved = data
    else:
        nch = data.shape[1]
        interleaved = data.reshape(-1)  # C order interleaves frames

    scaled = np.clip(np.round(interleaved * 8388607.0), -8388608, 8388607)
    as_i4 = scaled.astype("<i4")
    # little-endian int32 -> drop the high byte of each 4-byte group = int24
    raw = np.frombuffer(as_i4.tobytes(), dtype=np.uint8).reshape(-1, 4)[:, :3]

    with wave.open(str(path), "wb") as w:
        w.setnchannels(nch)
        w.setsampwidth(3)
        w.setframerate(sr)
        w.writeframes(raw.tobytes())


def read_wav16_mono(path):
    """Read a 16-bit PCM WAV (afconvert output) as mono float64 + rate."""
    with wave.open(str(path), "rb") as w:
        if w.getsampwidth() != 2:
            raise RuntimeError(
                f"{path}: expected 16-bit PCM, got sampwidth={w.getsampwidth()}")
        sr = w.getframerate()
        nch = w.getnchannels()
        raw = w.readframes(w.getnframes())
    x = np.frombuffer(raw, dtype="<i2").astype(np.float64) / 32768.0
    if nch > 1:
        x = x.reshape(-1, nch).mean(axis=1)
    return x, sr


def peak_normalize(x, peak_dbfs=PEAK_DBFS):
    m = np.max(np.abs(x))
    return x * (db_to_amp(peak_dbfs) / m) if m > 0 else x


def rms_normalize(x, rms_dbfs):
    r = np.sqrt(np.mean(np.square(x)))
    return x * (db_to_amp(rms_dbfs) / r) if r > 0 else x


def fade_in(x, sr, seconds=2.5):
    """Squared-ramp fade so a hard file start doesn't spike the detector's
    mod cascade from its reset state (modSlowEnv ~ 0 -> modIndex blows up)."""
    n = min(len(x), int(sr * seconds))
    ramp = np.linspace(0.0, 1.0, n) ** 2
    x[:n] *= ramp
    return x


# ---------------------------------------------------------------------------
# TTS via macOS say + afconvert
# ---------------------------------------------------------------------------

def tts(text, voice, sr, rate_wpm=170):
    """Render text with `say`, resample with afconvert, return mono float."""
    with tempfile.TemporaryDirectory() as td:
        aiff = Path(td) / "tts.aiff"
        wav = Path(td) / "tts.wav"
        subprocess.run(
            ["say", "-v", voice, "-r", str(rate_wpm), "-o", str(aiff), text],
            check=True,
        )
        try:
            subprocess.run(
                ["afconvert", "-f", "WAVE", "-d", f"LEI16@{sr}", "-c", "1",
                 str(aiff), str(wav)],
                check=True, capture_output=True,
            )
        except subprocess.CalledProcessError as e:
            raise RuntimeError(
                "afconvert failed: "
                + e.stderr.decode(errors="replace")) from e
        x, got_sr = read_wav16_mono(wav)
        if got_sr != sr:
            raise RuntimeError(f"afconvert returned {got_sr}, wanted {sr}")
    return x


SPEECH_TEXT_LONG = (
    "Before we go any further this morning, I want to slow down and talk "
    "about what it means to actually listen. Not the kind of listening where "
    "you are waiting for your turn to speak, but the kind where you set your "
    "own agenda down. When my daughter was seven, she asked me a question I "
    "could not answer, and instead of admitting that, I changed the subject. "
    "She noticed. Children always notice. So here is what I want to ask each "
    "of you to consider this week. Where in your life are you changing the "
    "subject? Where has the conversation gotten uncomfortable enough that "
    "you reached for the easier topic? Sit with that question. Do not rush "
    "past it. The uncomfortable conversation is almost always the one that "
    "matters most, and we both know it."
)

SPEECH_TEXT_SHORT = (
    "Thank you all for being here tonight. Before the band comes back, I "
    "want to take just a moment to mention next weekend. We are hosting the "
    "community dinner on Saturday at six, and we still need volunteers for "
    "setup and for the kitchen. If that is something you can help with, stop "
    "by the table in the lobby after the service tonight."
)

WHISPER_TEXT = (
    "Lord, we come before you quietly tonight. We bring the things we carry "
    "that no one else can see. The worry we hide behind busy schedules. The "
    "grief we have not spoken out loud. We lay each one down now. Give us "
    "rest where we are weary. Give us courage where we are afraid. Teach us "
    "to be still, and to know. We trust you with what we cannot control, "
    "and we thank you for what we so often overlook. Hear the prayers that "
    "have no words tonight. Amen."
)


# ---------------------------------------------------------------------------
# CASE 01 + 07: Karplus-Strong acoustic guitar (fingerpicked)
# ---------------------------------------------------------------------------

_ks_cache = {}


def ks_pluck(sr, f0, dur_s=1.2, brightness=0.4, g=0.992, seed=0):
    """Karplus-Strong plucked string: true harmonic series + natural HF decay."""
    key = (sr, round(f0, 2), dur_s, brightness, g, seed)
    if key in _ks_cache:
        return _ks_cache[key]
    rng = np.random.default_rng(seed * 7919 + int(f0))
    L = max(2, int(round(sr / f0)))
    buf = rng.uniform(-1.0, 1.0, L)
    # pre-soften the excitation: mellower pluck, less raw-noise character
    buf = signal.lfilter([brightness, 1.0 - brightness], [1.0], buf)
    # pick-position comb (strike ~1/7 along the string)
    pick = max(1, L // 7)
    buf = buf - np.concatenate([buf[-pick:], buf[:-pick]])

    n_periods = int(np.ceil(dur_s * sr / L))
    out = np.empty(n_periods * L)
    prev_last = buf[-1]
    for k in range(n_periods):
        shifted = np.concatenate([[prev_last], buf[:-1]])  # y[n-L-1]
        prev_last = buf[-1]  # last sample of the PRE-update block
        buf = g * 0.5 * (buf + shifted)
        out[k * L:(k + 1) * L] = buf
    out = out[: int(dur_s * sr)]
    out /= max(1e-9, np.max(np.abs(out)))
    _ks_cache[key] = out
    return out


def pick_transient(sr, noise_rng):
    """2.5 ms high-passed noise click: the pick/string contact."""
    n = int(sr * 0.0025)
    click = noise_rng.normal(0.0, 1.0, n) * np.exp(-np.arange(n) / (sr * 0.0008))
    b, a = signal.butter(2, 2000.0 / (sr * 0.5), "high")
    return signal.lfilter(b, a, click)


# upper-voicing chord tones (Hz) -- single-string fingerpicking stays sparse
# in the 500-4k analysis bins, which is what keeps flatness tonal-low.
_CHORDS = {
    "G":  [196.00, 246.94, 293.66, 392.00],   # G3 B3 D4 G4
    "C":  [196.00, 261.63, 329.63, 392.00],   # G3 C4 E4 G4
    "Em": [196.00, 246.94, 329.63, 392.00],   # G3 B3 E4 G4
    "D":  [220.00, 293.66, 369.99, 440.00],   # A3 D4 F#4 A4
}


def make_guitar(sr, duration=45.0, seed=11, do_fade=True):
    """Fingerpicked acoustic at ~104 BPM: one string per eighth-note slot
    (with skips), so the 500-4k envelope actually modulates at 2-4 Hz."""
    rng = np.random.default_rng(seed)            # musical decisions only
    noise_rng = np.random.default_rng(seed + 1)  # sr-dependent noise draws
    n = int(sr * duration)
    audio = np.zeros(n + sr * 2)  # tail room, trimmed later

    bpm = 104.0
    beat = 60.0 / bpm
    progression = ["G", "C", "Em", "D"]
    arp_order = [0, 2, 1, 3, 2, 1, 0, 2]  # chord-tone cycle per eighth slot

    t = 0.0
    bar = 0
    while t < duration:
        chord = _CHORDS[progression[bar % len(progression)]]
        for k in range(8):  # eighth slots in the bar
            if rng.random() < 0.25:  # rest: envelope contrast
                continue
            t_hit = t + k * beat / 2.0 + rng.normal(0.0, 0.004)
            if t_hit < 0 or t_hit >= duration:
                continue
            f0 = chord[arp_order[k] % len(chord)]
            vel = rng.uniform(0.55, 1.0)
            i0 = int(t_hit * sr)
            tone = ks_pluck(sr, f0, seed=seed) * vel
            end = min(i0 + len(tone), len(audio))
            if i0 < end:
                audio[i0:end] += tone[: end - i0] * 0.5
            click = pick_transient(sr, noise_rng) * vel * 0.04
            cend = min(i0 + len(click), len(audio))
            if i0 < cend:
                audio[i0:cend] += click[: cend - i0]
        t += 4.0 * beat
        bar += 1

    audio = audio[:n]
    return fade_in(audio, sr) if do_fade else audio


# ---------------------------------------------------------------------------
# CASE 02: additive piano with inharmonicity
# ---------------------------------------------------------------------------

_piano_cache = {}


def piano_note(sr, f0, dur_s=1.2, seed=0):
    key = (sr, round(f0, 2), dur_s, seed)
    if key in _piano_cache:
        return _piano_cache[key]
    rng = np.random.default_rng(int(f0 * 100) + seed)
    n = int(sr * dur_s)
    t = np.arange(n) / sr
    out = np.zeros(n)
    B = 0.00035  # string stiffness -> inharmonic partials
    n_partials = max(4, min(24, int((sr * 0.45) / f0)))
    for p in range(1, n_partials + 1):
        fp = p * f0 * np.sqrt(1.0 + B * p * p)
        if fp >= sr * 0.45:
            break
        amp = (1.0 / p) * np.exp(-0.12 * (p - 1))
        decay = np.exp(-t * (1.8 + 0.8 * p))
        out += amp * decay * np.sin(2.0 * np.pi * fp * t
                                    + rng.uniform(0, 2 * np.pi))
    # hammer thump: 6 ms low-passed noise. Kept LOW and dark on purpose:
    # this case targets the crestGate blind spot (tonal, no HF bursts),
    # so the >4 kHz band must stay quiet with margin.
    hn = int(sr * 0.006)
    thump = rng.normal(0, 1, hn) * np.exp(-np.arange(hn) / (sr * 0.0015))
    b, a = signal.butter(2, 1500.0 / (sr * 0.5), "low")
    out[:hn] += signal.lfilter(b, a, thump) * 0.15
    out /= max(1e-9, np.max(np.abs(out)))
    _piano_cache[key] = out
    return out


def midi_hz(m):
    return 440.0 * 2.0 ** ((m - 69) / 12.0)


def make_piano(sr, duration=45.0, seed=23):
    """Hymn-like right-hand melody + short bass note each bar, ~96 BPM,
    ~25% rests so the note-rate envelope modulation has real depth."""
    rng = np.random.default_rng(seed)
    n = int(sr * duration)
    audio = np.zeros(n + sr * 3)
    beat = 60.0 / 96.0

    # C-major melody phrases (MIDI), quarter/eighth mix
    melody = [72, 74, 76, 79, 76, 74, 72, 67, 69, 72, 71, 69, 67, 64,
              65, 67, 69, 72, 74, 72, 69, 67, 65, 64, 62, 60]
    bass = [48, 43, 45, 41]  # C3 G2 A2 F2

    t = 0.0
    mi = 0
    bar = 0
    while t < duration:
        # short bass note at bar start (long pedal tones flatten the env)
        bn = piano_note(sr, midi_hz(bass[bar % 4]), dur_s=2.0)
        i0 = int(t * sr)
        end = min(i0 + len(bn), len(audio))
        audio[i0:end] += bn[: end - i0] * 0.4

        # melody: mixture of quarters and pairs of eighths, with rests
        bt = 0.0
        while bt < 4.0 * beat - 1e-9:
            dur = beat if rng.random() < 0.6 else beat / 2.0
            rest = rng.random() < 0.25
            t_note = t + bt + rng.normal(0.0, 0.006)
            if not rest and 0 <= t_note < duration:
                note = piano_note(sr, midi_hz(melody[mi % len(melody)]))
                vel = rng.uniform(0.6, 1.0)
                i0 = int(t_note * sr)
                end = min(i0 + len(note), len(audio))
                audio[i0:end] += note[: end - i0] * 0.62 * vel
                mi += 1
            bt += dur
        t += 4.0 * beat
        bar += 1

    return fade_in(audio[:n], sr)


# ---------------------------------------------------------------------------
# CASE 03: modal cajon
# ---------------------------------------------------------------------------

def cajon_bass(sr, noise_rng):
    """Membrane bass tone: pitch glide 105->78 Hz, plus LP thump."""
    n = int(sr * 0.28)
    t = np.arange(n) / sr
    f_inst = 78.0 + 27.0 * np.exp(-t / 0.05)
    phase = 2.0 * np.pi * np.cumsum(f_inst) / sr
    tone = np.sin(phase) * np.exp(-t / 0.12)
    hn = int(sr * 0.01)
    thump = noise_rng.normal(0, 1, hn) * np.exp(-np.arange(hn) / (sr * 0.002))
    b, a = signal.butter(2, 220.0 / (sr * 0.5), "low")
    out = tone
    out[:hn] += signal.lfilter(b, a, thump) * 0.8
    return out


def cajon_slap(sr, noise_rng, ghost=False):
    """Snare-corner slap: 900-4500 Hz noise burst + box modes. The >5 kHz
    skirt is tiny (measured hiFrac ~0.05 max vs the 0.22 applause floor),
    so this does NOT stress the applause boundary -- by a wide margin."""
    n = int(sr * 0.16)
    t = np.arange(n) / sr
    noise = noise_rng.normal(0, 1, n) * np.exp(-t / (0.018 if not ghost else 0.010))
    b, a = signal.butter(2, [900.0 / (sr * 0.5), 4500.0 / (sr * 0.5)], "band")
    out = signal.lfilter(b, a, noise)
    if not ghost:
        for fm, am, dm in [(172, 0.35, 0.045), (219, 0.28, 0.040),
                           (313, 0.22, 0.030), (428, 0.15, 0.025)]:
            out += am * np.sin(2 * np.pi * fm * t) * np.exp(-t / dm)
    return out * (0.35 if ghost else 1.0)


def make_percussion(sr, duration=45.0, seed=37):
    """Dense cajon groove @ 96 BPM over a quiet 100-600 Hz room bed. The bed
    (~-40 dBFS RMS) keeps the -45 LUFS gate open between hits so the asset
    measures steady-state classification, not gate-freeze chatter."""
    rng = np.random.default_rng(seed)            # musical decisions only
    noise_rng = np.random.default_rng(seed + 1)  # sr-dependent noise draws
    n = int(sr * duration)
    audio = np.zeros(n + sr)
    beat = 60.0 / 96.0

    t = 0.0
    while t < duration:
        events = [(0.0, "bass"), (1.0, "slap"), (2.5, "bass"), (3.0, "slap")]
        for e in np.arange(0.5, 4.0, 0.5):
            if rng.random() < 0.7 and all(abs(e - q) > 0.01 for q, _ in events):
                events.append((e, "ghost"))
        for off, kind in events:
            t_hit = t + off * beat + rng.normal(0.0, 0.005)
            if not (0 <= t_hit < duration):
                continue
            hit = (cajon_bass(sr, noise_rng) if kind == "bass"
                   else cajon_slap(sr, noise_rng, ghost=(kind == "ghost")))
            hit = hit * rng.uniform(0.85, 1.0)
            i0 = int(t_hit * sr)
            end = min(i0 + len(hit), len(audio))
            audio[i0:end] += hit[: end - i0]
        t += 4.0 * beat

    audio = fade_in(audio[:n], sr)
    # room bed: band-limited noise, constant level, present from sample 0
    b, a = signal.butter(2, [100.0 / (sr * 0.5), 600.0 / (sr * 0.5)], "band")
    bed = signal.lfilter(b, a, noise_rng.normal(0, 1, n))
    bed = rms_normalize(bed, -40.0)
    # hits peak ~1.0 here; final peak normalize rescales both together
    return audio + bed


# ---------------------------------------------------------------------------
# CASE 04: bandlimited remote voice
# ---------------------------------------------------------------------------

def make_remote_voice(sr):
    x = tts(SPEECH_TEXT_LONG, "Samantha", sr)
    x = rms_normalize(x, -20.0)
    # telephone band: 4th-order butterworth HP 300 / LP 3400
    b, a = signal.butter(4, 300.0 / (sr * 0.5), "high")
    x = signal.lfilter(b, a, x)
    b, a = signal.butter(4, 3400.0 / (sr * 0.5), "low")
    x = signal.lfilter(b, a, x)
    # light 3:1 compression above -22 dBFS (10 ms envelope)
    env = signal.lfilter([1 - np.exp(-1 / (sr * 0.010))],
                         [1, -np.exp(-1 / (sr * 0.010))], np.abs(x))
    env_db = 20.0 * np.log10(np.maximum(env, 1e-7))
    over = np.maximum(env_db - (-22.0), 0.0)
    gain = db_to_amp(-over * (1.0 - 1.0 / 3.0))
    x = x * gain
    return np.column_stack([x, x])  # dual mono


# ---------------------------------------------------------------------------
# CASE 05: flute from silence
# ---------------------------------------------------------------------------

def flute_note(sr, f0, dur_s, noise_rng):
    n = int(sr * dur_s)
    t = np.arange(n) / sr
    # vibrato by phase integration (5.2 Hz, 0.4% depth, fades in)
    vib_depth = 0.004 * np.clip(t / 0.25, 0, 1)
    f_inst = f0 * (1.0 + vib_depth * np.sin(2 * np.pi * 5.2 * t))
    phase = 2.0 * np.pi * np.cumsum(f_inst) / sr
    tone = (np.sin(phase) + 0.35 * np.sin(2 * phase)
            + 0.12 * np.sin(3 * phase) + 0.05 * np.sin(4 * phase))
    # envelope: 40 ms attack, sustain with breath sway, 60 ms release
    env = np.minimum(t / 0.04, 1.0) * np.minimum((dur_s - t) / 0.06, 1.0)
    env = np.clip(env, 0.0, 1.0) * (1.0 + 0.05 * np.sin(2 * np.pi * 0.9 * t))
    # breath noise shaped to the note (1.5-5 kHz, low level)
    lo = 1500.0 / (sr * 0.5)
    hi = min(5000.0 / (sr * 0.5), 0.99)
    b, a = signal.butter(2, [lo, hi], "band")
    breath = signal.lfilter(b, a, noise_rng.normal(0, 1, n)) * 0.032
    # tonguing chiff at onset: 12 ms HF noise, quiet -- broadband noise in
    # the 500-4k analysis band raises measured flatness if overdone
    cn = int(sr * 0.012)
    chiff = np.zeros(n)
    bb, ab = signal.butter(2, 2000.0 / (sr * 0.5), "high")
    chiff[:cn] = signal.lfilter(bb, ab, noise_rng.normal(0, 1, cn)) * 0.02
    chiff[:cn] *= np.exp(-np.arange(cn) / (sr * 0.004))
    return (tone + breath) * env + chiff


def make_flute(sr, duration=35.0, seed=51):
    """3 s digital silence, then legato pentatonic phrases. Notes 0.5-1.0 s
    with ~20 ms overlaps, 8-12 notes per phrase (>= 4 s sounding so the
    1.5 s flatness EMA settles tonal-low), gaps <= 0.3 s. Note onsets stay
    in the syllabic band -- the v0.8.5 false-dialog shape."""
    rng = np.random.default_rng(seed)            # melody/timing decisions
    noise_rng = np.random.default_rng(seed + 1)  # breath/chiff noise
    n = int(sr * duration)
    audio = np.zeros(n)
    scale = [587.33, 659.25, 739.99, 880.00, 987.77, 1174.66]  # D maj pent

    t = 3.0  # true silence head
    while t < duration - 1.0:
        phrase_len = rng.integers(8, 13)
        for _ in range(phrase_len):
            if t >= duration - 0.8:
                break
            f0 = scale[rng.integers(0, len(scale))]
            dur = rng.uniform(0.5, 1.0)
            note = flute_note(sr, f0, dur, noise_rng)
            i0 = int(t * sr)
            end = min(i0 + len(note), n)
            audio[i0:end] += note[: end - i0]
            t += dur - 0.02  # true legato: ~20 ms overlap, no zero gap
        t += rng.uniform(0.15, 0.3)  # short breath between phrases

    return np.column_stack([audio, audio])  # stereo identical


# ---------------------------------------------------------------------------
# CASE 06 + 07
# ---------------------------------------------------------------------------

def make_whisper(sr):
    x = tts(WHISPER_TEXT, "Whisper", sr, rate_wpm=150)
    return rms_normalize(x, -22.0)


def make_continuity(sr, seed=11):
    """Speech butt-spliced into guitar: NO padding, NO gap. The speech runs
    its natural length (~18 s); the guitar tail is 32 s so the detector's
    20 s section release lands inside the asset and is observable."""
    speech = tts(SPEECH_TEXT_SHORT, "Samantha", sr)
    speech = rms_normalize(speech, -20.0)
    if len(speech) < sr * 15:
        raise RuntimeError(
            f"speech rendered only {len(speech) / sr:.1f}s; "
            "need >= 15 s for the section to engage and settle")
    guitar = make_guitar(sr, duration=32.0, seed=seed, do_fade=False)
    guitar = rms_normalize(guitar, -20.0)
    return np.concatenate([speech, guitar])


# ---------------------------------------------------------------------------
# main
# ---------------------------------------------------------------------------

CASES = [
    ("CASE_01_GUITAR", lambda sr: make_guitar(sr), 1),
    ("CASE_02_PIANO", lambda sr: make_piano(sr), 1),
    ("CASE_03_PERCUSSION", lambda sr: make_percussion(sr), 1),
    ("CASE_04_REMOTE_VOICE", make_remote_voice, 2),
    ("CASE_05_FLUTE_SILENCE", lambda sr: make_flute(sr), 2),
    ("CASE_06_WHISPER_PRAYER", make_whisper, 1),
    ("CASE_07_CONTINUITY", lambda sr: make_continuity(sr), 1),
]


def preflight_voices():
    out = subprocess.run(["say", "-v", "?"], check=True,
                         capture_output=True, text=True).stdout
    for voice in ("Samantha", "Whisper"):
        if not any(line.split() and line.split()[0] == voice
                   for line in out.splitlines()):
            raise RuntimeError(
                f"macOS voice '{voice}' is not installed; "
                "install it in System Settings > Accessibility > Spoken Content")


def main():
    outdir = Path(sys.argv[1] if len(sys.argv) > 1 else
                  Path(__file__).parent / "out")
    outdir.mkdir(parents=True, exist_ok=True)
    preflight_voices()
    for sr in RATES:
        tag = f"{sr // 1000}k"
        for name, fn, want_ch in CASES:
            x = fn(sr)
            x = peak_normalize(x)
            got_ch = 1 if x.ndim == 1 else x.shape[1]
            if got_ch != want_ch:
                raise RuntimeError(
                    f"{name}: expected {want_ch} channel(s), got {got_ch}")
            path = outdir / f"{name}_{tag}.wav"
            write_wav24(path, sr, x)
            dur = (x.shape[0] if x.ndim > 1 else len(x)) / sr
            print(f"  {path.name}: {dur:.1f}s {got_ch}ch peak "
                  f"{20 * np.log10(np.max(np.abs(x))):.1f} dBFS")
    print("done.")


if __name__ == "__main__":
    main()
