#include "common/math.hpp"

#include <algorithm>
#include <cmath>

namespace swbfvr::math {

Quat normalize(const Quat& q) {
    const float len = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (len < 1e-6f) {
        return {0.0f, 0.0f, 0.0f, 1.0f};
    }
    const float inv = 1.0f / len;
    return {q.x * inv, q.y * inv, q.z * inv, q.w * inv};
}

Quat conjugate(const Quat& q) {
    return {-q.x, -q.y, -q.z, q.w};
}

Quat mul(const Quat& a, const Quat& b) {
    return {
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
    };
}

Vec3 rotate_vec3(const Quat& q, const Vec3& v) {
    const Quat nq = normalize(q);
    const Quat vq{v.x, v.y, v.z, 0.0f};
    const Quat r = mul(mul(nq, vq), conjugate(nq));
    return {r.x, r.y, r.z};
}

Mat4 mat4_mul(const Mat4& a, const Mat4& b) {
    Mat4 out{};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                sum += a.m[r * 4 + k] * b.m[k * 4 + c];
            }
            out.m[r * 4 + c] = sum;
        }
    }
    return out;
}

Mat4 mat4_transpose(const Mat4& a) {
    Mat4 out{};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            out.m[c * 4 + r] = a.m[r * 4 + c];
        }
    }
    return out;
}

float extract_yaw_rad(const Quat& q) {
    const Quat nq = normalize(q);
    const Vec3 forward = rotate_vec3(nq, {0.0f, 0.0f, -1.0f});
    // Forward at yaw = 0 points along (0, 0, -1).
    return std::atan2(-forward.x, -forward.z);
}

Quat quat_from_yaw_rad(float yaw_rad) {
    const float half = yaw_rad * 0.5f;
    return {0.0f, std::sin(half), 0.0f, std::cos(half)};
}

Quat quat_from_pitch_rad(float pitch_rad) {
    const float half = pitch_rad * 0.5f;
    return {std::sin(half), 0.0f, 0.0f, std::cos(half)};
}

Quat quat_from_roll_rad(float roll_rad) {
    const float half = roll_rad * 0.5f;
    return {0.0f, 0.0f, std::sin(half), std::cos(half)};
}

float wrap_angle_pi(float rad) {
    return std::remainder(rad, 6.2831853071795864769f);
}

float wrap_angle_2pi(float rad) {
    float w = std::fmod(rad, 6.2831853071795864769f);
    if (w < 0.0f) {
        w += 6.2831853071795864769f;
    }
    return w;
}

void extract_euler_yxz(const Quat& q, float& out_yaw, float& out_pitch, float& out_roll) {
    const Quat nq = normalize(q);
    const Vec3 fwd = rotate_vec3(nq, {0.0f, 0.0f, -1.0f});
    out_pitch = std::asin(std::clamp(fwd.y, -1.0f, 1.0f));
    out_yaw = (std::fabs(fwd.y) < 0.9999f) ? std::atan2(-fwd.x, -fwd.z) : 0.0f;
    const Quat q_yp = mul(quat_from_yaw_rad(out_yaw), quat_from_pitch_rad(out_pitch));
    Quat q_r = normalize(mul(conjugate(q_yp), nq));
    if (q_r.w < 0.0f) {
        q_r.x = -q_r.x;
        q_r.y = -q_r.y;
        q_r.z = -q_r.z;
        q_r.w = -q_r.w;
    }
    out_roll = 2.0f * std::atan2(q_r.z, q_r.w);
}

void compute_theater_quad_pose(const Vec3& anchor_pos,
                               float anchor_yaw_rad,
                               float distance_m,
                               float height_offset_m,
                               Vec3& out_pos,
                               Quat& out_orient) {
    const Quat yaw_q = quat_from_yaw_rad(anchor_yaw_rad);
    const Vec3 forward = rotate_vec3(yaw_q, {0.0f, 0.0f, -1.0f});
    out_pos = {
        anchor_pos.x + forward.x * distance_m,
        anchor_pos.y + height_offset_m,
        anchor_pos.z + forward.z * distance_m,
    };
    // Quad normal faces +Z locally; rotating by yaw_q keeps it facing the viewer.
    out_orient = normalize(yaw_q);
}

