#ifndef CASADI_ZENITH_ARM_H
#define CASADI_ZENITH_ARM_H

#ifdef __cplusplus
extern "C" {
#endif

/* Generated offline by firmware/scripts/dynamics/export_gravity.py from yandy_urdf.urdf.
 * Single-precision float FPU math, static stack-only buffers, zero dynamic allocation.
 */

#ifndef casadi_real
#define casadi_real float
#endif

#ifndef casadi_int
#define casadi_int long long int
#endif

#define ZENITH_ARM_NQ       6
#define ZENITH_ARM_NTAU     6
#define ZENITH_ARM_FK_SIZE  12

static const float g_zenith_arm_q_lower[ZENITH_ARM_NQ] = { -2.4f, 0.0f, 0.0f, -6.28f, 0.0f, -2.14f };
static const float g_zenith_arm_q_upper[ZENITH_ARM_NQ] = { 2.4f, 2.25f, 3.2f, 6.28f, 3.14f, 2.14f };
static const float g_zenith_arm_v_max[ZENITH_ARM_NQ]   = { 8.0f, 8.0f, 8.0f, 8.0f, 8.0f, 8.0f };

int casadi_zenith_arm_gravity(const casadi_real **arg, casadi_real **res, casadi_int *iw,
                     casadi_real *w, int mem);
int casadi_zenith_arm_fk(const casadi_real **arg, casadi_real **res, casadi_int *iw,
                casadi_real *w, int mem);

/* Compute generalized gravity torque tau[NQ] (N*m) for joint angles q[NQ] (rad)
 * and base-frame gravity acceleration vector g[3] (m/s^2, nominal [0, 0, -9.80665f]).
 * Returns 0 on success.
 */
static inline int compute_gravity_easy(const float q[ZENITH_ARM_NQ],
                                       const float g[3],
                                       float tau[ZENITH_ARM_NTAU]) {
    const casadi_real *arg[2] = { q, g };
    casadi_real *res[1] = { tau };
    casadi_int iw[1];
    casadi_real w[95];
    return casadi_zenith_arm_gravity(arg, res, iw, w, 0);
}

/* Compute end-effector pose [x, y, z, R00..R22] (row-major 3x3 rotation) in base_link frame. */
static inline int compute_fk_easy(const float q[ZENITH_ARM_NQ],
                                  float ee_pos_rot[ZENITH_ARM_FK_SIZE]) {
    const casadi_real *arg[1] = { q };
    casadi_real *res[1] = { ee_pos_rot };
    casadi_int iw[1];
    casadi_real w[48];
    return casadi_zenith_arm_fk(arg, res, iw, w, 0);
}

#ifdef __cplusplus
}
#endif

#endif /* CASADI_ZENITH_ARM_H */
