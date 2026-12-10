#!/usr/bin/env python3
"""Export heap-free single-precision CasADi C/H gravity & FK kernels from a URDF.

Usage:
    python firmware/scripts/dynamics/export_gravity.py \
        --urdf firmware/scripts/dynamics/yandy_urdf.urdf \
        --joints joint_1 joint_2 joint_3 joint_4 joint_5 joint_6 \
        --ee-link gripper_tcp \
        --output-dir firmware/Users/algo \
        --name casadi_zenith_arm

The generated C code uses `casadi_real = float`, single-precision trig (`sinf`/`cosf`),
stack-only workspaces (zero malloc/free), and exposes:
    int compute_gravity_easy(const float q[NQ], const float g[3], float tau[NTAU]);
    int compute_fk_easy(const float q[NQ], float ee_pos_rot[12]);
"""

from __future__ import annotations

import argparse
import os
import re
import xml.etree.ElementTree as ET
from dataclasses import dataclass, field
from pathlib import Path

import casadi as ca
import numpy as np


@dataclass
class LinkInertial:
    mass: float
    com_xyz: tuple[float, float, float]


@dataclass
class UrdfJoint:
    name: str
    joint_type: str
    parent: str
    child: str
    xyz: tuple[float, float, float]
    rpy: tuple[float, float, float]
    axis: tuple[float, float, float]
    lower: float
    upper: float
    velocity: float
    effort: float


@dataclass
class ParsedUrdf:
    robot_name: str
    links: dict[str, LinkInertial | None] = field(default_factory=dict)
    joints: dict[str, UrdfJoint] = field(default_factory=dict)
    children_by_parent: dict[str, list[UrdfJoint]] = field(default_factory=dict)


def _parse_vec3(raw: str | None, default: tuple[float, float, float]) -> tuple[float, float, float]:
    if not raw:
        return default
    parts = [float(x) for x in raw.strip().split()]
    if len(parts) != 3:
        raise ValueError(f"Expected 3 floats, got: {raw!r}")
    return (parts[0], parts[1], parts[2])


def _parse_float(elem: ET.Element | None, attr: str, default: float) -> float:
    if elem is None or elem.get(attr) is None:
        return default
    return float(elem.get(attr))


def parse_urdf(urdf_path: Path) -> ParsedUrdf:
    tree = ET.parse(urdf_path)
    root = tree.getroot()
    parsed = ParsedUrdf(robot_name=root.get("name", urdf_path.stem))

    for link_el in root.findall("link"):
        name = link_el.attrib["name"]
        inertial_el = link_el.find("inertial")
        if inertial_el is None:
            parsed.links[name] = None
            continue
        mass = _parse_float(inertial_el.find("mass"), "value", 0.0)
        origin_el = inertial_el.find("origin")
        com_xyz = _parse_vec3(origin_el.get("xyz") if origin_el is not None else None, (0.0, 0.0, 0.0))
        parsed.links[name] = LinkInertial(mass=mass, com_xyz=com_xyz)

    for joint_el in root.findall("joint"):
        name = joint_el.attrib["name"]
        jtype = joint_el.attrib["type"]
        parent = joint_el.find("parent").attrib["link"]
        child = joint_el.find("child").attrib["link"]
        origin_el = joint_el.find("origin")
        xyz = _parse_vec3(origin_el.get("xyz") if origin_el is not None else None, (0.0, 0.0, 0.0))
        rpy = _parse_vec3(origin_el.get("rpy") if origin_el is not None else None, (0.0, 0.0, 0.0))
        axis_el = joint_el.find("axis")
        axis_raw = _parse_vec3(axis_el.get("xyz") if axis_el is not None else None, (1.0, 0.0, 0.0))
        axis_norm = float(np.linalg.norm(axis_raw))
        if jtype in ("revolute", "continuous", "prismatic"):
            if axis_norm < 1e-12:
                raise ValueError(f"Joint {name} has zero axis vector")
            axis = (axis_raw[0] / axis_norm, axis_raw[1] / axis_norm, axis_raw[2] / axis_norm)
        else:
            axis = (0.0, 0.0, 0.0)
        limit_el = joint_el.find("limit")
        joint = UrdfJoint(
            name=name,
            joint_type=jtype,
            parent=parent,
            child=child,
            xyz=xyz,
            rpy=rpy,
            axis=axis,
            lower=_parse_float(limit_el, "lower", -3.14159),
            upper=_parse_float(limit_el, "upper", 3.14159),
            velocity=_parse_float(limit_el, "velocity", 8.0),
            effort=_parse_float(limit_el, "effort", 50.0),
        )
        parsed.joints[name] = joint
        parsed.children_by_parent.setdefault(parent, []).append(joint)

    return parsed