void compose_vr_camera_transform(const float game_transform[16],
                                 const Vec3& rel_eye_pos,
                                 const Quat& rel_eye_orient,
                                 float world_scale,
                                 float out_transform[16]) {
    const Vec3 right_g{game_transform[0], game_transform[1], game_transform[2]};
    const Vec3 up_g{game_transform[4], game_transform[5], game_transform[6]};
    const Vec3 back_g{game_transform[8], game_transform[9], game_transform[10]};
    const Vec3 pos_g{game_transform[12], game_transform[13], game_transform[14]};

    const float len_xz = std::hypot(back_g.x, back_g.z);
    const bool upright = (std::fabs(right_g.y) < 0.05f && up_g.y > 0.1f && len_xz > 0.1f);
    if (upright) {
        const Vec3 back_h{back_g.x / len_xz, 0.0f, back_g.z / len_xz};
        const Vec3 up_h{0.0f, 1.0f, 0.0f};
        const Vec3 right_h{back_h.z, 0.0f, -back_h.x};

        const float game_pitch = std::atan2(-back_g.y, len_xz);
        float rel_yaw = 0.0f;
        float rel_pitch = 0.0f;
        float rel_roll = 0.0f;
        extract_euler_yxz(rel_eye_orient, rel_yaw, rel_pitch, rel_roll);

        const float total_pitch = std::clamp(game_pitch + rel_pitch, -1.55f, 1.55f);
        const Quat q_total = normalize(
            mul(mul(quat_from_yaw_rad(rel_yaw),
                    quat_from_pitch_rad(total_pitch)),
                quat_from_roll_rad(rel_roll)));
        const Vec3 basis_e[3] = {
            rotate_vec3(q_total, {1.0f, 0.0f, 0.0f}),
            rotate_vec3(q_total, {0.0f, 1.0f, 0.0f}),
            rotate_vec3(q_total, {0.0f, 0.0f, 1.0f}),
        };

        for (int row = 0; row < 3; ++row) {
            const Vec3& b = basis_e[row];
            out_transform[row * 4 + 0] = b.x * right_h.x + b.y * up_h.x + b.z * back_h.x;
            out_transform[row * 4 + 1] = b.x * right_h.y + b.y * up_h.y + b.z * back_h.y;
            out_transform[row * 4 + 2] = b.x * right_h.z + b.y * up_h.z + b.z * back_h.z;
            out_transform[row * 4 + 3] = 0.0f;
        }

        out_transform[12] = pos_g.x + (rel_eye_pos.x * right_h.x + rel_eye_pos.y * up_h.x + rel_eye_pos.z * back_h.x) * world_scale;
        out_transform[13] = pos_g.y + (rel_eye_pos.x * right_h.y + rel_eye_pos.y * up_h.y + rel_eye_pos.z * back_h.y) * world_scale;
        out_transform[14] = pos_g.z + (rel_eye_pos.x * right_h.z + rel_eye_pos.y * up_h.z + rel_eye_pos.z * back_h.z) * world_scale;
        out_transform[15] = 0.0f;
        return;
    }

    const Quat q = normalize(rel_eye_orient);
    const Vec3 basis_e[3] = {
        rotate_vec3(q, {1.0f, 0.0f, 0.0f}),
        rotate_vec3(q, {0.0f, 1.0f, 0.0f}),
        rotate_vec3(q, {0.0f, 0.0f, 1.0f}),
    };

    for (int row = 0; row < 3; ++row) {
        const Vec3& b = basis_e[row];
        out_transform[row * 4 + 0] = b.x * right_g.x + b.y * up_g.x + b.z * back_g.x;
        out_transform[row * 4 + 1] = b.x * right_g.y + b.y * up_g.y + b.z * back_g.y;
        out_transform[row * 4 + 2] = b.x * right_g.z + b.y * up_g.z + b.z * back_g.z;
        out_transform[row * 4 + 3] = 0.0f;
    }

    out_transform[12] = pos_g.x + (rel_eye_pos.x * right_g.x + rel_eye_pos.y * up_g.x + rel_eye_pos.z * back_g.x) * world_scale;
    out_transform[13] = pos_g.y + (rel_eye_pos.x * right_g.y + rel_eye_pos.y * up_g.y + rel_eye_pos.z * back_g.y) * world_scale;
    out_transform[14] = pos_g.z + (rel_eye_pos.x * right_g.z + rel_eye_pos.y * up_g.z + rel_eye_pos.z * back_g.z) * world_scale;
    out_transform[15] = 0.0f;
}

