#!/usr/bin/env python3
"""Compile & run offline C++ unit tests for HermiteInterpolator + CustomControllerCodec,
generate 30 Hz -> 250 Hz comparison metrics (Raw vs Cubic vs Quintic), and render a
dependency-free SVG comparison chart."""

from __future__ import annotations

import csv
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

import numpy as np


def render_svg_chart(
    t: np.ndarray,
    raw_q: np.ndarray,
    cubic_q: np.ndarray,
    cubic_dq: np.ndarray,
    cubic_ddq: np.ndarray,
    quintic_q: np.ndarray,
    quintic_dq: np.ndarray,
    quintic_ddq: np.ndarray,
    out_svg: Path,
) -> None:
    """Render a clean 3-panel SVG chart (q, dq, ddq) without needing matplotlib."""
    w, h = 980, 760
    pad_l, pad_r, pad_t = 76, 30, 48
    panel_h = 195
    panel_gap = 42
    plot_w = w - pad_l - pad_r

    t_min, t_max = float(t[0]), float(t[-1])

    def map_x(val: float) -> float:
        return pad_l + (val - t_min) / max(1e-6, t_max - t_min) * plot_w

    def polyline(xs: np.ndarray, ys: np.ndarray, y0: float, y_min: float, y_max: float) -> str:
        span = max(1e-6, y_max - y_min)
        pts = []
        for x, y in zip(xs, ys):
            px = map_x(float(x))
            py = y0 + panel_h - (float(y) - y_min) / span * panel_h
            pts.append(f"{px:.1f},{py:.1f}")
        return " ".join(pts)

    raw_dq = np.gradient(raw_q, t)
    raw_ddq = np.gradient(raw_dq, t)
    # Clamp display of raw numerical spikes so Hermite curves stay clearly legible.
    raw_dq_disp = np.clip(raw_dq, -6.0, 6.0)
    raw_ddq_disp = np.clip(raw_ddq, -25.0, 25.0)

    panels = [
        (
            "Position q_ref (rad): 30 Hz Raw Step/Sine vs 250 Hz Cubic & Quintic Hermite",
            -1.2,
            1.2,
            [
                (raw_q, "#9aa0a6", "1.4", "4,3", "Raw 30 Hz ZOH"),
                (cubic_q, "#1a73e8", "2.0", "", "Cubic Hermite (C1)"),
                (quintic_q, "#d93025", "2.0", "", "Quintic Hermite (C2)"),
            ],
        ),
        (
            "Velocity dq_ref (rad/s): Smooth Tracking & Packet-Loss Braking (t >= 2.65 s)",
            -6.0,
            6.0,
            [
                (raw_dq_disp, "#c5c9ce", "1.1", "3,3", "Raw diff (clipped +/-6)"),
                (cubic_dq, "#1a73e8", "1.8", "", "Cubic dq"),
                (quintic_dq, "#d93025", "1.8", "", "Quintic dq"),
            ],
        ),
        (
            "Acceleration ddq_ref (rad/s^2): C1 Jumps vs C2 Continuous Quintic",
            -22.0,
            22.0,
            [
                (raw_ddq_disp, "#dadce0", "1.0", "2,3", "Raw diff2 (clipped +/-22)"),
                (cubic_ddq, "#1a73e8", "1.6", "", "Cubic ddq"),
                (quintic_ddq, "#d93025", "1.8", "", "Quintic ddq"),
            ],
        ),
    ]

    svg = [
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{w}" height="{h}" viewBox="0 0 {w} {h}">',
        '<rect width="100%" height="100%" fill="#ffffff"/>',
        '<style>text{font-family:Segoe UI,Arial,sans-serif;fill:#202124;}</style>',
        f'<text x="{pad_l}" y="26" font-size="16" font-weight="600">'
        "Zenith Arm A4 Offline Comparison: 30 Hz Jittered Targets + Packet Loss -> 250 Hz Hermite"
        "</text>",
    ]

    x_loss = map_x(2.65)
    x_step = map_x(1.20)
    for idx, (title, ymin, ymax, series) in enumerate(panels):
        y0 = pad_t + idx * (panel_h + panel_gap)
        svg.append(f'<text x="{pad_l}" y="{y0 - 8}" font-size="12" font-weight="600">{title}</text>')
        svg.append(
            f'<rect x="{pad_l}" y="{y0}" width="{plot_w}" height="{panel_h}" '
            f'fill="#fafafa" stroke="#dadce0" stroke-width="1"/>'
        )
        # Highlight packet loss region
        svg.append(
            f'<rect x="{x_loss:.1f}" y="{y0}" width="{map_x(t_max) - x_loss:.1f}" height="{panel_h}" '
            f'fill="#fce8e6" opacity="0.55"/>'
        )
        svg.append(
            f'<line x1="{x_step:.1f}" y1="{y0}" x2="{x_step:.1f}" y2="{y0 + panel_h}" '
            f'stroke="#f9ab00" stroke-dasharray="4,4" stroke-width="1"/>'
        )
        # Horizontal zero line and ticks
        for frac, yval in [(0.0, ymax), (0.5, 0.5 * (ymin + ymax)), (1.0, ymin)]:
            py = y0 + frac * panel_h
            stroke = "#bdc1c6" if abs(yval) < 1e-6 else "#eceff1"
            svg.append(f'<line x1="{pad_l}" y1="{py:.1f}" x2="{pad_l + plot_w}" y2="{py:.1f}" stroke="{stroke}"/>')
            svg.append(f'<text x="{pad_l - 8}" y="{py + 4:.1f}" font-size="10" text-anchor="end">{yval:.1f}</text>')

        for vals, color, sw, dash, _ in series:
            dash_attr = f' stroke-dasharray="{dash}"' if dash else ""
            svg.append(
                f'<polyline fill="none" stroke="{color}" stroke-width="{sw}"{dash_attr} '
                f'points="{polyline(t, vals, y0, ymin, ymax)}"/>'
            )

        # Legend in top-right of panel 0
        if idx == 0:
            lx = pad_l + plot_w - 220
            for j, (_, color, sw, dash, label) in enumerate(series):
                ly = y0 + 16 + j * 16
                dash_attr = f' stroke-dasharray="{dash}"' if dash else ""
                svg.append(
                    f'<line x1="{lx}" y1="{ly}" x2="{lx + 22}" y2="{ly}" '
                    f'stroke="{color}" stroke-width="{sw}"{dash_attr}/>'
                )
                svg.append(f'<text x="{lx + 28}" y="{ly + 4}" font-size="11">{label}</text>')
            svg.append(f'<text x="{x_loss + 4:.1f}" y="{y0 + panel_h - 8}" font-size="10" fill="#c5221f">Packet Loss (t&gt;=2.65s)</text>')
            svg.append(f'<text x="{x_step + 4:.1f}" y="{y0 + panel_h - 8}" font-size="10" fill="#b06000">Step (t=1.2s)</text>')

    # X axis ticks
    y_bot = pad_t + 2 * (panel_h + panel_gap) + panel_h
    for tv in np.arange(0.0, t_max + 0.01, 0.5):
        px = map_x(float(tv))
        svg.append(f'<text x="{px:.1f}" y="{y_bot + 16}" font-size="10" text-anchor="middle">{tv:.1f} s</text>')

    svg.append("</svg>\n")
    out_svg.write_text("\n".join(svg), encoding="utf-8")