def rpy_to_rot_np(rpy: tuple[float, float, float]) -> np.ndarray:
    """URDF fixed-axis XYZ (roll-pitch-yaw) rotation matrix: Rz(yaw) @ Ry(pitch) @ Rx(roll)."""
    r, p, y = rpy
    cr, sr = np.cos(r), np.sin(r)
    cp, sp = np.cos(p), np.sin(p)
    cy, sy = np.cos(y), np.sin(y)
    rx = np.array([[1.0, 0.0, 0.0], [0.0, cr, -sr], [0.0, sr, cr]])
    ry = np.array([[cp, 0.0, sp], [0.0, 1.0, 0.0], [-sp, 0.0, cp]])
    rz = np.array([[cy, -sy, 0.0], [sy, cy, 0.0], [0.0, 0.0, 1.0]])
    return rz @ ry @ rx


def axis_angle_rot_sx(axis: tuple[float, float, float], angle: ca.SX) -> ca.SX:
    """Rodrigues rotation matrix for a unit axis and CasADi SX angle."""
    ux, uy, uz = axis
    c = ca.cos(angle)
    s = ca.sin(angle)
    oc = 1.0 - c
    return ca.vertcat(
        ca.horzcat(c + ux * ux * oc, ux * uy * oc - uz * s, ux * uz * oc + uy * s),
        ca.horzcat(uy * ux * oc + uz * s, c + uy * uy * oc, uy * uz * oc - ux * s),
        ca.horzcat(uz * ux * oc - uy * s, uz * uy * oc + ux * s, c + uz * uz * oc),
    )


def build_symbolic_functions(
    parsed: ParsedUrdf,
    base_link: str,
    active_joint_names: list[str],
    ee_link: str,
    prefix: str,
) -> tuple[ca.Function, ca.Function, list[UrdfJoint], list[str]]:
    """Build symbolic gravity torque tau_g(q, g_base) and FK ee_pos_rot(q) via CasADi."""
    active_index = {name: i for i, name in enumerate(active_joint_names)}
    for name in active_joint_names:
        if name not in parsed.joints:
            raise ValueError(f"Active joint {name!r} not found in URDF")
        if parsed.joints[name].joint_type not in ("revolute", "continuous"):
            raise ValueError(f"Active joint {name!r} is not revolute/continuous")

    nq = len(active_joint_names)
    q = ca.SX.sym("q", nq, 1)
    g_base = ca.SX.sym("g_base", 3, 1)

    # Forward kinematics traversal from base_link, descending through active joints and
    # fixed joints attached to the active chain (ignoring unrelated actuated branches).
    link_rot: dict[str, ca.SX] = {base_link: ca.SX.eye(3)}
    link_pos: dict[str, ca.SX] = {base_link: ca.SX.zeros(3, 1)}
    included_links: list[str] = []

    def dfs(parent_link: str, on_active_subtree: bool) -> None:
        for joint in parsed.children_by_parent.get(parent_link, []):
            is_active = joint.name in active_index
            is_fixed = joint.joint_type == "fixed"
            if not is_active and not (is_fixed and on_active_subtree):
                continue

            r_parent = link_rot[parent_link]
            p_parent = link_pos[parent_link]
            r_origin = ca.DM(rpy_to_rot_np(joint.rpy))
            p_origin = ca.DM(joint.xyz)

            p_child = p_parent + ca.mtimes(r_parent, p_origin)
            r_joint_frame = ca.mtimes(r_parent, r_origin)
            if is_active:
                qi = q[active_index[joint.name]]
                r_child = ca.mtimes(r_joint_frame, axis_angle_rot_sx(joint.axis, qi))
            else:
                r_child = r_joint_frame

            link_rot[joint.child] = r_child
            link_pos[joint.child] = p_child
            child_active = on_active_subtree or is_active
            if child_active:
                included_links.append(joint.child)
            dfs(joint.child, child_active)

    dfs(base_link, False)

    for jname in active_joint_names:
        child = parsed.joints[jname].child
        if child not in link_pos:
            raise ValueError(f"Active joint {jname!r} (child={child!r}) is not reachable from {base_link!r}")

    # Total gravitational potential energy V(q, g_base) = -sum_k m_k * dot(g_base, p_com_k(q)).
    # Generalized gravity torque required from actuators to hold static equilibrium:
    # tau_g(q, g_base) = dV/dq (matches Pinocchio computeGeneralizedGravity).
    potential_energy = ca.SX(0.0)
    for lname in included_links:
        inertial = parsed.links.get(lname)
        if inertial is None or inertial.mass <= 0.0:
            continue
        p_com_base = link_pos[lname] + ca.mtimes(link_rot[lname], ca.DM(inertial.com_xyz))
        potential_energy = potential_energy - inertial.mass * ca.dot(g_base, p_com_base)

    tau_g = ca.gradient(potential_energy, q)
    f_gravity = ca.Function(
        f"{prefix}_gravity",
        [q, g_base],
        [tau_g],
        ["q", "g_base"],
        ["tau_g"],
    )

    if ee_link not in link_pos:
        raise ValueError(f"End-effector link {ee_link!r} not reachable on active chain")
    ee_p = link_pos[ee_link]
    ee_r = link_rot[ee_link]
    # Pack [x, y, z, R00, R01, R02, R10, R11, R12, R20, R21, R22] (row-major 3x3 rotation).
    fk_vec = ca.vertcat(ee_p, ca.reshape(ee_r.T, 9, 1))
    f_fk = ca.Function(
        f"{prefix}_fk",
        [q],
        [fk_vec],
        ["q"],
        ["ee_pos_rot"],
    )

    active_joints = [parsed.joints[n] for n in active_joint_names]
    return f_gravity, f_fk, active_joints, included_links


