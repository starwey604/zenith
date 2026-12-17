#!/usr/bin/env python3
"""Offline numerical verification for exported CasADi C gravity kernels.

Cross-checks the compiled C implementation (`compute_gravity_easy`) against:
  1. An independent recursive Newton-Euler (RNEA) static gravity solver in double precision;
  2. Central finite differences of gravitational potential energy dV/dq;
  3. An analytical single-link pendulum test case (tau = +/- m * g * l * cos(theta));
  4. Static symbol scan ensuring zero dynamic memory allocation (no malloc/calloc/realloc/free).
"""

from __future__ import annotations

import ctypes as ct
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

import numpy as np

from export_gravity import ParsedUrdf, export_dynamics, parse_urdf, rpy_to_rot_np


def axis_angle_rot_np(axis: tuple[float, float, float], angle: float) -> np.ndarray:
    ux, uy, uz = axis
    c, s = np.cos(angle), np.sin(angle)
    oc = 1.0 - c
    return np.array(
        [
            [c + ux * ux * oc, ux * uy * oc - uz * s, ux * uz * oc + uy * s],
            [uy * ux * oc + uz * s, c + uy * uy * oc, uy * uz * oc - ux * s],
            [uz * ux * oc - uy * s, uz * uy * oc + ux * s, c + uz * uz * oc],
        ],
        dtype=np.float64,
    )


def compute_link_poses_np(
    parsed: ParsedUrdf,
    base_link: str,
    active_joints: list[str],
    q: np.ndarray,
) -> tuple[dict[str, np.ndarray], dict[str, np.ndarray], dict[str, tuple[np.ndarray, np.ndarray]], list[str]]:
    """Independent double-precision forward kinematics for RNEA and potential energy checks."""
    active_idx = {name: i for i, name in enumerate(active_joints)}
    rot: dict[str, np.ndarray] = {base_link: np.eye(3, dtype=np.float64)}
    pos: dict[str, np.ndarray] = {base_link: np.zeros(3, dtype=np.float64)}
    joint_axes_base: dict[str, tuple[np.ndarray, np.ndarray]] = {}
    included_links: list[str] = []

    def dfs(parent: str, on_active: bool) -> None:
        for j in parsed.children_by_parent.get(parent, []):
            is_active = j.name in active_idx
            is_fixed = j.joint_type == "fixed"
            if not is_active and not (is_fixed and on_active):
                continue
            r_p = rot[parent]
            p_p = pos[parent]
            p_c = p_p + r_p @ np.array(j.xyz, dtype=np.float64)
            r_jf = r_p @ rpy_to_rot_np(j.rpy)
            if is_active:
                qi = float(q[active_idx[j.name]])
                r_c = r_jf @ axis_angle_rot_np(j.axis, qi)
                axis_base = r_jf @ np.array(j.axis, dtype=np.float64)
                joint_axes_base[j.name] = (p_c, axis_base)
            else:
                r_c = r_jf
            rot[j.child] = r_c
            pos[j.child] = p_c
            child_active = on_active or is_active
            if child_active:
                included_links.append(j.child)
            dfs(j.child, child_active)

    dfs(base_link, False)
    return pos, rot, joint_axes_base, included_links


def rnea_static_gravity_np(
    parsed: ParsedUrdf,
    base_link: str,
    active_joints: list[str],
    q: np.ndarray,
    g_base: np.ndarray,
) -> np.ndarray:
    """Independent static torque computation via cross-product summation (equivalent to RNEA at v=a=0).

    For each joint i with origin p_i and unit axis u_i (in base_link frame):
    Each downstream link k exerts gravity force F_k = m_k * g_base at p_com_k.
    Torque produced by gravity on joint i is dot(u_i, (p_com_k - p_i) x F_k).
    Therefore actuator torque required to balance gravity is:
        tau_i = -sum_{k in subtree(i)} dot(u_i, (p_com_k - p_i) x (m_k * g_base)).
    """
    pos, rot, joint_axes_base, _ = compute_link_poses_np(parsed, base_link, active_joints, q)

    def subtree_links(root_link: str) -> list[str]:
        out = [root_link]
        for j in parsed.children_by_parent.get(root_link, []):
            if j.name in active_joints or j.joint_type == "fixed":
                out.extend(subtree_links(j.child))
        return out

    tau = np.zeros(len(active_joints), dtype=np.float64)
    for i, jname in enumerate(active_joints):
        p_i, u_i = joint_axes_base[jname]
        child_link = parsed.joints[jname].child
        moment = np.zeros(3, dtype=np.float64)
        for lname in subtree_links(child_link):
            inert = parsed.links.get(lname)
            if inert is None or inert.mass <= 0.0:
                continue
            p_com = pos[lname] + rot[lname] @ np.array(inert.com_xyz, dtype=np.float64)
            f_grav = inert.mass * g_base
            moment += np.cross(p_com - p_i, f_grav)
        tau[i] = -float(np.dot(u_i, moment))
    return tau