def main() -> None:
    script_dir = Path(__file__).resolve().parent
    algo_dir = script_dir.parents[1] / "Users" / "algo"
    cpp_src = script_dir / "test_hermite_and_codec.cpp"

    gxx = shutil.which("g++")
    if not gxx:
        raise RuntimeError("g++ not found on PATH")
    gxx_dir = str(Path(gxx).parent)
    env = os.environ.copy()
    env["PATH"] = gxx_dir + os.pathsep + env.get("PATH", "")

    with tempfile.TemporaryDirectory(prefix="zenith-hermite-test-", ignore_cleanup_errors=True) as tmp:
        tmp_dir = Path(tmp)
        exe_path = tmp_dir / "test_hermite_and_codec.exe"
        subprocess.run(
            [
                gxx,
                "-std=c++20",
                "-O2",
                "-Wall",
                "-Wextra",
                "-Werror",
                f"-I{algo_dir}",
                str(cpp_src),
                "-o",
                str(exe_path),
            ],
            check=True,
            env=env,
        )

        # 1. Run unit tests
        subprocess.run([str(exe_path)], check=True, env=env)

        # 2. Dump simulation CSV
        csv_path = tmp_dir / "hermite_sim.csv"
        subprocess.run([str(exe_path), "--dump-csv", str(csv_path)], check=True, env=env)

        rows = list(csv.DictReader(csv_path.open("r", encoding="utf-8")))
        t = np.array([float(r["t"]) for r in rows])
        raw_q = np.array([float(r["raw_q"]) for r in rows])
        cubic_q = np.array([float(r["cubic_q"]) for r in rows])
        cubic_dq = np.array([float(r["cubic_dq"]) for r in rows])
        cubic_ddq = np.array([float(r["cubic_ddq"]) for r in rows])
        quintic_q = np.array([float(r["quintic_q"]) for r in rows])
        quintic_dq = np.array([float(r["quintic_dq"]) for r in rows])
        quintic_ddq = np.array([float(r["quintic_ddq"]) for r in rows])

        dt = 0.004
        raw_dq = np.diff(raw_q) / dt
        raw_ddq = np.diff(raw_dq) / dt
        cubic_jerk = np.diff(cubic_ddq) / dt
        quintic_jerk = np.diff(quintic_ddq) / dt

        print("\n=== 30 Hz -> 250 Hz Simulation Metrics ===")
        print(f"Raw ZOH     : max|dq|={np.max(np.abs(raw_dq)):8.2f} rad/s, max|ddq|={np.max(np.abs(raw_ddq)):10.2f} rad/s^2")
        print(
            f"Cubic   (C1): max|dq|={np.max(np.abs(cubic_dq)):8.2f} rad/s, "
            f"max|ddq|={np.max(np.abs(cubic_ddq)):10.2f} rad/s^2, "
            f"rms(jerk)={np.sqrt(np.mean(cubic_jerk**2)):8.2f} rad/s^3"
        )
        print(
            f"Quintic (C2): max|dq|={np.max(np.abs(quintic_dq)):8.2f} rad/s, "
            f"max|ddq|={np.max(np.abs(quintic_ddq)):10.2f} rad/s^2, "
            f"rms(jerk)={np.sqrt(np.mean(quintic_jerk**2)):8.2f} rad/s^3"
        )

        # Check final velocity after packet loss
        print(
            f"Post-loss (t=3.4s): cubic_dq={cubic_dq[-1]:.5f} rad/s, quintic_dq={quintic_dq[-1]:.5f} rad/s"
        )

        out_svg = script_dir / "hermite_comparison.svg"
        render_svg_chart(
            t, raw_q, cubic_q, cubic_dq, cubic_ddq, quintic_q, quintic_dq, quintic_ddq, out_svg
        )
        print(f"Saved comparison chart: {out_svg}")


if __name__ == "__main__":
    main()
