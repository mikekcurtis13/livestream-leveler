#!/usr/bin/env python3
"""
Offline probe: Whisper-tiny decode confidence vs the current AgcLoop voice
score, on the labeled Mosaic / adversarial windows.

Question: does "I can decode words" separate spoken dialog from sung chorus,
or do worship lyrics light up the same way a sermon does?

Does not ship. Writes clips under analysis/decode_prior/out/ (gitignored).
"""

import argparse
import sys
import wave
from pathlib import Path

import numpy as np
import soundfile as sf
from scipy import signal as sp_signal

ROOT = Path(__file__).resolve().parent
ADV = ROOT / "adversarial" / "out"
DRIVE = (
    "/Users/michaelcurtis/Library/CloudStorage/"
    "GoogleDrive-michael@producedbymkc.com/My Drive/01 Projects/"
    "Livestream Leveler"
)
MOSAIC = Path(DRIVE) / "Mosaic Recordings" / "Mosaic_Pre Leveler.wav"
OUT = ROOT / "decode_prior" / "out"

sys.path.insert(0, str(ROOT / "v04"))
from detector_trace import (  # noqa: E402
    ema,
    kweight_sos,
    onepole_hp,
    onepole_lp,
)

# (label, class, path, t0, t1) — clips stay ~10-20 s so tiny stays honest
WINDOWS = [
    ("handheld_anno",     "speech",     MOSAIC, 166.0, 186.0),
    ("intimate_prayer",   "speech",     MOSAIC, 315.0, 335.0),
    ("two_pastor",        "speech",     MOSAIC, 1710.0, 1730.0),
    ("sermon",            "speech",     MOSAIC, 1791.0, 1811.0),
    ("remote_voice",      "speech",     ADV / "CASE_04_REMOTE_VOICE_48k.wav", 5.0, 25.0),
    ("whisper_prayer",    "speech",     ADV / "CASE_06_WHISPER_PRAYER_48k.wav", 5.0, 25.0),
    ("big_chorus_11:04",  "music",      MOSAIC, 659.0, 669.0),
    ("big_chorus_17:06",  "music",      MOSAIC, 1021.0, 1031.0),
    ("down_chorus",       "music",      MOSAIC, 1137.0, 1147.0),
    ("prechorus",         "music",      MOSAIC, 1382.0, 1402.0),
    ("tender_acoustic",   "music",      MOSAIC, 1511.0, 1521.0),
    ("guitar",            "instrument", ADV / "CASE_01_GUITAR_48k.wav", 10.0, 30.0),
    ("flute",             "instrument", ADV / "CASE_05_FLUTE_SILENCE_48k.wav", 8.0, 28.0),
]


def resample_mono16k(x, sr):
    mono = np.mean(x, axis=1) if x.ndim == 2 else x
    if sr == 16000:
        return mono.astype(np.float32)
    n = int(round(len(mono) * 16000 / sr))
    y = sp_signal.resample(mono.astype(np.float64), n)
    return y.astype(np.float32)


def write_wav16(path, audio_16k):
    pcm = np.clip(audio_16k, -1.0, 1.0)
    pcm = (pcm * 32767.0).astype(np.int16)
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(16000)
        w.writeframes(pcm.tobytes())


def decode_metrics(result, duration_s):
    segs = result.get("segments") or []
    text = " ".join((s.get("text") or "").strip() for s in segs).strip()
    if not text:
        text = (result.get("text") or "").strip()
    words = [w for w in text.split() if w]
    if not segs:
        return {
            "prior": 0.0,
            "no_speech": 1.0,
            "avg_logprob": -2.0,
            "compression": 0.0,
            "n_words": 0,
            "wps": 0.0,
            "text": text,
        }
    durs = np.array([max(1e-3, s["end"] - s["start"]) for s in segs])
    no_speech = float(np.average([s["no_speech_prob"] for s in segs], weights=durs))
    logprob = float(np.average([s["avg_logprob"] for s in segs], weights=durs))
    compr = float(np.average([s["compression_ratio"] for s in segs], weights=durs))
    speech_p = 1.0 - no_speech
    logp = float(np.clip((logprob + 1.0) / 0.8, 0.0, 1.0))
    prior = speech_p * logp
    return {
        "prior": prior,
        "no_speech": no_speech,
        "avg_logprob": logprob,
        "compression": compr,
        "n_words": len(words),
        "wps": len(words) / max(duration_s, 1e-3),
        "text": text,
    }