void build_frostbite_asym_projection(float angle_left_rad,
                                     float angle_right_rad,
                                     float angle_up_rad,
                                     float angle_down_rad,
                                     float orig_m22,
                                     float orig_m32,
                                     Mat4& out_proj,
                                     Mat4& out_proj_inv) {
    const float tan_l = std::tan(angle_left_rad);
    const float tan_r = std::tan(angle_right_rad);
    const float tan_u = std::tan(angle_up_rad);
    const float tan_d = std::tan(angle_down_rad);

    const float w = tan_r - tan_l;
    const float h = tan_u - tan_d;
    const float sx = (std::fabs(w) > 1e-5f) ? (2.0f / w) : 1.0f;
    const float sy = (std::fabs(h) > 1e-5f) ? (2.0f / h) : 1.0f;
    const float ox = (std::fabs(w) > 1e-5f) ? ((tan_r + tan_l) / w) : 0.0f;
    const float oy = (std::fabs(h) > 1e-5f) ? ((tan_u + tan_d) / h) : 0.0f;

    const float m32 = (std::fabs(orig_m32) < 1e-7f) ? 0.1f : orig_m32;
    const float m22 = orig_m22;

    out_proj.m = {
        sx,   0.0f, 0.0f,  0.0f,
        0.0f, sy,   0.0f,  0.0f,
        ox,   oy,   m22,  -1.0f,
        0.0f, 0.0f, m32,   0.0f,
    };

    out_proj_inv.m = {
        1.0f / sx, 0.0f,      0.0f,  0.0f,
        0.0f,      1.0f / sy, 0.0f,  0.0f,
        0.0f,      0.0f,      0.0f,  1.0f / m32,
        ox / sx,   oy / sy,  -1.0f,  m22 / m32,
    };
}

FrostbiteProjParams compute_frostbite_proj_params(float angle_left_rad,
                                                  float angle_right_rad,
                                                  float angle_up_rad,
                                                  float angle_down_rad) {
    const float tan_l = std::tan(angle_left_rad);
    const float tan_r = std::tan(angle_right_rad);
    const float tan_u = std::tan(angle_up_rad);
    const float tan_d = std::tan(angle_down_rad);

    const float w = std::max(1e-5f, tan_r - tan_l);
    const float h = std::max(1e-5f, tan_u - tan_d);

    FrostbiteProjParams out{};
    out.fov_y_rad = 2.0f * std::atan(0.5f * h);
    out.fov_x_rad = 2.0f * std::atan(0.5f * w);
    out.aspect = w / h;
    out.off_x = 0.5f * (tan_r + tan_l) / w;
    out.off_y = 0.5f * (tan_u + tan_d) / h;
    return out;
}

Vec3 compute_gun_reticle_world_point(const Vec3& anchor_pos,
                                     const Vec3& eye_center_pos,
                                     const Vec3& aim_dir,
                                     float depth_m,
                                     float world_scale) {
    const float ws = std::clamp(world_scale, 0.25f, 4.0f);
    const float depth_xr = std::clamp(depth_m, 1.0f, 100.0f) / ws;
    const float dx = eye_center_pos.x - anchor_pos.x;
    const float dy = eye_center_pos.y - anchor_pos.y;
    const float dz = eye_center_pos.z - anchor_pos.z;
    const float along = dx * aim_dir.x + dy * aim_dir.y + dz * aim_dir.z;
    const float t = std::max(0.5f, along + depth_xr);
    return {
        anchor_pos.x + aim_dir.x * t,
        anchor_pos.y + aim_dir.y * t,
        anchor_pos.z + aim_dir.z * t,
    };
}