def potential_energy_fd_np(
    parsed: ParsedUrdf,
    base_link: str,
    active_joints: list[str],
    q: np.ndarray,
    g_base: np.ndarray,
    eps: float = 1e-6,
) -> np.ndarray:
    """Independent central finite-difference gradient of gravitational potential energy V(q)."""

    def potential(qv: np.ndarray) -> float:
        pos, rot, _, links = compute_link_poses_np(parsed, base_link, active_joints, qv)
        v = 0.0
        for lname in links:
            inert = parsed.links.get(lname)
            if inert is None or inert.mass <= 0.0:
                continue
            p_com = pos[lname] + rot[lname] @ np.array(inert.com_xyz, dtype=np.float64)
            v -= inert.mass * float(np.dot(g_base, p_com))
        return v

    grad = np.zeros(len(active_joints), dtype=np.float64)
    for i in range(len(active_joints)):
        dq = np.zeros_like(q)
        dq[i] = eps
        grad[i] = (potential(q + dq) - potential(q - dq)) / (2.0 * eps)
    return grad


def compile_c_wrapper(c_path: Path, h_path: Path, build_dir: Path, nq: int) -> ct.CDLL:
    """Compile generated CasADi C file + thin easy-wrapper into a native shared library."""
    wrapper_c = build_dir / "wrapper.c"
    wrapper_c.write_text(
        f'#include "{h_path.name}"\n'
        f"__declspec(dllexport) int call_gravity(const float *q, const float *g, float *tau) {{\n"
        f"    return compute_gravity_easy(q, g, tau);\n"
        f"}}\n"
        f"__declspec(dllexport) int call_fk(const float *q, float *ee) {{\n"
        f"    return compute_fk_easy(q, ee);\n"
        f"}}\n",
        encoding="utf-8",
    )

    gcc_path = shutil.which("gcc")
    if not gcc_path:
        raise RuntimeError("gcc not found on PATH")
    gcc_dir = str(Path(gcc_path).parent)
    env = os.environ.copy()
    env["PATH"] = gcc_dir + os.pathsep + env.get("PATH", "")

    # Verify zero heap allocation symbols in the compiled CasADi object file.
    obj_path = build_dir / f"{c_path.stem}.o"
    subprocess.run(
        [
            gcc_path,
            "-O2",
            "-fsingle-precision-constant",
            "-Wno-unused-parameter",
            "-Wno-unused-variable",
            "-c",
            str(c_path),
            "-o",
            str(obj_path),
        ],
        check=True,
        env=env,
    )
    nm_path = shutil.which("nm", path=env["PATH"]) or "nm"
    nm_out = subprocess.check_output([nm_path, "-u", str(obj_path)], text=True, env=env)
    forbidden = [sym for sym in ("malloc", "calloc", "realloc", "free") if sym in nm_out]
    if forbidden:
        raise AssertionError(f"Generated C object references forbidden heap symbols: {forbidden}")

    dll_path = build_dir / f"{c_path.stem}.dll"
    subprocess.run(
        [
            gcc_path,
            "-shared",
            "-O2",
            "-fsingle-precision-constant",
            "-Wno-unused-parameter",
            "-Wno-unused-variable",
            f"-I{h_path.parent}",
            str(c_path),
            str(wrapper_c),
            "-o",
            str(dll_path),
            "-lm",
        ],
        check=True,
        env=env,
    )
    if hasattr(os, "add_dll_directory"):
        os.add_dll_directory(gcc_dir)
    lib = ct.CDLL(str(dll_path))
    f_ptr = ct.POINTER(ct.c_float)
    lib.call_gravity.argtypes = [f_ptr, f_ptr, f_ptr]
    lib.call_gravity.restype = ct.c_int
    lib.call_fk.argtypes = [f_ptr, f_ptr]
    lib.call_fk.restype = ct.c_int
    return lib


