"""Host-side Python version of the gait algorithm of Hii et al., Sensors 23 (2023), 6489,
step for step. Paper defaults are kept unchanged. Hip and knee angles are left out; they
are not needed for timing.

Used to check ideas (such as pooling short crossings) before the C++ port. It doubles
as a second reference for that port: check_reports.py shows it reproduces the events
in the reference reports (not in this repository).
"""
from dataclasses import dataclass
import numpy as np
from scipy.interpolate import CubicSpline
from scipy.signal import butter, sosfiltfilt

L_SHOULDER, R_SHOULDER, L_HIP, R_HIP = 11, 12, 23, 24
L_KNEE, R_KNEE, L_ANKLE, R_ANKLE, L_FOOT, R_FOOT = 25, 26, 27, 28, 31, 32
REQUIRED = [L_SHOULDER, R_SHOULDER, L_HIP, R_HIP, L_KNEE, R_KNEE, L_ANKLE, R_ANKLE, L_FOOT, R_FOOT]
PAD_LENGTH = 33
SOS = butter(10, 0.1752, output="sos")   # paper mode: tenth order, normalised cutoff 0.1752


@dataclass
class Config:
    landmark_confidence: float = 0.5
    minimum_event_separation_seconds: float = 0.8
    left_heel_strike_fraction: float = 0.35
    right_heel_strike_fraction: float = 0.46
    toe_off_fraction: float = 0.18
    maximum_interpolated_gap_seconds: float = 0.20
    minimum_cycles_per_side: int = 2
    walking_direction: str = "AUTO"       # AUTO, LEFT_TO_RIGHT, RIGHT_TO_LEFT


def spline_fill(values):
    """Fill NaNs with a not-a-knot cubic spline over the sample index. No extrapolation."""
    nan = np.isnan(values)
    if not nan.any():
        return values.copy()
    known = np.flatnonzero(~nan)
    if len(known) < 2 or known[0] != 0 or known[-1] != len(values) - 1:
        raise ValueError("spline interpolation does not extrapolate")
    out = values.copy()
    if len(known) == 2:
        out[nan] = np.interp(np.flatnonzero(nan), known, values[known])
    else:
        out[nan] = CubicSpline(known, values[known])(np.flatnonzero(nan))
    return out


def zero_phase(values):
    return sosfiltfilt(SOS, values, padtype="odd", padlen=PAD_LENGTH)


def select_peaks(signal, threshold, minimum_distance, invert):
    s = -signal if invert else signal
    candidates = [i for i in range(1, len(s) - 1) if s[i] >= threshold and s[i] > s[i - 1] and s[i] >= s[i + 1]]
    selected = []
    for c in sorted(candidates, key=lambda i: -s[i]):      # stable: ties keep index order
        if all(abs(k - c) >= minimum_distance for k in selected):
            selected.append(c)
    return sorted(selected)


def longest_segment(valid_indices, max_gap_frames):
    segments, start, previous = [], valid_indices[0], valid_indices[0]
    for current in valid_indices[1:]:
        if current - previous - 1 > max_gap_frames:
            segments.append((start, previous)); start = current
        previous = current
    segments.append((start, previous))
    return max(segments, key=lambda r: r[1] - r[0] + 1)    # first of the longest