bool project_world_point_to_eye_uv(const Vec3& world_point,
                                   const Vec3& eye_pos,
                                   const Quat& eye_orient,
                                   float angle_left_rad,
                                   float angle_right_rad,
                                   float angle_up_rad,
                                   float angle_down_rad,
                                   float& out_u,
                                   float& out_v) {
    const Vec3 v_world{
        world_point.x - eye_pos.x,
        world_point.y - eye_pos.y,
        world_point.z - eye_pos.z,
    };
    const Vec3 v_eye = rotate_vec3(conjugate(eye_orient), v_world);
    if (v_eye.z >= -0.05f) {
        return false;
    }

    const float inv_z = 1.0f / (-v_eye.z);
    const float tx = v_eye.x * inv_z;
    const float ty = v_eye.y * inv_z;

    const float tl = std::tan(angle_left_rad);
    const float tr = std::tan(angle_right_rad);
    const float tu = std::tan(angle_up_rad);
    const float td = std::tan(angle_down_rad);
    const float w = tr - tl;
    const float h = tu - td;
    if (w < 1e-5f || h < 1e-5f) {
        return false;
    }

    out_u = (tx - tl) / w;
    out_v = (tu - ty) / h;
    return (out_u >= -0.05f && out_u <= 1.05f && out_v >= -0.05f && out_v <= 1.05f);
}

bool compute_projective_frustum_corner_rays(const float corners_8x4[32],
                                            Vec3& out_bl,
                                            Vec3& out_br,
                                            Vec3& out_tr,
                                            Vec3& out_tl,
                                            float* out_len_ratio) {
    if (!corners_8x4) {
        return false;
    }

    auto diff_corner = [&](int near_idx, int far_idx) -> Vec3 {
        const float* cn = corners_8x4 + near_idx * 4;
        const float* cf = corners_8x4 + far_idx * 4;
        return {cn[0] - cf[0], cn[1] - cf[1], cn[2] - cf[2]};
    };

    const Vec3 d_bl = diff_corner(0, 1);
    const Vec3 d_tl = diff_corner(2, 3);
    const Vec3 d_br = diff_corner(4, 5);
    const Vec3 d_tr = diff_corner(6, 7);

    auto vec_len = [](const Vec3& v) -> float {
        return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    };

    const float len_bl = vec_len(d_bl);
    const float len_br = vec_len(d_br);
    const float len_tr = vec_len(d_tr);
    const float len_tl = vec_len(d_tl);

    if (!std::isfinite(len_bl) || !std::isfinite(len_br) ||
        !std::isfinite(len_tr) || !std::isfinite(len_tl) ||
        len_bl <= 1e-4f || len_br <= 1e-4f || len_tr <= 1e-4f || len_tl <= 1e-4f) {
        return false;
    }

    const float max_len = std::max(std::max(len_bl, len_br), std::max(len_tr, len_tl));
    const float min_len = std::min(std::min(len_bl, len_br), std::min(len_tr, len_tl));
    const float inv = 1.0f / max_len;

    out_bl = {d_bl.x * inv, d_bl.y * inv, d_bl.z * inv};
    out_br = {d_br.x * inv, d_br.y * inv, d_br.z * inv};
    out_tr = {d_tr.x * inv, d_tr.y * inv, d_tr.z * inv};
    out_tl = {d_tl.x * inv, d_tl.y * inv, d_tl.z * inv};

    if (out_len_ratio) {
        *out_len_ratio = max_len / min_len;
    }
    return true;
}

bool compute_two_handed_aim_quat(const Vec3& primary_pos,
                                 const Quat& primary_orient,
                                 const Vec3& support_pos,
                                 Quat& out_orient,
                                 float min_dist_m,
                                 float max_dist_m) {
    const Vec3 diff{
        support_pos.x - primary_pos.x,
        support_pos.y - primary_pos.y,
        support_pos.z - primary_pos.z,
    };
    const float dist = std::sqrt(diff.x * diff.x + diff.y * diff.y + diff.z * diff.z);
    if (!std::isfinite(dist) || dist < min_dist_m || dist > max_dist_m || dist < 1e-4f) {
        return false;
    }
    const Vec3 dir{diff.x / dist, diff.y / dist, diff.z / dist};
    const Quat n_pri = normalize(primary_orient);
    const Vec3 pri_fwd = rotate_vec3(n_pri, {0.0f, 0.0f, -1.0f});
    const float alignment = dir.x * pri_fwd.x + dir.y * pri_fwd.y + dir.z * pri_fwd.z;
    if (alignment < 0.20f) {
        return false;
    }

    float pri_yaw = 0.0f;
    float pri_pitch = 0.0f;
    float pri_roll = 0.0f;
    extract_euler_yxz(n_pri, pri_yaw, pri_pitch, pri_roll);

    const float aim_pitch = std::asin(std::clamp(dir.y, -1.0f, 1.0f));
    const float aim_yaw = (std::fabs(dir.y) < 0.9999f) ? std::atan2(-dir.x, -dir.z) : pri_yaw;
    out_orient = normalize(
        mul(mul(quat_from_yaw_rad(aim_yaw), quat_from_pitch_rad(aim_pitch)),
            quat_from_roll_rad(pri_roll)));
    return true;
}