def verify_single_link_analytical(work_dir: Path) -> None:
    """Verify exact sign and magnitude against analytical tau = +m * g * l * cos(theta)."""
    mass = 2.0
    length = 0.35
    g0 = 9.80665
    urdf_text = f"""<?xml version="1.0"?>
<robot name="single_pendulum">
  <link name="base_link"/>
  <link name="arm_link">
    <inertial>
      <origin xyz="{length} 0 0" rpy="0 0 0"/>
      <mass value="{mass}"/>
      <inertia ixx="1e-3" ixy="0" ixz="0" iyy="1e-3" iyz="0" izz="1e-3"/>
    </inertial>
  </link>
  <joint name="joint_1" type="revolute">
    <parent link="base_link"/>
    <child link="arm_link"/>
    <origin xyz="0 0 0" rpy="0 0 0"/>
    <!-- Rotating +theta about -Y lifts +X upward: z = +l * sin(theta), so tau = +m*g*l*cos(theta) -->
    <axis xyz="0 -1 0"/>
    <limit lower="-3.14" upper="3.14" effort="50" velocity="8"/>
  </joint>
</robot>
"""
    urdf_file = work_dir / "single_link.urdf"
    urdf_file.write_text(urdf_text, encoding="utf-8")
    c_path, h_path = export_dynamics(
        urdf_path=urdf_file,
        base_link="base_link",
        active_joint_names=["joint_1"],
        ee_link="arm_link",
        output_dir=work_dir / "single_gen",
        name="casadi_single_test",
    )
    lib = compile_c_wrapper(c_path, h_path, work_dir / "single_gen", nq=1)
    g_arr = (ct.c_float * 3)(0.0, 0.0, -g0)
    max_err = 0.0
    for theta in [0.0, np.pi / 6, np.pi / 3, np.pi / 2, np.pi, -np.pi / 4]:
        q_arr = (ct.c_float * 1)(float(theta))
        tau_arr = (ct.c_float * 1)()
        assert lib.call_gravity(q_arr, g_arr, tau_arr) == 0
        expected = mass * g0 * length * np.cos(theta)
        err = abs(float(tau_arr[0]) - expected)
        max_err = max(max_err, err)
        assert err < 1e-5, f"Single-link mismatch at theta={theta}: C={tau_arr[0]}, expected={expected}"
    print(f"[PASS] Analytical single-link (m*g*l*cos(theta)) check: max_err={max_err:.3e} N*m")


