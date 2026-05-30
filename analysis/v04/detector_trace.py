#!/usr/bin/env python3
"""
Faithful offline port of the AgcLoop voice/dialog detector path
(source/dsp/AgcLoop.h) so we can answer, for any window of a capture:

  - does dialogSectionActive fire here?
  - what is scoreEnv (voice confidence) doing?
  - which gate (mod / speechFrac / centerDom) is holding the score down?

It replicates the detector signal chain exactly: K-weighting, the bp
(200-4000) and det (500-4000) speech bands, the out-of-band sub/hi/hf
measurements on the RAW input, the modulation index, speechFrac, M/S
center-dominance, scoreEnv with applause hold, and the dialog-section
state machine (2 s engage / 20 s release).

It does NOT compute gain — only the detector that decides whether the
dialog floor is allowed to engage. Run on the PRE (pre-plugin) source,
because that is what the detector sees.

Coefficients copied from AgcLoop.h. LTI filters/EMAs run at full sample
rate (scipy lfilter); the sequential state machines run on a 1 ms grid,
which is far finer than the slowest detector input (250-600 ms EMAs).
"""

import argparse
from pathlib import Path

import numpy as np
import soundfile as sf
from scipy import signal


def kweight_sos(sr):
    f0 = 1681.974450955533
    G = 3.999843853973347
    Q = 0.7071752369554196
    K = np.tan(np.pi * f0 / sr)
    Vh = 10 ** (G / 20)
    Vb = Vh ** 0.4996667741545416
    a0 = 1 + K / Q + K * K
    b0 = (Vh + Vb * K / Q + K * K) / a0
    b1 = 2 * (K * K - Vh) / a0
    b2 = (Vh - Vb * K / Q + K * K) / a0
    a1 = 2 * (K * K - 1) / a0
    a2 = (1 - K / Q + K * K) / a0
    sos1 = [b0, b1, b2, 1.0, a1, a2]

    f0 = 38.13547087602444
    Q = 0.5003270373238773
    K = np.tan(np.pi * f0 / sr)
    a0 = 1 + K / Q + K * K
    a1 = 2 * (K * K - 1) / a0
    a2 = (1 - K / Q + K * K) / a0
    sos2 = [1.0 / a0, -2.0 / a0, 1.0 / a0, 1.0, a1, a2]
    return np.array([sos1, sos2])


def ema(x, coef):
    # y[n] = coef*y[n-1] + (1-coef)*x[n]
    return signal.lfilter([1.0 - coef], [1.0, -coef], x)


def onepole_hp(x, coef):
    # hp[n] = coef*(hp[n-1] + x[n] - x[n-1])
    return signal.lfilter([coef, -coef], [1.0, -coef], x)