def detector_score(path, t0, t1, preroll=45.0):
    """Median scoreEnv / section fraction over [t0, t1], with preroll warmup."""
    info = sf.info(str(path))
    sr = info.samplerate
    proc_start = max(0.0, t0 - preroll)
    proc_end = t1 + 2.0
    f0 = int(proc_start * sr)
    n_read = min(int(proc_end * sr), info.frames) - f0
    x, _ = sf.read(str(path), start=f0, frames=n_read, dtype="float32", always_2d=True)
    x = x.astype(np.float64)
    nch = x.shape[1]
    t_off = f0 / sr

    msCoef = np.exp(-1.0 / (sr * 0.600))
    gateMsCoef = np.exp(-1.0 / (sr * 0.004))
    hpCoef = np.exp(-2.0 * np.pi * 200.0 / sr)
    lpCoef = np.exp(-2.0 * np.pi * 4000.0 / sr)
    hpDetCoef = np.exp(-2.0 * np.pi * 500.0 / sr)
    subLpCoef = np.exp(-2.0 * np.pi * 80.0 / sr)
    hiHpCoef = np.exp(-2.0 * np.pi * 5000.0 / sr)
    hfHpCoef = np.exp(-2.0 * np.pi * 4000.0 / sr)
    bandMsCoef = np.exp(-1.0 / (sr * 0.250))
    envFastCoef = np.exp(-1.0 / (sr * 0.020))
    modSlowCoef = np.exp(-1.0 / (sr * 0.250))
    modVarCoef = np.exp(-1.0 / (sr * 0.250))
    modAvgCoef = np.exp(-1.0 / (sr * 0.300))
    subFracSlowCoef = np.exp(-1.0 / (sr * 1.5))

    sos = kweight_sos(sr)
    k = np.column_stack([sp_signal.sosfilt(sos, x[:, c]) for c in range(nch)])
    msInst = np.sum(k * k, axis=1)
    envMs = ema(msInst, msCoef)
    gateEnvMs = ema(msInst, gateMsCoef)

    bp = np.empty_like(k)
    for c in range(nch):
        bp[:, c] = onepole_lp(onepole_hp(k[:, c], hpCoef), lpCoef)
    bpMs = ema(np.sum(bp * bp, axis=1), msCoef)
    Lbp = bp[:, 0]
    Rbp = bp[:, 1] if nch >= 2 else bp[:, 0]
    Mbp = 0.5 * (Lbp + Rbp)
    Sbp = 0.5 * (Lbp - Rbp)
    MbpMs = ema(Mbp * Mbp, bandMsCoef)
    SbpMs = ema(Sbp * Sbp, bandMsCoef)

    detMonoAbs = np.zeros(len(k))
    for c in range(nch):
        det_c = onepole_lp(onepole_hp(k[:, c], hpDetCoef), lpCoef)
        detMonoAbs += np.abs(det_c)
    envFast = ema(detMonoAbs, envFastCoef)
    modSlowEnv = ema(envFast, modSlowCoef)
    ac = envFast - modSlowEnv
    modVarAvg = ema(ac * ac, modVarCoef)
    modRms = np.sqrt(np.maximum(modVarAvg, 0.0))
    modIndex = modRms / np.maximum(modSlowEnv, 1e-9)
    modAvg = ema(modIndex, modAvgCoef)

    subMsInst = np.zeros(len(x))
    hiMsInst = np.zeros(len(x))
    hfAbs = np.zeros(len(x))
    for c in range(nch):
        subMsInst += onepole_lp(x[:, c], subLpCoef) ** 2
        hiMsInst += onepole_hp(x[:, c], hiHpCoef) ** 2
        hfAbs += np.abs(onepole_hp(x[:, c], hfHpCoef))
    subMs = ema(subMsInst, bandMsCoef)
    hiMs = ema(hiMsInst, bandMsCoef)
    subMsCls = ema(subMsInst, msCoef)
    hiMsCls = ema(hiMsInst, msCoef)
    hfEnvFast = ema(hfAbs, envFastCoef)
    hfMeanEnv = ema(hfEnvFast, np.exp(-1.0 / (sr * 1.0)))

    nper = 1 << int(round(np.log2(sr / (48000.0 / 2048.0))))
    hopN = nper // 2
    fF, tF, ZF = sp_signal.stft(x.mean(axis=1), fs=sr, nperseg=nper, noverlap=nper - hopN)
    PbF = np.abs(ZF[(fF >= 500) & (fF <= 4000), :]) ** 2 + 1e-20
    flatFrame = np.exp(np.mean(np.log(PbF), axis=0)) / np.mean(PbF, axis=0)
    framePow = np.mean(PbF, axis=0)
    hop_s = hopN / sr
    aE, aF, aS, aC = (np.exp(-hop_s / 1.5), np.exp(-hop_s / 0.25),
                      np.exp(-hop_s / 2.0), np.exp(-hop_s / 1.0))
    aP = np.exp(-hop_s / 30.0)
    reprime = int(np.ceil(3.0 / hop_s))
    warmup = int(np.ceil(4.0 / hop_s))
    fconvN = int(np.ceil(1.5 / hop_s))
    aFc = np.exp(-hop_s / 0.3)
    nFr = len(flatFrame)
    flatEma = np.empty(nFr)
    contrEma = np.empty(nFr)
    fe = fa = sl = ct = None
    pk, heldN, actN = 1e-20, 0, 0
    for i in range(nFr):
        pk = max(framePow[i], pk * aP)
        if framePow[i] > pk * 1e-6 and framePow[i] > 1e-15:
            f = flatFrame[i]
            if fe is None or heldN > reprime:
                fe, fa, sl, ct = f, f, f, 0.0
                actN = 0
            else:
                a = aFc if actN <= fconvN else aE
                fe = a * fe + (1 - a) * f
                fa = aF * fa + (1 - aF) * f
                sl = aS * sl + (1 - aS) * f
                actN += 1
                if actN > warmup:
                    ct = aC * ct + (1 - aC) * abs(fa - sl)
            heldN = 0
        else:
            heldN += 1
        flatEma[i] = 1.0 if fe is None else fe
        contrEma[i] = 0.0 if ct is None else ct
    flatness = np.interp(np.arange(len(x)) / sr, tF, flatEma)
    contrast = np.interp(np.arange(len(x)) / sr, tF, contrEma)

    subFracInst = subMs / np.maximum(subMs + bpMs + hiMs, 1e-12)
    subFracSlow = ema(subFracInst, subFracSlowCoef)
    lufs = -0.691 + 10.0 * np.log10(np.maximum(envMs, 1e-12))
    gateLufsArr = -0.691 + 10.0 * np.log10(np.maximum(gateEnvMs, 1e-12))

    step = max(1, int(round(sr * 0.001)))
    step_s = step / sr
    idx = np.arange(0, len(x), step)
    gL = gateLufsArr[idx]
    sFr = subFracSlow[idx]
    mAvg = modAvg[idx]
    bpD, subD, hiD = bpMs[idx], subMs[idx], hiMs[idx]
    subClsD, hiClsD = subMsCls[idx], hiMsCls[idx]
    MbpD, SbpD = MbpMs[idx], SbpMs[idx]
    luD = lufs[idx]
    flatD, hfEnvD, hfMeanD = flatness[idx], hfEnvFast[idx], hfMeanEnv[idx]
    contrD = contrast[idx]

    musicCtxCoefS = np.exp(-step_s / 30.0)
    scoreRelCoefS = np.exp(-step_s / 1.5)
    hfPeakRelS = np.exp(-step_s / 1.0)
    harmGateCoefS = np.exp(-step_s / 0.4)

    GATE_LUFS, GATE_HYST = -45.0, 3.0
    holdSteps = int(0.250 / step_s)
    secEngageSteps = int(1.5 / step_s)
    secReleaseSteps = int(20.0 / step_s)

    gated = False
    gatedSteps = 0
    gatedRunSteps = 0
    modWarmupSteps = int(1.0 / step_s)
    collapsed = False
    musicCtx = 0.0
    modActive = False
    modAboveSteps = 0
    scoreEnv = 0.0
    section = False
    secEngage = 0
    secDecay = 0
    hfPeak = 1e-6
    harmGate = 0.0

    n = len(idx)
    out_section = np.zeros(n, bool)
    out_score = np.zeros(n)
    for i in range(n):
        hfPeak = hfEnvD[i] if hfEnvD[i] > hfPeak else hfPeakRelS * hfPeak
        gl = gL[i]
        if gated:
            if gl < GATE_LUFS + GATE_HYST:
                gatedRunSteps = min(gatedRunSteps + 1, int(25.0 / step_s))
            if gatedSteps < holdSteps:
                gatedSteps += 1
            elif gl > GATE_LUFS + GATE_HYST:
                gated = False
                if gatedRunSteps >= int(20.0 / step_s):
                    section = False
                    secDecay = 0
                if gatedRunSteps >= int(1.0 / step_s):
                    modWarmupSteps = int(1.0 / step_s)
                gatedRunSteps = 0
        else:
            if gl < GATE_LUFS:
                gated = True
                gatedSteps = 0

        if collapsed:
            if sFr[i] < 0.55:
                collapsed = False
        else:
            if sFr[i] > 0.75:
                collapsed = True

        if not gated and not collapsed:
            speechFrac = bpD[i] / max(bpD[i] + subD[i] + hiD[i], 1e-12)
            speechFracCls = bpD[i] / max(bpD[i] + subClsD[i] + hiClsD[i], 1e-12)
            looksMusic = mAvg[i] < 0.20
            musicCtx = musicCtxCoefS * musicCtx + (1 - musicCtxCoefS) * (1.0 if looksMusic else 0.0)
            bedPresent = np.clip((0.86 - speechFrac) / (0.86 - 0.74), 0.0, 1.0)
            engageHoldSteps = int((0.5 + 12.0 * musicCtx * bedPresent) / step_s)
            warmupBlocking = modWarmupSteps > 0 and not section
            if modWarmupSteps > 0:
                modWarmupSteps -= 1
                if warmupBlocking:
                    modAboveSteps = 0
            if modActive:
                if mAvg[i] < 0.28:
                    modActive = False
                    modAboveSteps = 0
            else:
                if mAvg[i] > 0.35 and not warmupBlocking:
                    if modAboveSteps < engageHoldSteps:
                        modAboveSteps += 1
                    else:
                        modActive = True
                elif mAvg[i] <= 0.35:
                    modAboveSteps = 0

            modFloor = 0.28 if modActive else 0.35
            modNorm = np.clip((mAvg[i] - modFloor) / (0.45 - modFloor), 0.0, 1.0) if modActive else 0.0
            musicGate = np.clip((speechFracCls - 0.55) / (0.75 - 0.55), 0.0, 1.0)
            centerDom = MbpD[i] / max(MbpD[i] + SbpD[i], 1e-12)
            centerGate = np.clip((centerDom - 0.85) / (0.95 - 0.85), 0.0, 1.0)
            centerWeight = 0.5 + 0.5 * centerGate
            hfCrest = hfPeak / max(hfMeanD[i], 1e-12)
            flatGate = np.clip((flatD[i] - 0.025) / (0.050 - 0.025), 0.0, 1.0)
            crestGate = np.clip((hfCrest - 1.8) / (2.8 - 1.8), 0.0, 1.0)
            contrGate = np.clip((contrD[i] - 0.010) / (0.022 - 0.010), 0.0, 1.0)
            harmGate = harmGateCoefS * harmGate + (1 - harmGateCoefS) * max(flatGate, crestGate * contrGate)
            rawScore = modNorm * musicGate * centerWeight * harmGate
            hiFrac = hiD[i] / max(bpD[i] + subD[i] + hiD[i], 1e-12)
            applauseLike = (speechFrac < 0.45) and (hiFrac > 0.30)
            if rawScore >= scoreEnv:
                scoreEnv = rawScore
            elif applauseLike:
                pass
            else:
                scoreEnv = scoreRelCoefS * scoreEnv + (1 - scoreRelCoefS) * rawScore

            if section:
                bandOnset = ((not applauseLike) and (speechFrac < 0.78) and (luD[i] > -25.0))
                ambiguous = ((musicCtx >= 0.25) and (not applauseLike)
                             and (0.25 <= scoreEnv < 0.55))
                relHold = (int(0.75 / step_s) if bandOnset
                           else int(1.0 / step_s) if ambiguous
                           else secReleaseSteps)
                if scoreEnv >= 0.55 and not bandOnset:
                    secDecay = 0
                else:
                    secDecay += 1
                    if secDecay >= relHold:
                        section = False
                        secDecay = 0
            else:
                if scoreEnv >= 0.55:
                    secEngage += 1
                    if secEngage >= secEngageSteps:
                        section = True
                        secEngage = 0
                        secDecay = 0
                else:
                    secEngage = 0

        out_section[i] = section
        out_score[i] = scoreEnv

    t = t_off + idx / sr
    w = (t >= t0) & (t <= t1)
    sc = out_score[w]
    sec = out_section[w]
    if len(sc) == 0:
        return {"score_median": 0.0, "score_max": 0.0, "section_frac": 0.0, "mod_median": 0.0}
    return {
        "score_median": float(np.median(sc)),
        "score_max": float(np.max(sc)),
        "section_frac": float(np.mean(sec)),
        "mod_median": float(np.median(modAvg[idx][w])),
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--model", default="mlx-community/whisper-tiny")
    ap.add_argument("--skip-detector", action="store_true")
    args = ap.parse_args()

    missing = [w for w in WINDOWS if not Path(w[2]).exists()]
    if missing:
        print("missing audio:")
        for label, cls, path, t0, t1 in missing:
            print(f"  {label}: {path}")
        sys.exit(1)

    OUT.mkdir(parents=True, exist_ok=True)

    import mlx_whisper

    print(f"model: {args.model}")
    print(f"mosaic: {MOSAIC}")
    print()

    rows = []
    for label, cls, path, t0, t1 in WINDOWS:
        info = sf.info(str(path))
        sr = info.samplerate
        f0 = int(t0 * sr)
        n = min(int((t1 - t0) * sr), info.frames - f0)
        x, _ = sf.read(str(path), start=f0, frames=n, dtype="float32", always_2d=True)
        audio_16k = resample_mono16k(x, sr)
        clip = OUT / f"{label.replace(':', '')}.wav"
        write_wav16(clip, audio_16k)
        dur = t1 - t0

        result = mlx_whisper.transcribe(
            str(clip),
            path_or_hf_repo=args.model,
            verbose=False,
            language="en",
            condition_on_previous_text=False,
            no_speech_threshold=None,
        )
        dec = decode_metrics(result, dur)

        det = {"score_median": float("nan"), "score_max": float("nan"),
               "section_frac": float("nan"), "mod_median": float("nan")}
        if not args.skip_detector:
            print(f"detector {label}...", flush=True)
            det = detector_score(path, t0, t1)

        snippet = dec["text"][:72].replace("\n", " ")
        rows.append((label, cls, det, dec, snippet))
        print(
            f"{label:18s} {cls:11s}  voice={det['score_median']:.3f}  "
            f"prior={dec['prior']:.3f}  no_sp={dec['no_speech']:.2f}  "
            f"logp={dec['avg_logprob']:+.2f}  wps={dec['wps']:.2f}  {snippet!r}",
            flush=True,
        )

    print()
    hdr = (f"{'label':18s} {'class':11s} {'voice':>6s} {'sect%':>6s} "
           f"{'prior':>6s} {'no_sp':>6s} {'logp':>6s} {'wps':>5s}  text")
    print(hdr)
    print("-" * 110)
    by_cls = {}
    for label, cls, det, dec, snippet in rows:
        print(
            f"{label:18s} {cls:11s} {det['score_median']:6.3f} "
            f"{100.0 * det['section_frac']:5.0f}% "
            f"{dec['prior']:6.3f} {dec['no_speech']:6.2f} "
            f"{dec['avg_logprob']:+6.2f} {dec['wps']:5.2f}  {snippet}"
        )
        by_cls.setdefault(cls, []).append((det, dec))

    print()
    print("class medians:")
    for cls, items in by_cls.items():
        voice = float(np.nanmedian([d["score_median"] for d, _ in items]))
        prior = float(np.median([c["prior"] for _, c in items]))
        nosp = float(np.median([c["no_speech"] for _, c in items]))
        logp = float(np.median([c["avg_logprob"] for _, c in items]))
        print(f"  {cls:11s}  voiceScore={voice:.3f}  decodePrior={prior:.3f}  "
              f"no_speech={nosp:.2f}  avg_logprob={logp:+.2f}")

    speech_prior = [dec["prior"] for _, cls, _, dec, _ in rows if cls == "speech"]
    music_prior = [dec["prior"] for _, cls, _, dec, _ in rows if cls == "music"]
    if speech_prior and music_prior:
        gap = float(np.median(speech_prior) - np.median(music_prior))
        print()
        print(f"speech−music decodePrior gap: {gap:+.3f}  "
              f"(need a large positive gap; ≤0 means lyrics light up chorus)")
        chorus_texts = [snip for _, cls, _, _, snip in rows if cls == "music" and snip]
        if chorus_texts:
            print("chorus transcripts (the landmine):")
            for _, cls, _, dec, snip in rows:
                if cls == "music":
                    print(f"  {snip!r}")


if __name__ == "__main__":
    main()
