#pragma once

#include <array>
#include <cstdint>

namespace swbfvr::math {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct Quat {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;
};

struct Mat4 {
    std::array<float, 16> m{};
};

Quat normalize(const Quat& q);
Quat conjugate(const Quat& q);
Quat mul(const Quat& a, const Quat& b);
Vec3 rotate_vec3(const Quat& q, const Vec3& v);

Mat4 mat4_mul(const Mat4& a, const Mat4& b);
Mat4 mat4_transpose(const Mat4& a);

// Extract yaw around +Y (OpenXR right-handed Y-up convention) in radians.
float extract_yaw_rad(const Quat& q);
Quat quat_from_yaw_rad(float yaw_rad);
Quat quat_from_pitch_rad(float pitch_rad);
Quat quat_from_roll_rad(float roll_rad);
void extract_euler_yxz(const Quat& q, float& out_yaw, float& out_pitch, float& out_roll);
float wrap_angle_pi(float rad);
float wrap_angle_2pi(float rad);

// Compute world-space pose of a quad placed in front of a reference yaw/position.
void compute_theater_quad_pose(const Vec3& anchor_pos,
                               float anchor_yaw_rad,
                               float distance_m,
                               float height_offset_m,
                               Vec3& out_pos,
                               Quat& out_orient);

// Compose relative OpenXR eye pose onto Frostbite's LinearTransform (row-major, 0-w col).
void compose_vr_camera_transform(const float game_transform[16],
                                 const Vec3& rel_eye_pos,
                                 const Quat& rel_eye_orient,
                                 float world_scale,
                                 float out_transform[16]);

// Build Frostbite row-vector reversed-Z asymmetric projection matrix and exact inverse.
void build_frostbite_asym_projection(float angle_left_rad,
                                     float angle_right_rad,
                                     float angle_up_rad,
                                     float angle_down_rad,
                                     float orig_m22,
                                     float orig_m32,
                                     Mat4& out_proj,
                                     Mat4& out_proj_inv);

struct FrostbiteProjParams {
    float fov_y_rad = 1.57f;
    float fov_x_rad = 1.57f;
    float aspect = 1.0f;
    float off_x = 0.0f;
    float off_y = 0.0f;
};

// Compute native RenderView input scalars (fovY, fovX, aspect, viewportOffset) from OpenXR tangents.
FrostbiteProjParams compute_frostbite_proj_params(float angle_left_rad,
                                                  float angle_right_rad,
                                                  float angle_up_rad,
                                                  float angle_down_rad);

// Compute projective corner rays (c_near - c_far) / max_len from Frostbite Frustum::m_corners[8]
// (8x float4 layout at Frustum + 0x60: c0/c1=BL near/far, c2/c3=TL near/far, c4/c5=BR near/far, c6/c7=TR near/far).
// Returns false if lengths are invalid/degenerate. out_len_ratio receives max_len / min_len if non-null.
bool compute_projective_frustum_corner_rays(const float corners_8x4[32],
                                            Vec3& out_bl,
                                            Vec3& out_br,
                                            Vec3& out_tr,
                                            Vec3& out_tl,
                                            float* out_len_ratio = nullptr);

// Compute 3D aim point in OpenXR LOCAL space lying on the soldier's true firing line
// (starting at anchor_pos along aim_dir) at convergence depth_m in front of eye_center_pos.
Vec3 compute_gun_reticle_world_point(const Vec3& anchor_pos,
                                     const Vec3& eye_center_pos,
                                     const Vec3& aim_dir,
                                     float depth_m,
                                     float world_scale = 1.0f);

// Project a 3D point in OpenXR LOCAL space into an eye's UV [0..1]x[0..1] using its pose and asymmetric FOV.
// Returns false if behind the eye or outside the extended frustum.
bool project_world_point_to_eye_uv(const Vec3& world_point,
                                   const Vec3& eye_pos,
                                   const Quat& eye_orient,
                                   float angle_left_rad,
                                   float angle_right_rad,
                                   float angle_up_rad,
                                   float angle_down_rad,
                                   float& out_u,
                                   float& out_v);

// Compute stabilized two-handed aim orientation from primary hand to off-hand foregrip.
// Aims -Z along normalize(support_pos - primary_pos) while preserving primary_orient's roll.
// Returns false if distance is outside [min_dist_m, max_dist_m] or support hand is behind primary.
bool compute_two_handed_aim_quat(const Vec3& primary_pos,
                                 const Quat& primary_orient,
                                 const Vec3& support_pos,
                                 Quat& out_orient,
                                 float min_dist_m = 0.10f,
                                 float max_dist_m = 0.65f);

struct FirstPersonWeaponDelta {
    Vec3 head_offset_world{};      // (head_center_pos - anchor_pos) in OpenXR LOCAL space
    Vec3 hand_offset_from_head{};  // (hand_pos - head_center_pos) in OpenXR LOCAL space
    float hand_roll_rad = 0.0f;
    float aim_yaw_rad = 0.0f;
    float base_y_offset = 0.0f;    // Local Y offset in T_base (negative lowers blaster from chin to chest)
    float base_z_offset = 0.0f;    // Local Z offset in T_base (negative pushes blaster forward)
    bool cancel_head_translation = true;
    bool apply_hand_6dof = false;
    // When set, the weapon's grip stays on the hand at any pitch, and the weapon is turned by the difference
    // between hand_orient (this frame) and the aim the game camera was built with (an earlier sample).
    bool lock_grip_to_hand = false;
    Quat hand_orient{};
    float aim_pitch_rad = 0.0f;
    Vec3 grip_offset{};            // Weapon-local metres: x right, y up, z forward
    bool left_handed = false;      // Mirror horizontal rest offset when holding blaster in left hand
};

// Point of the drawn weapon `right_m` beside, `up_m` above and `forward_m` ahead of its grip, relative to the soldier's eye, in
// the aim's own axes: x right, y up, z back. Needs apply_hand_6dof and lock_grip_to_hand.
Vec3 compute_muzzle_in_aim_space(const FirstPersonWeaponDelta& delta, float right_m, float up_m, float forward_m);

// Speed-adaptive low-pass filter for a tracked controller: steadies a still hand, stays out of the way of a
// moving one. level 0 = off.
class PoseSmoother {
public:
    void reset() { primed_ = false; }
    void update(Vec3& pos, Quat& orient, float dt_s, int level);

private:
    bool primed_ = false;
    Vec3 pos_{};
    Quat orient_{};
    float speed_ = 0.0f;
    float turn_rate_ = 0.0f;
};

// Compute the world-space 1P weapon camera transform (Frostbite LinearTransform, row-major, w=0 col)
// to write into WorldViewDesc::m_firstPersonTransform (+0x1AC0).
// - Always cancels room-scale head translation (head_pos - anchor_pos) when cancel_head_translation=true,
//   so the 1P weapon stays anchored to the player's body/head with true stereo IPD instead of drifting
//   behind the shoulder when leaning away from anchor_pos.
// - In Hand-Aim (apply_hand_6dof == true), additionally applies clamped right-hand 6DOF offset relative
//   to the head plus grip-pivoted wrist roll: T_fp = T_eye * T_base^-1 * T_delta^-1 * T_base.
// `base` turned to an upright camera yaw and pitch, keeping its position.
void turn_transform_to(const float base[16], float yaw, float pitch, float out[16]);

// `rig_transform` is the camera the game placed the arms with, if that isn't `base_transform`.
void compute_first_person_weapon_view_transform(const float base_transform[16],
                                                const float eye_transform[16],
                                                const FirstPersonWeaponDelta& delta,
                                                float world_scale,
                                                float out_fp_transform[16],
                                                const float* rig_transform = nullptr);

// Per-eye render size: base * scale, shrunk proportionally (aspect preserved) so neither side exceeds
// max_w / max_h, then aligned to 8 px (never above the max, never below 256). Returns true if the
// size had to be shrunk to fit.
bool fit_eye_size(uint32_t base_w, uint32_t base_h, float scale, uint32_t max_w, uint32_t max_h,
                  uint32_t& out_w, uint32_t& out_h);

// Rotates a movement stick vector (x right, y forward) given relative to the head so that the game,
// which moves relative to the aim direction, moves the player where the head looks.
// Yaws are OpenXR yaws (radians, positive = turned left).
void rotate_move_to_aim_frame(float& x, float& y, float head_yaw_rad, float aim_yaw_rad);

}  // namespace swbfvr::math