void PoseSmoother::update(Vec3& pos, Quat& orient, float dt_s, int level) {
    if (level <= 0 || !(dt_s > 0.0f) || dt_s > 0.1f) {
        primed_ = false;
    }
    const Vec3 d{pos.x - pos_.x, pos.y - pos_.y, pos.z - pos_.z};
    const float dist = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    if (!primed_ || dist > 0.5f) {
        primed_ = level > 0;
        pos_ = pos;
        orient_ = orient;
        speed_ = 0.0f;
        turn_rate_ = 0.0f;
        return;
    }
    constexpr float kTwoPi = 6.283185307f;
    auto alpha = [dt_s](float cutoff_hz) { return 1.0f / (1.0f + 1.0f / (kTwoPi * cutoff_hz * dt_s)); };
    struct Tune { float min_hz, per_mps, per_radps; };
    constexpr Tune kTune[3] = {{5.0f, 60.0f, 16.0f}, {2.5f, 30.0f, 8.0f}, {1.2f, 15.0f, 4.0f}};
    const Tune& tune = kTune[std::clamp(level, 1, 3) - 1];

    Quat q = orient;
    float dot = q.x * orient_.x + q.y * orient_.y + q.z * orient_.z + q.w * orient_.w;
    if (dot < 0.0f) {
        q = {-q.x, -q.y, -q.z, -q.w};
        dot = -dot;
    }
    const float angle = 2.0f * std::acos(std::clamp(dot, 0.0f, 1.0f));
    const float as = alpha(8.0f);
    speed_ += as * (dist / dt_s - speed_);
    turn_rate_ += as * (angle / dt_s - turn_rate_);
    const float ap = alpha(tune.min_hz + tune.per_mps * speed_);
    const float ar = alpha(tune.min_hz + tune.per_radps * turn_rate_);
    pos_ = {pos_.x + ap * d.x, pos_.y + ap * d.y, pos_.z + ap * d.z};
    orient_ = normalize({orient_.x + ar * (q.x - orient_.x), orient_.y + ar * (q.y - orient_.y),
                         orient_.z + ar * (q.z - orient_.z), orient_.w + ar * (q.w - orient_.w)});
    pos = pos_;
    orient = orient_;
}

void turn_transform_to(const float base[16], float yaw, float pitch, float out[16]) {
    const Quat q = mul(quat_from_yaw_rad(yaw), quat_from_pitch_rad(pitch));
    const Vec3 rows[3] = {rotate_vec3(q, {1.0f, 0.0f, 0.0f}), rotate_vec3(q, {0.0f, 1.0f, 0.0f}), rotate_vec3(q, {0.0f, 0.0f, 1.0f})};
    for (int i = 0; i < 3; ++i) {
        out[i * 4 + 0] = rows[i].x;
        out[i * 4 + 1] = rows[i].y;
        out[i * 4 + 2] = rows[i].z;
        out[i * 4 + 3] = 0.0f;
    }
    for (int i = 12; i < 16; ++i) out[i] = base[i];
}

Vec3 compute_muzzle_in_aim_space(const FirstPersonWeaponDelta& delta, float right_m, float up_m, float forward_m) {
    const Quat inv_aim = conjugate(mul(quat_from_yaw_rad(delta.aim_yaw_rad), quat_from_pitch_rad(delta.aim_pitch_rad)));
    float hy = 0.0f, hp = 0.0f, hr = 0.0f;
    extract_euler_yxz(delta.hand_orient, hy, hp, hr);
    const Quat pointing = normalize(mul(inv_aim, mul(quat_from_yaw_rad(hy), quat_from_pitch_rad(hp))));
    const Quat held = normalize(mul(pointing, quat_from_roll_rad(std::clamp(hr, -1.35f, 1.35f))));
    const Vec3 hand = rotate_vec3(inv_aim, {delta.head_offset_world.x + delta.hand_offset_from_head.x,
                                            delta.head_offset_world.y + delta.hand_offset_from_head.y,
                                            delta.head_offset_world.z + delta.hand_offset_from_head.z});
    // Same grip placement as compute_first_person_weapon_view_transform().
    const Vec3 fixed = rotate_vec3(pointing, {delta.left_handed ? 0.31f : -0.01f, 0.06f + delta.base_y_offset, delta.base_z_offset});
    const Vec3 along = rotate_vec3(held, {delta.grip_offset.x + right_m, delta.grip_offset.y + up_m, -delta.grip_offset.z - forward_m});
    return {hand.x + fixed.x + along.x, hand.y + fixed.y + along.y, hand.z + fixed.z + along.z};
}