def onepole_lp(x, coef):
    # y[n] = (1-coef)*x[n] + coef*y[n-1]
    return signal.lfilter([1.0 - coef], [1.0, -coef], x)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("wav")
    ap.add_argument("--report-start", type=float, default=304.0, help="window start (s)")
    ap.add_argument("--report-end", type=float, default=432.0, help="window end (s)")
    ap.add_argument("--proc-start", type=float, default=None,
                    help="start processing here (default: report-start - 120 s, >=0); "
                         "earlier audio warms the slow detector EMAs")
    ap.add_argument("--proc-end", type=float, default=None,
                    help="stop processing here (default: report-end + 8 s)")
    args = ap.parse_args()

    path = Path(args.wav)
    info = sf.info(str(path))
    sr = info.samplerate
    proc_start = args.proc_start if args.proc_start is not None else max(0.0, args.report_start - 120.0)
    proc_end = args.proc_end if args.proc_end is not None else args.report_end + 8.0
    f0 = int(proc_start * sr)
    n_read = min(int(proc_end * sr), info.frames) - f0
    x, _ = sf.read(str(path), start=f0, frames=n_read, dtype="float32", always_2d=True)
    nch = x.shape[1]
    t_off = f0 / sr
    print(f"{path.name}: sr={sr} ch={nch} processed {t_off:.1f}..{t_off + n_read / sr:.1f}s")

    x = x.astype(np.float64)

    # --- coefficients (AgcLoop.h) ---
    msCoef      = np.exp(-1.0 / (sr * 0.600))
    gateMsCoef  = np.exp(-1.0 / (sr * 0.004))
    hpCoef      = np.exp(-2.0 * np.pi * 200.0  / sr)
    lpCoef      = np.exp(-2.0 * np.pi * 4000.0 / sr)
    hpDetCoef   = np.exp(-2.0 * np.pi * 500.0  / sr)
    subLpCoef   = np.exp(-2.0 * np.pi * 80.0   / sr)
    hiHpCoef    = np.exp(-2.0 * np.pi * 5000.0 / sr)
    hfHpCoef    = np.exp(-2.0 * np.pi * 4000.0 / sr)
    bandMsCoef  = np.exp(-1.0 / (sr * 0.250))
    envFastCoef = np.exp(-1.0 / (sr * 0.020))
    modSlowCoef = np.exp(-1.0 / (sr * 0.250))
    modVarCoef  = np.exp(-1.0 / (sr * 0.250))
    modAvgCoef  = np.exp(-1.0 / (sr * 0.300))
    subFracSlowCoef = np.exp(-1.0 / (sr * 1.5))
    hfCrestRelCoef  = np.exp(-1.0 / (sr * 1.0))   # >4k peak release (~1 s)
    hfMeanCoef      = np.exp(-1.0 / (sr * 1.0))   # >4k mean (~1 s)

    # --- K-weighting per channel ---
    sos = kweight_sos(sr)
    k = np.column_stack([signal.sosfilt(sos, x[:, c]) for c in range(nch)])

    # broadband K-weighted ms (slow + gate)
    msInst = np.sum(k * k, axis=1)
    envMs     = ema(msInst, msCoef)
    gateEnvMs = ema(msInst, gateMsCoef)

    # bp band 200-4000 on k (per channel) -> bpMs + M/S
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

    # det band 500-4000 on k -> mod index
    detMonoAbs = np.zeros(len(k))
    for c in range(nch):
        det_c = onepole_lp(onepole_hp(k[:, c], hpDetCoef), lpCoef)
        detMonoAbs += np.abs(det_c)
    envFast    = ema(detMonoAbs, envFastCoef)
    modSlowEnv = ema(envFast, modSlowCoef)
    ac = envFast - modSlowEnv
    modVarAvg = ema(ac * ac, modVarCoef)
    modRms = np.sqrt(np.maximum(modVarAvg, 0.0))
    modIndex = modRms / np.maximum(modSlowEnv, 1e-9)
    modAvg = ema(modIndex, modAvgCoef)

    # out-of-band on RAW input
    subMsInst = np.zeros(len(x))
    hiMsInst  = np.zeros(len(x))
    for c in range(nch):
        subMsInst += onepole_lp(x[:, c], subLpCoef) ** 2
        hiMsInst  += onepole_hp(x[:, c], hiHpCoef) ** 2
    subMs = ema(subMsInst, bandMsCoef)
    hiMs  = ema(hiMsInst,  bandMsCoef)

    # --- harmonicity gate inputs (v0.8.5) ---
    # HF (>4 kHz) consonant-burst crest: fast env of |sum hf|, then a 1 s mean.
    # (Instant-attack/1 s-release peak runs sequentially in the loop below.)
    hfAbs = np.zeros(len(x))
    for c in range(nch):
        hfAbs += np.abs(onepole_hp(x[:, c], hfHpCoef))
    hfEnvFast = ema(hfAbs, envFastCoef)
    hfMeanEnv = ema(hfEnvFast, hfMeanCoef)
    # Spectral flatness (500-4k), per STFT frame, EMA ~1.5 s, mapped to samples.
    # Matches source/dsp/SpectralFlatness.h (2048 Hann, 50% overlap).
    fF, tF, ZF = signal.stft(x.mean(axis=1), fs=sr, nperseg=2048, noverlap=1024)
    PbF = np.abs(ZF[(fF >= 500) & (fF <= 4000), :]) ** 2 + 1e-20
    flatFrame = np.exp(np.mean(np.log(PbF), axis=0)) / np.mean(PbF, axis=0)
    flatEma   = ema(flatFrame, np.exp(-(1024.0 / sr) / 1.5))
    flatness  = np.interp(np.arange(len(x)) / sr, tF, flatEma)

    subFracInst = subMs / np.maximum(subMs + bpMs + hiMs, 1e-12)
    subFracSlow = ema(subFracInst, subFracSlowCoef)

    lufs     = -0.691 + 10.0 * np.log10(np.maximum(envMs, 1e-12))
    gateLufsArr = -0.691 + 10.0 * np.log10(np.maximum(gateEnvMs, 1e-12))

    # --- decimate to 1 ms grid for the sequential state machines ---
    step = max(1, int(round(sr * 0.001)))
    step_s = step / sr
    idx = np.arange(0, len(x), step)

    gL   = gateLufsArr[idx]
    sFr  = subFracSlow[idx]
    mAvg = modAvg[idx]
    bpD, subD, hiD = bpMs[idx], subMs[idx], hiMs[idx]
    MbpD, SbpD = MbpMs[idx], SbpMs[idx]
    luD = lufs[idx]
    flatD, hfEnvD, hfMeanD = flatness[idx], hfEnvFast[idx], hfMeanEnv[idx]

    musicCtxCoefS  = np.exp(-step_s / 30.0)
    scoreRelCoefS  = np.exp(-step_s / 1.5)
    hfPeakRelS     = np.exp(-step_s / 1.0)
    harmGateCoefS  = np.exp(-step_s / 0.4)

    GATE_LUFS, GATE_HYST = -45.0, 3.0
    holdSteps = int(0.250 / step_s)
    secEngageSteps  = int(2.0  / step_s)
    secReleaseSteps = int(20.0 / step_s)

    gated = False; gatedSteps = 0
    collapsed = False
    musicCtx = 0.0
    modActive = False; modAboveSteps = 0
    scoreEnv = 0.0
    section = False; secEngage = 0; secDecay = 0
    hfPeak = 1e-6; harmGate = 1.0

    n = len(idx)
    out_section = np.zeros(n, bool)
    out_score   = np.zeros(n)
    out_sf      = np.zeros(n)
    out_cd      = np.zeros(n)
    out_gate    = np.zeros(n)

    for i in range(n):
        # HF peak follower (instant attack, ~1 s release) — runs every sample
        # in the plugin, independent of the gate, so the crest stays warm.
        hfPeak = hfEnvD[i] if hfEnvD[i] > hfPeak else hfPeakRelS * hfPeak
        gl = gL[i]
        if gated:
            if gatedSteps < holdSteps: gatedSteps += 1
            elif gl > GATE_LUFS + GATE_HYST: gated = False
        else:
            if gl < GATE_LUFS: gated = True; gatedSteps = 0

        if collapsed:
            if sFr[i] < 0.55: collapsed = False
        else:
            if sFr[i] > 0.75: collapsed = True

        if not gated and not collapsed:
            speechFrac = bpD[i] / max(bpD[i] + subD[i] + hiD[i], 1e-12)
            looksMusic = mAvg[i] < 0.20
            musicCtx = musicCtxCoefS * musicCtx + (1 - musicCtxCoefS) * (1.0 if looksMusic else 0.0)

            bedPresent = np.clip((0.88 - speechFrac) / (0.88 - 0.78), 0.0, 1.0)
            engageHoldSteps = int((0.5 + 12.0 * musicCtx * bedPresent) / step_s)
            if modActive:
                if mAvg[i] < 0.28: modActive = False; modAboveSteps = 0
            else:
                if mAvg[i] > 0.35:
                    if modAboveSteps < engageHoldSteps: modAboveSteps += 1
                    else: modActive = True
                else:
                    modAboveSteps = 0

            modFloor = 0.28 if modActive else 0.35
            modNorm = np.clip((mAvg[i] - modFloor) / (0.45 - modFloor), 0.0, 1.0) if modActive else 0.0

            musicGate = np.clip((speechFrac - 0.55) / (0.75 - 0.55), 0.0, 1.0)
            centerDom = MbpD[i] / max(MbpD[i] + SbpD[i], 1e-12)
            centerGate = np.clip((centerDom - 0.85) / (0.95 - 0.85), 0.0, 1.0)
            centerWeight = 0.5 + 0.5 * centerGate

            # Harmonicity gate (v0.8.5): flatness + HF-crest, max() so each
            # covers the other's blind spot; suppresses solo tonal instruments.
            hfCrest   = hfPeak / max(hfMeanD[i], 1e-12)
            flatGate  = np.clip((flatD[i] - 0.025) / (0.050 - 0.025), 0.0, 1.0)
            crestGate = np.clip((hfCrest - 1.8) / (2.8 - 1.8), 0.0, 1.0)
            harmGate  = harmGateCoefS * harmGate + (1 - harmGateCoefS) * max(flatGate, crestGate)

            rawScore = modNorm * musicGate * centerWeight * harmGate
            hiFrac = hiD[i] / max(bpD[i] + subD[i] + hiD[i], 1e-12)
            applauseLike = (speechFrac < 0.45) and (hiFrac > 0.30)

            if rawScore >= scoreEnv: scoreEnv = rawScore
            elif applauseLike: pass
            else: scoreEnv = scoreRelCoefS * scoreEnv + (1 - scoreRelCoefS) * rawScore

            if section:
                bandOnset = (speechFrac < 0.78) and (luD[i] > -25.0)
                relHold = int(0.75 / step_s) if bandOnset else secReleaseSteps
                if scoreEnv >= 0.25 and not bandOnset: secDecay = 0
                else:
                    secDecay += 1
                    if secDecay >= relHold: section = False; secDecay = 0
            else:
                if scoreEnv >= 0.55:
                    secEngage += 1
                    if secEngage >= secEngageSteps: section = True; secEngage = 0; secDecay = 0
                else:
                    secEngage = 0

            out_sf[i] = speechFrac
            out_cd[i] = centerDom

        out_section[i] = section
        out_score[i] = scoreEnv
        out_gate[i] = harmGate

    # --- report window ---
    t = t_off + idx / sr
    w = (t >= args.report_start) & (t <= args.report_end)
    tw = t[w]
    sec = out_section[w]
    sc = out_score[w]

    print(f"\n=== window {args.report_start:.0f}-{args.report_end:.0f}s "
          f"({args.report_start/60:.2f}-{args.report_end/60:.2f} min) ===")
    frac = 100.0 * np.mean(sec)
    print(f"dialogSectionActive: {frac:.1f}% of window")
    if sec.any():
        first = tw[np.argmax(sec)]
        print(f"  first engages at t={first:.1f}s ({first/60:.2f} min)")
    else:
        print("  NEVER engages in this window")
    print(f"scoreEnv: median={np.median(sc):.3f}  max={np.max(sc):.3f}  "
          f"(engage threshold 0.55, voice-active 0.30)")
    sfw = out_sf[w]; cdw = out_cd[w]; maw = modAvg[idx][w]
    nz = sfw > 0
    if nz.any():
        print(f"speechFrac (ungated): median={np.median(sfw[nz]):.3f}  "
              f"(musicGate opens 0.55->0.75)")
        print(f"centerDom  (ungated): median={np.median(cdw[nz]):.3f}  "
              f"(centerGate 0.85->0.95)")
    print(f"modAvg: median={np.median(maw):.3f}  max={np.max(maw):.3f}  "
          f"(engage 0.35, music ceiling ~0.18)")
    gw = out_gate[w]; flw = flatness[idx][w]
    print(f"harmGate: median={np.median(gw):.3f}  min={np.min(gw):.3f}  "
          f"(flatness median={np.median(flw):.4f}; gate 0 = tonal-instrument suppressed)")

    print("\n timeline (5 s):  t(min)  section  score  gate  speechFrac  centerDom  modAvg  lufs")
    for tt in np.arange(args.report_start, args.report_end, 5.0):
        j = np.argmin(np.abs(t - tt))
        print(f"   {t[j]/60:6.2f}    {'DIAL' if out_section[j] else ' -- ':>4}   "
              f"{out_score[j]:.2f}  {out_gate[j]:.2f}   {out_sf[j]:.3f}      {out_cd[j]:.3f}    "
              f"{modAvg[idx][j]:.3f}  {luD[j]:6.1f}")


if __name__ == "__main__":
    main()
