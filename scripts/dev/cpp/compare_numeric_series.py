"""Compare generic numeric kernels against the Van Deemter reference calculations."""
import argparse
import json
import subprocess
from pathlib import Path

import numpy as np
from scipy.signal import find_peaks, peak_widths
from scipy.sparse import diags
from scipy.sparse.linalg import spsolve


def read_pair(path):
    raw = path.read_bytes()
    text = raw.decode("utf-16" if raw.startswith((b"\xff\xfe", b"\xfe\xff")) else "utf-8-sig")
    values = np.array([[float(v) for v in line.split()] for line in text.splitlines() if line.strip()])
    return {"x": values[:, 0].tolist(), "y": values[:, 1].tolist()}


def reference(pairs):
    prepared = []
    for pair in pairs:
        x, y = np.array(pair["x"]), np.array(pair["y"])
        valid = np.isfinite(x) & np.isfinite(y)
        x, y = x[valid], y[valid]
        order = np.argsort(x, kind="stable")
        x, y = x[order], y[order]
        x, idx = np.unique(x, return_index=True)
        prepared.append((x, y[idx]))
    if len(prepared) == 1:
        x, y = prepared[0]
        baseline = reference_baseline(y)
        final = y - baseline
        return dict(prepared=prepared, baseline=baseline, final=final, peak=reference_peak(x, final))
    grid = np.linspace(max(x[0] for x, _ in prepared), min(x[-1] for x, _ in prepared),
                       min(len(x) for x, _ in prepared))
    aligned = np.array([np.interp(grid, x, y) for x, y in prepared])
    sample, blank = aligned[:3], aligned[3:]
    corrected = sample - blank.mean(axis=0)
    mean = corrected.mean(axis=0)
    baseline = reference_baseline(mean)
    final = corrected - baseline
    final_mean = final.mean(axis=0)
    return dict(prepared=prepared, grid=grid, aligned=aligned, sample_mean=sample.mean(axis=0),
                sample_sd=sample.std(axis=0, ddof=1), blank_mean=blank.mean(axis=0),
                blank_sd=blank.std(axis=0, ddof=1), corrected=corrected, corrected_mean=mean,
                corrected_sd=corrected.std(axis=0, ddof=1), baseline=baseline, final=final,
                final_mean=final_mean, final_sd=final.std(axis=0, ddof=1), peak=reference_peak(grid, final_mean))


def reference_baseline(mean):
    n = len(mean)
    d = diags([1.0, -2.0, 1.0], [0, 1, 2], shape=(n-2, n), format="csc")
    penalty = 1e6 * (d.T @ d)
    weights = np.ones(n)
    for iteration in range(30):
        baseline = spsolve(diags(weights, 0, format="csc") + penalty, weights * mean)
        residual = mean - baseline
        center = np.median(residual)
        scale = 1.4826 * np.median(np.abs(residual - center))
        if scale < 1e-12:
            break
        weights = np.minimum(1, 2.5 / np.maximum(np.abs(residual-center)/scale, 1e-12))
    return baseline


def reference_peak(grid, final_mean):
    n = len(grid)
    diffs = np.diff(final_mean)
    noise = 1.4826 * np.median(np.abs(diffs-np.median(diffs))) / np.sqrt(2)
    if not np.isfinite(noise) or noise <= 0:
        noise = np.std(diffs) / np.sqrt(2)
    noise = max(float(noise), 1e-12)
    candidates = []
    for sign in (1, -1):
        detection = sign * final_mean
        indices, properties = find_peaks(detection, prominence=5*noise, distance=3)
        for i, index in enumerate(indices):
            distance = abs(grid[index] - 1.712)
            if distance <= 0.05:
                candidates.append((distance, sign, index, properties["prominences"][i], detection))
    peak = None
    if candidates:
        _, sign, index, prominence, detection = min(candidates, key=lambda p: p[0])
        widths = peak_widths(detection, [index], rel_height=0.5)
        left, right = np.interp([widths[2][0], widths[3][0]], np.arange(n), grid)
        area_x = np.concatenate(([left], grid[(grid > left) & (grid < right)], [right]))
        area = np.trapezoid(np.interp(area_x, grid, final_mean), area_x)
        peak = dict(x=grid[index], height=final_mean[index], prominence=prominence,
                    left=left, right=right, area=area, sign=sign)
    return peak


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--executable", type=Path, required=True)
    parser.add_argument("files", nargs="+", type=Path, help="One trace or three samples followed by three blanks")
    args = parser.parse_args()
    if len(args.files) not in (1, 6):
        parser.error("Provide one or six files")
    pairs = [read_pair(path) for path in args.files]
    proc = subprocess.run([str(args.executable.resolve()), "--reference"], input=json.dumps({"pairs": pairs}),
                          text=True, capture_output=True, check=True)
    actual = json.loads(proc.stdout)
    expected = reference(pairs)
    for key, value in expected.items():
        if key == "prepared":
            for got, (x, y) in zip(actual[key], value):
                np.testing.assert_allclose(got["x"], x, rtol=0, atol=0)
                np.testing.assert_allclose(got["y"], y, rtol=0, atol=0)
        elif key == "peak":
            if value is None:
                assert actual[key] is None
            else:
                for field in value:
                    np.testing.assert_allclose(actual[key][field], value[field], rtol=1e-5, atol=1e-7)
        else:
            np.testing.assert_allclose(actual[key], value, rtol=1e-5, atol=1e-7)
        print(f"{key}: passed")


if __name__ == "__main__":
    main()