void compute_first_person_weapon_view_transform(const float base_transform[16],
                                                const float eye_transform[16],
                                                const FirstPersonWeaponDelta& delta,
                                                float world_scale,
                                                float out_fp_transform[16],
                                                const float* rig_transform) {
    if (!eye_transform || !out_fp_transform) {
        return;
    }
    const bool has_local_offset =
        std::fabs(delta.base_y_offset) > 1e-5f || std::fabs(delta.base_z_offset) > 1e-5f;
    if ((!delta.cancel_head_translation && !delta.apply_hand_6dof && !has_local_offset && !rig_transform) || !base_transform) {
        for (int i = 0; i < 16; ++i) {
            out_fp_transform[i] = eye_transform[i];
        }
        out_fp_transform[3] = 0.0f;
        out_fp_transform[7] = 0.0f;
        out_fp_transform[11] = 0.0f;
        out_fp_transform[15] = 0.0f;
        return;
    }

    auto dot3 = [](const Vec3& a, const Vec3& b) -> float {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    };

    const Vec3 right_g{base_transform[0], base_transform[1], base_transform[2]};
    const Vec3 up_g{base_transform[4], base_transform[5], base_transform[6]};
    const Vec3 back_g{base_transform[8], base_transform[9], base_transform[10]};
    const Vec3 pos_g{base_transform[12], base_transform[13], base_transform[14]};

    const float ws = std::clamp(world_scale, 0.25f, 4.0f);
    const Quat inv_aim_yaw = quat_from_yaw_rad(-delta.aim_yaw_rad);

    // Unclamped head translation in horizontal aim frame cancels (head_pos - anchor_pos) inside T_eye,
    // preserving pure stereo IPD in Head-Aim and keeping Hand-Aim locked to the player even when walking in 6DOF.
    Vec3 d_h{0.0f, 0.0f, 0.0f};
    if (delta.cancel_head_translation) {
        const Vec3 head_h = rotate_vec3(inv_aim_yaw, delta.head_offset_world);
        d_h.x += head_h.x * ws;
        d_h.y += head_h.y * ws;
        d_h.z += head_h.z * ws;
    }

    float roll = 0.0f;
    Quat local_rot{};
    Vec3 grip_local{0.0f, 0.0f, 0.0f};
    const bool locked = delta.apply_hand_6dof && delta.lock_grip_to_hand;
    if (locked) {
        const Quat inv_aim = conjugate(mul(quat_from_yaw_rad(delta.aim_yaw_rad), quat_from_pitch_rad(delta.aim_pitch_rad)));
        const Vec3 rest{delta.left_handed ? -0.16f : 0.16f, -0.24f, -0.32f};
        const Vec3 hand = rotate_vec3(inv_aim, delta.hand_offset_from_head);
        const Vec3 reach{std::clamp((hand.x - rest.x) * ws, -0.70f, 0.70f),
                         std::clamp((hand.y - rest.y) * ws, -0.70f, 0.70f),
                         std::clamp((hand.z - rest.z) * ws, -0.60f, 0.60f)};
        float hy = 0.0f, hp = 0.0f, hr = 0.0f;
        extract_euler_yxz(delta.hand_orient, hy, hp, hr);
        const float dy = std::clamp(wrap_angle_pi(hy - delta.aim_yaw_rad), -0.40f, 0.40f);
        const float dp = std::clamp(hp - delta.aim_pitch_rad, -0.40f, 0.40f);
        const Quat aim_to_hand = normalize(mul(inv_aim, mul(quat_from_yaw_rad(delta.aim_yaw_rad + dy),
                                                            quat_from_pitch_rad(delta.aim_pitch_rad + dp))));
        local_rot = normalize(mul(aim_to_hand, quat_from_roll_rad(std::clamp(hr, -1.35f, 1.35f))));
        // The fixed grip-to-hand distance and the base offset belong to the hand's direction, not to the
        // older aim direction, or the weapon would still wobble whenever the two differ.
        const Vec3 fixed{0.15f - rest.x * ws, -0.18f - rest.y * ws + delta.base_y_offset,
                         -0.32f - rest.z * ws + delta.base_z_offset};
        const Vec3 turned = rotate_vec3(aim_to_hand, fixed);
        grip_local = {reach.x + turned.x - fixed.x,
                      reach.y + turned.y - fixed.y + delta.base_y_offset,
                      reach.z + turned.z - fixed.z + delta.base_z_offset};
    } else if (delta.apply_hand_6dof) {
        // Ergonomic natural hand rest offset relative to head center in horizontal aim-yaw frame.
        const Vec3 rest_offset{delta.left_handed ? -0.16f : 0.16f, -0.24f, -0.32f};
        const Vec3 hand_rel_h = rotate_vec3(inv_aim_yaw, delta.hand_offset_from_head);
        d_h.x += std::clamp((hand_rel_h.x - rest_offset.x) * ws, -0.35f, 0.35f);
        d_h.y += std::clamp((hand_rel_h.y - rest_offset.y) * ws, -0.25f, 0.30f);
        d_h.z += std::clamp((hand_rel_h.z - rest_offset.z) * ws, -0.30f, 0.30f);
        roll = std::clamp(delta.hand_roll_rad, -1.35f, 1.35f);
    }

    // Map horizontal delta into T_base local space (handles any aim pitch cleanly).
    Vec3 d_local = d_h;
    const float len_xz = std::hypot(back_g.x, back_g.z);
    if (std::fabs(right_g.y) < 0.05f && up_g.y > 0.1f && len_xz > 0.1f) {
        const Vec3 back_h{back_g.x / len_xz, 0.0f, back_g.z / len_xz};
        const Vec3 up_h{0.0f, 1.0f, 0.0f};
        const Vec3 right_h{back_h.z, 0.0f, -back_h.x};
        const Vec3 d_world{
            d_h.x * right_h.x + d_h.y * up_h.x + d_h.z * back_h.x,
            d_h.x * right_h.y + d_h.y * up_h.y + d_h.z * back_h.y,
            d_h.x * right_h.z + d_h.y * up_h.z + d_h.z * back_h.z,
        };
        d_local = {dot3(d_world, right_g), dot3(d_world, up_g), dot3(d_world, back_g)};
    }
    d_local.x += grip_local.x;
    d_local.y += grip_local.y + (locked ? 0.0f : delta.base_y_offset);
    d_local.z += grip_local.z + (locked ? 0.0f : delta.base_z_offset);

    // Grip-pivoted roll + translation inverse: T_delta^-1 = [R_z(-roll), g - (g + d_local) * R_z(-roll)]
    const float cr = std::cos(-roll);
    const float sr = std::sin(-roll);
    constexpr Vec3 kGripPivot{0.15f, -0.18f, -0.32f};
    const Vec3 gd{kGripPivot.x + d_local.x, kGripPivot.y + d_local.y, kGripPivot.z + d_local.z};
    const Vec3 gd_rot{
        gd.x * cr - gd.y * sr,
        gd.x * sr + gd.y * cr,
        gd.z,
    };
    Mat4 inv_delta{};
    inv_delta.m = {
         cr,  sr, 0.0f, 0.0f,
        -sr,  cr, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        kGripPivot.x - gd_rot.x, kGripPivot.y - gd_rot.y, kGripPivot.z - gd_rot.z, 1.0f,
    };
    if (locked) {
        // Forward: v' = (v + offset - grip) * R + grip + d. Below is its inverse.
        const Quat inv_rot = conjugate(local_rot);
        const Vec3 ex = rotate_vec3(inv_rot, {1.0f, 0.0f, 0.0f});
        const Vec3 ey = rotate_vec3(inv_rot, {0.0f, 1.0f, 0.0f});
        const Vec3 ez = rotate_vec3(inv_rot, {0.0f, 0.0f, 1.0f});
        const Vec3 t = rotate_vec3(inv_rot, gd);
        const Vec3 off{delta.grip_offset.x * ws, delta.grip_offset.y * ws, -delta.grip_offset.z * ws};
        inv_delta.m = {
            ex.x, ex.y, ex.z, 0.0f,
            ey.x, ey.y, ey.z, 0.0f,
            ez.x, ez.y, ez.z, 0.0f,
            kGripPivot.x - off.x - t.x, kGripPivot.y - off.y - t.y, kGripPivot.z - off.z - t.z, 1.0f,
        };
    }

    Mat4 m_base{};
    m_base.m = {
        right_g.x, right_g.y, right_g.z, 0.0f,
        up_g.x,    up_g.y,    up_g.z,    0.0f,
        back_g.x,  back_g.y,  back_g.z,  0.0f,
        pos_g.x,   pos_g.y,   pos_g.z,   1.0f,
    };

    Mat4 m_base_inv{};
    m_base_inv.m = {
        right_g.x, up_g.x, back_g.x, 0.0f,
        right_g.y, up_g.y, back_g.y, 0.0f,
        right_g.z, up_g.z, back_g.z, 0.0f,
        -dot3(pos_g, right_g), -dot3(pos_g, up_g), -dot3(pos_g, back_g), 1.0f,
    };

    Mat4 m_eye{};
    m_eye.m = {
        eye_transform[0],  eye_transform[1],  eye_transform[2],  0.0f,
        eye_transform[4],  eye_transform[5],  eye_transform[6],  0.0f,
        eye_transform[8],  eye_transform[9],  eye_transform[10], 0.0f,
        eye_transform[12], eye_transform[13], eye_transform[14], 1.0f,
    };

    if (rig_transform) {
        // Arm vertices are where the game put them, so undo that with the same transform it used.
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 3; ++col) m_base.m[row * 4 + col] = rig_transform[row * 4 + col];
        }
    }

    // T_fp = T_eye * T_base^-1 * T_delta^-1 * T_rig, where T_rig is T_base unless given
    const Mat4 t_fp = mat4_mul(mat4_mul(mat4_mul(m_eye, m_base_inv), inv_delta), m_base);
    for (int i = 0; i < 16; ++i) {
        out_fp_transform[i] = t_fp.m[i];
    }
    out_fp_transform[3] = 0.0f;
    out_fp_transform[7] = 0.0f;
    out_fp_transform[11] = 0.0f;
    out_fp_transform[15] = 0.0f;
}

