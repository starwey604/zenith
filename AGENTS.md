# AGENTS.md

## Repo map

- `frontend/` — Three.js mechanical workbench and Cloudflare Worker site (`zenith.silkenkite.ink`).
- `services/comments/` — Comments API Cloudflare Worker.
- `runtime/` — C++20/Clang/LLVM Linux runtime for host & RK3576 LBC3 (see `runtime/AGENTS.md` and `runtime/README.md`).
- `mechanical/` — CAD assemblies and geometric verification (`hero_head/`, `camera_lbc3_study/`, `lbc3_hat/`, `lbc3_case_v1/`).
- `scripts/arm_design_study/` — Reusable 6R kinematic/IK/collision Python helpers (m, rad).
- `sdk/`, `docs/`, `tools/`, `references/` — LBC3 SDK patches, bringup docs, board helpers, and rule/hardware PDFs.

## Verify

- **Frontend**: `cd frontend && npm test` (`npm run build` requires LFS downloads via `git lfs pull --include='frontend/public/downloads/*.FCStd'`).
- **Comments**: `cd services/comments && npm test`.
- **Runtime (native)**: `./tools/runtime-build native` (builds and runs `ctest --test-dir out/runtime/native/build-llvm --output-on-failure`).
- **Runtime (LBC3 AArch64)**: `./tools/runtime-build lbc3` — cross binaries must not be executed on host; inspect ELF or test on board.
- **Arm kinematics**: `.venv/bin/python -m pytest -q scripts/arm_design_study/tests` (run from repo root).

## Arm Firmware Milestones

- Full milestone plan and acceptance criteria live outside the `zenith` repo in the workspace root milestone spec. Arm firmware development is on branch `firmware/arm` (based on `firmware/main`).
- **A0 (Project smoke test & single-motor DMTool bringup):** Debug, Release, and `-DZENITH_DEBUG_USART1=ON` (P10 / USART1) builds pass; `info`, `power_status`, `imu`, `can_diag`, and `buzzer` verified on DM-MC02 via P10 (115200 8N1; default P15 / USART10 check pending 4-pin cable). See [firmware/dm4310-a0.md](firmware/dm4310-a0.md) for bench bringup notes, MIT/POS_VEL theory, and 6-axis 1 Mbps Classic CAN bandwidth budget. Root-caused original DM4310 (V2 `3.1.2.1`) and replacement DM4340 (V4 `7.0.4.1`) ignoring MIT/POS_VEL frames and broadcasting `0x301` to preloaded multi-control (`multi`) firmware. Flashed DM4340 via 3-pin UART to official V4 standard firmware `7.0.2.2` (`STD`), completed parameter ID + dual-encoder calibration, aligned `CAN_ID=0x01`, `MST_ID=0x11`, `1M Classic CAN`, `CAN Timeout=0`, `PMAX/VMAX/TMAX=12.5/10/28` (`J4340Model`), and verified zeroing, `POS_VEL`, and `MIT` motion. Original DM4310 awaits official V2 standard firmware (`3175+`, non-`multi`).
- **A1 (250 Hz single-joint closed-loop & safety protection — verified on hardware):** Implemented 250 Hz (4 ms) single-joint DM4340 control on FDCAN1 (`0x01`/`0x11`) in `Users/tasks/arm/`, WindShell commands (`arm_status`, `arm_enable`, `arm_disable`, `arm_clear`, `arm_zero`, `arm_limit`, `arm_posvel`, `arm_mit`, `arm_damp`, `arm_torque`), and safety supervision (soft limits, parameter bounds, 200 ms offline timeout, `DmStatus` fault check -> auto-disable + async log + buzzer alarm). Fixed `DmMotor::onCanRx` misparsing `0x7FF` register write ACK frames as position feedback. Verified on DM-MC02 at `250.25 Hz` with zero dropped frames across `POS_VEL` multi-point positioning, MIT compliant/damping/torque tests, parameter out-of-range trip, soft-limit trip (`0.801 rad`), and CAN-unplug offline protection without jerk on reconnect.
- **A2 (Dynamics modeling — verified offline & on hardware):** Audited 6-axis main chain (`joint_1..joint_6` + `gripper_tcp`, excluding gimbal branch) of `yandy_urdf.urdf` (`RoboMaster-DLMU-CONE/yandy-arm@b635ff40`). Added reproducible CasADi exporter and cross-validator in `firmware/scripts/dynamics/` (`export_gravity.py`, `verify_gravity.py`) generating single-precision heap-free `Users/algo/casadi_zenith_arm.{c,h}` (`compute_gravity_easy(q, g, tau)` and `compute_fk_easy`, only `sinf`/`cosf` externals, 95-float stack workspace). Offline checks passed against analytical single-link formula (`3.00e-7 N*m`), 10 named poses (including tilted/inverted gravity), and 200 random poses (`max_err=3.44e-6 N*m`). Integrated into `zenith_algo` (Debug/Release builds pass; +4.2 KB Release Flash) and benchmarked on DM-MC02 (550 MHz) via WindShell `arm_grav_bench`: `8.23 us` single-call / `14.52 us` 1000-call average with exact numeric match. See [firmware/dynamics-a2.md](firmware/dynamics-a2.md).
- **A3 (Gravity compensation):** Validate 250 Hz MIT torque feedforward (`kp=0`, light `kd`, `t_ff=tau_g`) from single loaded joint to full 6-axis arm.
- **A4 (Custom controller & Hermite interpolation):** Unpack 6-axis 30-50 Hz targets from `CustomControllerState`, resample smoothly to 250 Hz with cubic/quintic Hermite interpolation and packet-loss protection, then run INT-1 integration with chassis.

## Conventions

- `AGENTS.md` is written in English. Documentation (`README*.md`, `docs/`) is written in Chinese; code comments and docstrings are in English.
- Keep build outputs and scratch artifacts under `out/` (gitignored).
- `runtime/` expects sibling checkout `../rpshm` unless `RPSHM_SOURCE_DIR` is set.
- Git LFS tracks large binaries defined in `.gitattributes` (PDFs, CAD/GLB downloads, `runtime/toolchains/lbc3/sdk.tar.gz`, `runtime/third_party/sources/*.tar.xz`).