def _c_float(value: float) -> str:
    lit = f"{value:.6g}"
    if "e" not in lit and "." not in lit:
        lit += ".0"
    return f"{lit}f"


def _rewrite_single_precision(c_text: str) -> str:
    c_text = c_text.replace("#define casadi_real double", "#define casadi_real float")
    c_text = re.sub(r"\b(sin|cos|sqrt|fabs)\(", r"\1f(", c_text)
    return "\n".join(line.rstrip() for line in c_text.splitlines()) + "\n"


def _render_header(
    guard: str,
    prefix: str,
    urdf_name: str,
    active_joints: list[UrdfJoint],
    f_gravity: ca.Function,
    f_fk: ca.Function,
) -> str:
    nq = len(active_joints)
    q_lower = ", ".join(_c_float(j.lower) for j in active_joints)
    q_upper = ", ".join(_c_float(j.upper) for j in active_joints)
    v_max = ", ".join(_c_float(j.velocity) for j in active_joints)

    g_arg, g_res, g_iw, g_w = max(1, f_gravity.sz_arg()), max(1, f_gravity.sz_res()), max(1, f_gravity.sz_iw()), max(1, f_gravity.sz_w())
    fk_arg, fk_res, fk_iw, fk_w = max(1, f_fk.sz_arg()), max(1, f_fk.sz_res()), max(1, f_fk.sz_iw()), max(1, f_fk.sz_w())

    return f"""#ifndef {guard}
#define {guard}

#ifdef __cplusplus
extern "C" {{
#endif

/* Generated offline by firmware/scripts/dynamics/export_gravity.py from {urdf_name}.
 * Single-precision float FPU math, static stack-only buffers, zero dynamic allocation.
 */

#ifndef casadi_real
#define casadi_real float
#endif

#ifndef casadi_int
#define casadi_int long long int
#endif

#define ZENITH_ARM_NQ       {nq}
#define ZENITH_ARM_NTAU     {nq}
#define ZENITH_ARM_FK_SIZE  12

static const float g_zenith_arm_q_lower[ZENITH_ARM_NQ] = {{ {q_lower} }};
static const float g_zenith_arm_q_upper[ZENITH_ARM_NQ] = {{ {q_upper} }};
static const float g_zenith_arm_v_max[ZENITH_ARM_NQ]   = {{ {v_max} }};

int {prefix}_gravity(const casadi_real **arg, casadi_real **res, casadi_int *iw,
                     casadi_real *w, int mem);
int {prefix}_fk(const casadi_real **arg, casadi_real **res, casadi_int *iw,
                casadi_real *w, int mem);

/* Compute generalized gravity torque tau[NQ] (N*m) for joint angles q[NQ] (rad)
 * and base-frame gravity acceleration vector g[3] (m/s^2, nominal [0, 0, -9.80665f]).
 * Returns 0 on success.
 */
static inline int compute_gravity_easy(const float q[ZENITH_ARM_NQ],
                                       const float g[3],
                                       float tau[ZENITH_ARM_NTAU]) {{
    const casadi_real *arg[{g_arg}] = {{ q, g }};
    casadi_real *res[{g_res}] = {{ tau }};
    casadi_int iw[{g_iw}];
    casadi_real w[{g_w}];
    return {prefix}_gravity(arg, res, iw, w, 0);
}}

/* Compute end-effector pose [x, y, z, R00..R22] (row-major 3x3 rotation) in base_link frame. */
static inline int compute_fk_easy(const float q[ZENITH_ARM_NQ],
                                  float ee_pos_rot[ZENITH_ARM_FK_SIZE]) {{
    const casadi_real *arg[{fk_arg}] = {{ q }};
    casadi_real *res[{fk_res}] = {{ ee_pos_rot }};
    casadi_int iw[{fk_iw}];
    casadi_real w[{fk_w}];
    return {prefix}_fk(arg, res, iw, w, 0);
}}

#ifdef __cplusplus
}}
#endif

#endif /* {guard} */
"""