def main() -> None:
    script_dir = Path(__file__).resolve().parent
    urdf_path = script_dir / "yandy_urdf.urdf"
    algo_dir = script_dir.parents[1] / "Users" / "algo"
    c_path = algo_dir / "casadi_zenith_arm.c"
    h_path = algo_dir / "casadi_zenith_arm.h"
    active_joints = ["joint_1", "joint_2", "joint_3", "joint_4", "joint_5", "joint_6"]
    parsed = parse_urdf(urdf_path)

    with tempfile.TemporaryDirectory(prefix="zenith-arm-verify-", ignore_cleanup_errors=True) as tmp:
        tmp_path = Path(tmp)
        verify_single_link_analytical(tmp_path)

        lib = compile_c_wrapper(c_path, h_path, tmp_path, nq=6)
        print("[PASS] Zero heap-allocation symbols (malloc/calloc/realloc/free) confirmed in casadi_zenith_arm.o")

        g_nom = np.array([0.0, 0.0, -9.80665], dtype=np.float64)
        # Pitch chassis +15 deg, roll chassis -10 deg: rotate world gravity into tilted base frame.
        g_tilt_pitch = rpy_to_rot_np((0.0, np.deg2rad(15.0), 0.0)).T @ g_nom
        g_tilt_roll = rpy_to_rot_np((np.deg2rad(-10.0), 0.0, 0.0)).T @ g_nom
        g_inverted = np.array([0.0, 0.0, +9.80665], dtype=np.float64)

        named_cases: list[tuple[str, list[float], np.ndarray]] = [
            ("Zero pose (q=0)", [0.0, 0.0, 0.0, 0.0, 0.0, 0.0], g_nom),
            ("Horizontal reach", [0.0, 0.2, 2.8, 0.0, 1.57, 0.0], g_nom),
            ("Vertical upright", [0.0, 1.57, 0.0, 0.0, 1.57, 0.0], g_nom),
            ("Folded compact", [0.0, 2.1, 0.3, 0.0, 2.8, 0.0], g_nom),
            ("Yaw rotated 90 deg", [1.57, 0.8, 1.2, 0.5, 1.0, -0.7], g_nom),
            ("Wrist roll 90 deg", [-0.6, 1.0, 1.5, 1.57, 1.2, 1.0], g_nom),
            ("Diagonal general pose", [0.9, 1.2, 2.0, -1.1, 0.6, 0.8], g_nom),
            ("Chassis pitched +15 deg", [0.4, 0.7, 1.6, 0.3, 1.1, -0.5], g_tilt_pitch),
            ("Chassis rolled -10 deg", [-0.8, 1.1, 1.8, -0.7, 0.9, 0.4], g_tilt_roll),
            ("Inverted base (+Z gravity)", [0.2, 0.9, 1.4, 0.6, 1.2, -0.3], g_inverted),
        ]

        print("\n=== Named Pose Verification (N*m) ===")
        max_rnea_err = 0.0
        max_fd_err = 0.0
        max_fk_err = 0.0
        for label, q_list, g_vec in named_cases:
            q_np = np.array(q_list, dtype=np.float64)
            q_c = (ct.c_float * 6)(*q_list)
            g_c = (ct.c_float * 3)(*g_vec.tolist())
            tau_c = (ct.c_float * 6)()
            ee_c = (ct.c_float * 12)()

            assert lib.call_gravity(q_c, g_c, tau_c) == 0
            assert lib.call_fk(q_c, ee_c) == 0

            tau_c_np = np.array([tau_c[i] for i in range(6)], dtype=np.float64)
            tau_rnea = rnea_static_gravity_np(parsed, "base_link", active_joints, q_np, g_vec)
            tau_fd = potential_energy_fd_np(parsed, "base_link", active_joints, q_np, g_vec)

            err_rnea = float(np.max(np.abs(tau_c_np - tau_rnea)))
            err_fd = float(np.max(np.abs(tau_c_np - tau_fd)))
            max_rnea_err = max(max_rnea_err, err_rnea)
            max_fd_err = max(max_fd_err, err_fd)

            pos_ref, rot_ref, _, _ = compute_link_poses_np(parsed, "base_link", active_joints, q_np)
            ee_ref = np.concatenate([pos_ref["gripper_tcp"], rot_ref["gripper_tcp"].reshape(9)])
            ee_c_np = np.array([ee_c[i] for i in range(12)], dtype=np.float64)
            err_fk = float(np.max(np.abs(ee_c_np - ee_ref)))
            max_fk_err = max(max_fk_err, err_fk)

            assert err_rnea < 1e-4, f"{label}: C vs RNEA err={err_rnea}"
            assert err_fd < 1e-4, f"{label}: C vs FD err={err_fd}"
            assert err_fk < 1e-5, f"{label}: FK err={err_fk}"

            tau_str = ", ".join(f"{v:+.4f}" for v in tau_c_np)
            print(f"  {label:<28} tau=[{tau_str}]  err_rnea={err_rnea:.2e}  err_fd={err_fd:.2e}")

        # 200 random poses within joint limits + random tilted gravity vectors.
        rng = np.random.default_rng(2027)
        lowers = np.array([parsed.joints[n].lower for n in active_joints])
        uppers = np.array([parsed.joints[n].upper for n in active_joints])
        rand_max_err = 0.0
        for _ in range(200):
            q_np = rng.uniform(lowers, uppers)
            rpy_g = rng.uniform([-0.5, -0.5, -3.14], [0.5, 0.5, 3.14])
            g_vec = rpy_to_rot_np(tuple(rpy_g.tolist())).T @ g_nom
            q_c = (ct.c_float * 6)(*q_np.tolist())
            g_c = (ct.c_float * 3)(*g_vec.tolist())
            tau_c = (ct.c_float * 6)()
            assert lib.call_gravity(q_c, g_c, tau_c) == 0
            tau_c_np = np.array([tau_c[i] for i in range(6)], dtype=np.float64)
            tau_rnea = rnea_static_gravity_np(parsed, "base_link", active_joints, q_np, g_vec)
            err = float(np.max(np.abs(tau_c_np - tau_rnea)))
            rand_max_err = max(rand_max_err, err)
            assert err < 1e-4, f"Random pose mismatch err={err}"

        print(
            f"\n[PASS] 10 named poses + 200 random poses verified: "
            f"max_rnea_err={max(max_rnea_err, rand_max_err):.3e} N*m, "
            f"max_fd_err={max_fd_err:.3e} N*m, max_fk_err={max_fk_err:.3e}"
        )


if __name__ == "__main__":
    main()