bool fit_eye_size(uint32_t base_w, uint32_t base_h, float scale, uint32_t max_w, uint32_t max_h,
                  uint32_t& out_w, uint32_t& out_h) {
    if (base_w == 0 || base_h == 0 || max_w < 256 || max_h < 256) {
        out_w = 0;
        out_h = 0;
        return false;
    }
    const double sc = static_cast<double>(std::clamp(scale, 0.25f, 1.0f));
    double w = static_cast<double>(base_w) * sc;
    double h = static_cast<double>(base_h) * sc;
    const uint32_t cap_w = max_w & ~7u;
    const uint32_t cap_h = max_h & ~7u;
    bool shrunk = false;
    if (w > static_cast<double>(cap_w) || h > static_cast<double>(cap_h)) {
        const double fit = std::min(static_cast<double>(cap_w) / w, static_cast<double>(cap_h) / h);
        w *= fit;
        h *= fit;
        shrunk = true;
    }
    auto snap8 = [](double v, uint32_t cap) -> uint32_t {
        const uint32_t r = static_cast<uint32_t>(std::lround(v));
        const uint32_t a = (r + 4u) & ~7u;
        return std::clamp(a, 256u, cap);
    };
    out_w = snap8(w, cap_w);
    out_h = snap8(h, cap_h);
    return shrunk;
}

void rotate_move_to_aim_frame(float& x, float& y, float head_yaw_rad, float aim_yaw_rad) {
    if (!std::isfinite(x) || !std::isfinite(y) ||
        !std::isfinite(head_yaw_rad) || !std::isfinite(aim_yaw_rad)) {
        return;
    }
    const float delta = wrap_angle_pi(head_yaw_rad - aim_yaw_rad);
    if (std::fabs(delta) < 1e-4f) {
        return;
    }
    const float c = std::cos(delta);
    const float s = std::sin(delta);
    const float nx = x * c - y * s;
    const float ny = x * s + y * c;
    x = std::clamp(nx, -1.0f, 1.0f);
    y = std::clamp(ny, -1.0f, 1.0f);
}

}  // namespace swbfvr::math