def export_dynamics(
    urdf_path: Path,
    base_link: str,
    active_joint_names: list[str],
    ee_link: str,
    output_dir: Path,
    name: str,
) -> tuple[Path, Path]:
    parsed = parse_urdf(urdf_path)
    f_gravity, f_fk, active_joints, included_links = build_symbolic_functions(
        parsed=parsed,
        base_link=base_link,
        active_joint_names=active_joint_names,
        ee_link=ee_link,
        prefix=name,
    )

    output_dir.mkdir(parents=True, exist_ok=True)
    prev_cwd = os.getcwd()
    try:
        os.chdir(output_dir)
        cg = ca.CodeGenerator(f"{name}.c", {"with_header": False})
        cg.add(f_gravity)
        cg.add(f_fk)
        cg.generate()
    finally:
        os.chdir(prev_cwd)

    c_path = output_dir / f"{name}.c"
    c_path.write_text(_rewrite_single_precision(c_path.read_text(encoding="utf-8")), encoding="utf-8")

    h_path = output_dir / f"{name}.h"
    guard = re.sub(r"[^A-Z0-9]", "_", name.upper()) + "_H"
    h_path.write_text(
        _render_header(guard, name, urdf_path.name, active_joints, f_gravity, f_fk),
        encoding="utf-8",
    )

    total_mass = sum(
        parsed.links[l].mass for l in included_links if parsed.links.get(l) is not None
    )
    print(f"Exported {c_path} ({c_path.stat().st_size} bytes) and {h_path}")
    print(f"Active joints ({len(active_joints)}): {[j.name for j in active_joints]}")
    print(f"Included moving links ({len(included_links)}): {included_links} (total mass={total_mass:.4f} kg)")
    print(
        f"Gravity workspace: arg={f_gravity.sz_arg()} res={f_gravity.sz_res()} "
        f"iw={f_gravity.sz_iw()} w={f_gravity.sz_w()} floats"
    )
    return c_path, h_path


def main() -> None:
    script_dir = Path(__file__).resolve().parent
    default_urdf = script_dir / "yandy_urdf.urdf"
    default_out = script_dir.parents[1] / "Users" / "algo"

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--urdf", type=Path, default=default_urdf)
    parser.add_argument("--base-link", default="base_link")
    parser.add_argument(
        "--joints",
        nargs="+",
        default=["joint_1", "joint_2", "joint_3", "joint_4", "joint_5", "joint_6"],
    )
    parser.add_argument("--ee-link", default="gripper_tcp")
    parser.add_argument("--output-dir", type=Path, default=default_out)
    parser.add_argument("--name", default="casadi_zenith_arm")
    args = parser.parse_args()

    export_dynamics(
        urdf_path=args.urdf.resolve(),
        base_link=args.base_link,
        active_joint_names=args.joints,
        ee_link=args.ee_link,
        output_dir=args.output_dir.resolve(),
        name=args.name,
    )


if __name__ == "__main__":
    main()