def resolve_direction(mid_hip_x, requested):
    if requested != "AUTO":
        return requested
    lag = max(1, len(mid_hip_x) // 4)
    displacements = np.sort(mid_hip_x[lag:] - mid_hip_x[:-lag])
    median = displacements[len(displacements) // 2]
    return "LEFT_TO_RIGHT" if median > 0.04 else "RIGHT_TO_LEFT" if median < -0.04 else "UNKNOWN"


def _mean(xs):
    return float(np.mean(xs)) if len(xs) else None


def _sd(xs):
    return float(np.std(xs, ddof=1)) if len(xs) >= 2 else None


def asymmetry(left, right):
    if left is None or right is None:
        return None
    mean = (left + right) / 2.0
    return None if abs(mean) < 1e-12 else abs(left - right) / mean * 100.0


def _fail(status, warning, fps=0.0):
    return dict(status=status, warnings=[warning], framesPerSecond=fps, direction="UNKNOWN", events=[], cycles=[], frames=[], summary=None)


def events_and_cycles(signals, seg_idx, seg_t, fps, config=Config()):
    """Event detection and cycle pairing on ready-made left/right foot-hip signals."""
    minimum_distance = max(1, int(round(fps * config.minimum_event_separation_seconds)))

    events = []
    for side, fraction in (("LEFT", config.left_heel_strike_fraction), ("RIGHT", config.right_heel_strike_fraction)):
        s = signals[side]
        maximum, minimum = s.max(), s.min()
        if maximum <= 0.0 or minimum >= 0.0:
            continue
        for local in select_peaks(s, maximum * fraction, minimum_distance, invert=False):
            events.append(dict(frameIndex=int(seg_idx[local]), timestampSeconds=float(seg_t[local]), side=side, type="HEEL_STRIKE", signalPixels=float(s[local])))
        for local in select_peaks(s, abs(minimum) * config.toe_off_fraction, minimum_distance, invert=True):
            events.append(dict(frameIndex=int(seg_idx[local]), timestampSeconds=float(seg_t[local]), side=side, type="TOE_OFF", signalPixels=float(s[local])))
    events.sort(key=lambda e: (e["frameIndex"], e["side"]))

    def of(side, kind):
        return sorted((e for e in events if e["side"] == side and e["type"] == kind), key=lambda e: e["frameIndex"])

    cycles = []
    for side, other in (("LEFT", "RIGHT"), ("RIGHT", "LEFT")):
        hs, to, ohs, oto = of(side, "HEEL_STRIKE"), of(side, "TOE_OFF"), of(other, "HEEL_STRIKE"), of(other, "TOE_OFF")
        count = 0
        for k in range(len(hs) - 1):
            a, b = hs[k], hs[k + 1]
            toe = next((e for e in to if a["frameIndex"] < e["frameIndex"] < b["frameIndex"]), None)
            if toe is None:
                continue
            prev_other = next((e for e in reversed(ohs) if e["frameIndex"] < a["frameIndex"]), None)
            next_other_toe = next((e for e in oto if a["frameIndex"] < e["frameIndex"] < toe["frameIndex"]), None)
            count += 1
            cycles.append(dict(
                cycleIndex=count, side=side,
                heelStrikeSeconds=a["timestampSeconds"], toeOffSeconds=toe["timestampSeconds"], nextHeelStrikeSeconds=b["timestampSeconds"],
                stanceSeconds=toe["timestampSeconds"] - a["timestampSeconds"],
                swingSeconds=b["timestampSeconds"] - toe["timestampSeconds"],
                stepSeconds=None if prev_other is None else a["timestampSeconds"] - prev_other["timestampSeconds"],
                doubleSupportSeconds=None if next_other_toe is None else next_other_toe["timestampSeconds"] - a["timestampSeconds"]))
    cycles.sort(key=lambda c: c["heelStrikeSeconds"])

    def side_summary(side):
        cs = [c for c in cycles if c["side"] == side]
        stance, swing = [c["stanceSeconds"] for c in cs], [c["swingSeconds"] for c in cs]
        return dict(side=side, validCycles=len(cs), meanStanceSeconds=_mean(stance), meanSwingSeconds=_mean(swing),
                    meanStepSeconds=_mean([c["stepSeconds"] for c in cs if c["stepSeconds"] is not None]),
                    meanDoubleSupportSeconds=_mean([c["doubleSupportSeconds"] for c in cs if c["doubleSupportSeconds"] is not None]),
                    stanceStandardDeviation=_sd(stance), swingStandardDeviation=_sd(swing))

    left, right = side_summary("LEFT"), side_summary("RIGHT")
    summary = dict(left=left, right=right,
                   stanceAsymmetryPercent=asymmetry(left["meanStanceSeconds"], right["meanStanceSeconds"]),
                   swingAsymmetryPercent=asymmetry(left["meanSwingSeconds"], right["meanSwingSeconds"]),
                   stepAsymmetryPercent=asymmetry(left["meanStepSeconds"], right["meanStepSeconds"]))
    return events, cycles, summary


def analyze(norm, valid, t, image_width, frame_index=None, config=Config()):
    """norm: (N,33,>=5) normalised landmarks (x, y, z, visibility, presence), NaN where missing.
    valid: (N,) pose present. t: (N,) timestamps in seconds, strictly increasing.
    frame_index: (N,) source frame numbers, default 0..N-1."""
    n = len(valid)
    frame_index = np.arange(n) if frame_index is None else np.asarray(frame_index)
    if n < PAD_LENGTH + 1:
        return _fail("INSUFFICIENT_DATA", "The clip is too short for the paper's tenth-order filter.")
    deltas = np.sort(np.diff(t))
    if deltas[0] <= 0:
        raise ValueError("timestamps must be strictly increasing")
    fps = 1.0 / deltas[len(deltas) // 2]
    max_gap = max(1, int(round(fps * config.maximum_interpolated_gap_seconds)))
    valid_indices = np.flatnonzero(valid)
    if len(valid_indices) < PAD_LENGTH + 1:
        return _fail("INSUFFICIENT_DATA", "Too few frames contain a complete pose.", fps)
    first, last = longest_segment(list(valid_indices), max_gap)
    size = last - first + 1
    if size < PAD_LENGTH + 1:
        return _fail("INSUFFICIENT_DATA", "No continuous pose segment is long enough for filtering.", fps)

    seg = norm[first:last + 1].astype(np.float64)
    seg_t, seg_idx = t[first:last + 1], frame_index[first:last + 1]
    x = {lm: zero_phase(spline_fill(seg[:, lm, 0])) for lm in (L_HIP, R_HIP, L_FOOT, R_FOOT)}
    direction = resolve_direction((x[L_HIP] + x[R_HIP]) / 2.0, config.walking_direction)
    if direction == "UNKNOWN":
        return _fail("AMBIGUOUS_DIRECTION", "Walking direction is ambiguous.", fps)
    sign = 1.0 if direction == "LEFT_TO_RIGHT" else -1.0
    signals = {"LEFT": sign * (x[L_FOOT] - x[L_HIP]) * image_width,
               "RIGHT": sign * (x[R_FOOT] - x[R_HIP]) * image_width}
    events, cycles, summary = events_and_cycles(signals, seg_idx, seg_t, fps, config)
    left, right = summary["left"], summary["right"]
    enough = min(left["validCycles"], right["validCycles"]) >= config.minimum_cycles_per_side
    obs = seg[:, REQUIRED, 3:5][valid[first:last + 1]]
    low_visibility = float(np.mean((obs < config.landmark_confidence).any(axis=-1))) if obs.size else 1.0
    frames = [dict(frameIndex=int(seg_idx[i]), timestampSeconds=float(seg_t[i]),
                   leftSignalPixels=float(signals["LEFT"][i]), rightSignalPixels=float(signals["RIGHT"][i])) for i in range(size)]
    return dict(status="SUCCESS" if enough else "INSUFFICIENT_DATA", warnings=[], framesPerSecond=fps, direction=direction,
                firstAnalyzedFrame=int(seg_idx[0]), lastAnalyzedFrame=int(seg_idx[-1]), analyzedFrames=size,
                interpolatedPoseFrames=int((~valid[first:last + 1]).sum()), lowVisibilityFraction=low_visibility,
                events=events, cycles=cycles, frames=frames, summary=summary)
