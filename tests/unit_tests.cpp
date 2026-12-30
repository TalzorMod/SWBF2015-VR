#include "hooks/aim_hook.hpp"
#include "common/config.hpp"
#include "common/log.hpp"
#include "common/math.hpp"
#include "common/mem.hpp"
#include "engine/firing_data.hpp"
#include "engine/frostbite.hpp"
#include "hooks/camera_hook.hpp"
#include "hooks/stereo_sbs_hook.hpp"
#include "xr/controller_actions.hpp"
#include "xr/vr_menu.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

bool near_f(float a, float b, float eps = 1e-4f) {
    return std::fabs(a - b) <= eps;
}

void test_config_parsing() {
    const swbfvr::config::Config defaults{};
    check(!defaults.research, "default research=false");
    check(near_f(defaults.vr_scale, 0.85f), "default vr_scale=0.85");
    check(defaults.vr_delay == 0, "default vr_delay=0");
    check(defaults.stereo_delay == 1, "default stereo_delay=1");
    check(!defaults.stereo_asym_fov, "default stereo_asym_fov=false");
    check(defaults.head_aim, "default head_aim=true");
    check(defaults.aim_mode == "head", "default aim_mode=head");
    check(near_f(defaults.hand_pitch_offset_deg, 0.0f), "default hand_pitch_offset_deg=0.0");
    check(near_f(defaults.vr_res_scale, 1.30f), "default vr_res_scale=1.30");
    check(near_f(defaults.vr_sharpen, 0.42f), "default vr_sharpen=0.42");
    check(defaults.mono_taa, "default mono_taa=true");
    check(near_f(defaults.sbs_res_scale, 1.00f), "default sbs_res_scale=1.00");
    check(defaults.sbs_native_rt, "default sbs_native_rt=true");
    check(defaults.vr_reticle, "default vr_reticle=true");
    check(near_f(defaults.reticle_scale, 0.62f), "default reticle_scale=0.62");
    check(near_f(defaults.reticle_depth_m, 12.0f), "default reticle_depth_m=12.0");
    check(!defaults.auto_first_person, "default auto_first_person=false");
    check(defaults.sbs_asym_fov, "default sbs_asym_fov=true");
    check(near_f(defaults.haptic_scale, 1.0f), "default haptic_scale=1.0");
    check(defaults.controller_shortcuts, "default controller_shortcuts=true");
    check(defaults.vr_hud, "default vr_hud=true");
    check(near_f(defaults.vr_hud_scale, 1.0f), "default vr_hud_scale=1.0");
    check(near_f(defaults.vr_hud_depth_m, 2.2f), "default vr_hud_depth_m=2.2");
    check(defaults.vr_hud_mask_center, "default vr_hud_mask_center=true");
    check(defaults.vr_weapon_6dof, "default vr_weapon_6dof=true");
    check(near_f(defaults.vr_weapon_y_offset, -0.12f), "default vr_weapon_y_offset=-0.12");
    check(defaults.sbs_aa_mode == "smaa", "default sbs_aa_mode=smaa");
    check(defaults.vr_hbao, "default vr_hbao=true");
    check(defaults.vr_resample_mode == "lanczos", "default vr_resample_mode=lanczos");
    check(near_f(defaults.vr_taa_sharpness, 1.0f), "default vr_taa_sharpness=1.0");
    check(near_f(defaults.vr_lod_scale, 1.35f), "default vr_lod_scale=1.35");
    check(near_f(defaults.vr_mip_bias, -0.32f), "default vr_mip_bias=-0.32");
    check(defaults.vr_anisotropy == 16, "default vr_anisotropy=16");
    check(defaults.dump_dir == "dumps", "default dump_dir=dumps");

    swbfvr::config::Config cfg{};
    const char* sample = R"(
# comment
[general]
enabled = 0
theater = true
research = off
virtual_gamepad = 1

[theater]
theater_width_m = 3.5 # inline comment
theater_distance_m = 2.75
theater_height_m = 0.25

[vr]
vr_scale = 0.90
vr_delay = 1
stereo_delay = 2
stereo_asym_fov = 1
head_aim = 0
aim_mode = hand
hand_pitch_offset_deg = -7.5
vr_res_scale = 1.75
vr_sharpen = 0.35
mono_taa = 0
sbs_res_scale = 1.25
sbs_native_rt = 0
sbs_aa_mode = taa
vr_hbao = 0
vr_resample_mode = bicubic_sharp
vr_taa_sharpness = 1.35
vr_lod_scale = 2.0
vr_mip_bias = -0.50
vr_anisotropy = 8
vr_reticle = 0
reticle_scale = 0.50
reticle_depth_m = 20.0
auto_first_person = 1
sbs_asym_fov = 0
haptic_scale = 0.65
controller_shortcuts = 0
vr_hud = 0
vr_hud_scale = 1.25
vr_hud_depth_m = 3.0
vr_hud_mask_center = 0
vr_weapon_6dof = 0
vr_weapon_y_offset = -0.18

[paths]
dump_dir = D:\CustomDumps
)";
    swbfvr::config::parse_ini(sample, cfg);
    check(!cfg.enabled, "config enabled=0");
    check(cfg.theater, "config theater=true");
    check(!cfg.research, "config research=off");
    check(cfg.virtual_gamepad, "config virtual_gamepad=1");
    check(near_f(cfg.theater_width_m, 3.5f), "config theater_width_m=3.5");
    check(near_f(cfg.theater_distance_m, 2.75f), "config theater_distance_m=2.75");
    check(near_f(cfg.theater_height_m, 0.25f), "config theater_height_m=0.25");
    check(near_f(cfg.vr_scale, 0.90f), "config vr_scale=0.90");
    check(cfg.vr_delay == 1, "config vr_delay=1");
    check(cfg.stereo_delay == 2, "config stereo_delay=2");
    check(cfg.stereo_asym_fov, "config stereo_asym_fov=1");
    check(cfg.head_aim, "config aim_mode=hand enables head_aim");
    check(cfg.aim_mode == "hand", "config aim_mode=hand");
    check(near_f(cfg.hand_pitch_offset_deg, -7.5f), "config hand_pitch_offset_deg=-7.5");
    check(near_f(cfg.vr_res_scale, 1.75f), "config vr_res_scale=1.75");
    check(near_f(cfg.vr_sharpen, 0.35f), "config vr_sharpen=0.35");
    check(!cfg.mono_taa, "config mono_taa=0");
    check(near_f(cfg.sbs_res_scale, 1.25f), "config sbs_res_scale=1.25");
    check(!cfg.sbs_native_rt, "config sbs_native_rt=0");
    check(cfg.sbs_aa_mode == "taa", "config sbs_aa_mode=taa");
    check(!cfg.vr_hbao, "config vr_hbao=0");
    check(cfg.vr_resample_mode == "bicubic_sharp", "config vr_resample_mode=bicubic_sharp");
    check(near_f(cfg.vr_taa_sharpness, 1.35f), "config vr_taa_sharpness=1.35");
    check(near_f(cfg.vr_lod_scale, 2.0f), "config vr_lod_scale=2.0");
    check(near_f(cfg.vr_mip_bias, -0.50f), "config vr_mip_bias=-0.50");
    check(cfg.vr_anisotropy == 8, "config vr_anisotropy=8");
    check(!cfg.vr_reticle, "config vr_reticle=0");
    check(near_f(cfg.reticle_scale, 0.50f), "config reticle_scale=0.50");
    check(near_f(cfg.reticle_depth_m, 20.0f), "config reticle_depth_m=20.0");
    check(cfg.auto_first_person, "config auto_first_person=1");
    check(!cfg.sbs_asym_fov, "config sbs_asym_fov=0");
    check(near_f(cfg.haptic_scale, 0.65f), "config haptic_scale=0.65");
    check(!cfg.controller_shortcuts, "config controller_shortcuts=0");
    check(!cfg.vr_hud, "config vr_hud=0");
    check(near_f(cfg.vr_hud_scale, 1.25f), "config vr_hud_scale=1.25");
    check(near_f(cfg.vr_hud_depth_m, 3.0f), "config vr_hud_depth_m=3.0");
    check(!cfg.vr_hud_mask_center, "config vr_hud_mask_center=0");
    check(!cfg.vr_weapon_6dof, "config vr_weapon_6dof=0");
    check(near_f(cfg.vr_weapon_y_offset, -0.18f), "config vr_weapon_y_offset=-0.18");
    check(cfg.dump_dir == R"(D:\CustomDumps)", "config dump_dir");

    // Key-order invariance: head_aim = 1 after aim_mode = hand must not clobber hand mode,
    // while head_aim = 0 still disables aim_mode.
    swbfvr::config::Config cfg_rev{};
    swbfvr::config::parse_ini("aim_mode = hand\nhead_aim = 1\n", cfg_rev);
    check(cfg_rev.head_aim && cfg_rev.aim_mode == "hand",
          "config head_aim=1 after aim_mode=hand preserves hand");
    swbfvr::config::parse_ini("head_aim = 0\n", cfg_rev);
    check(!cfg_rev.head_aim && cfg_rev.aim_mode == "off",
          "config head_aim=0 disables aim_mode");
    swbfvr::config::parse_ini("head_aim = 1\n", cfg_rev);
    check(cfg_rev.head_aim && cfg_rev.aim_mode == "head",
          "config head_aim=1 re-enables head from off");
}

void test_aob_scanner() {
    const std::vector<uint8_t> buf = {
        0x48, 0x89, 0x5C, 0x24, 0x08,
        0x48, 0x8B, 0x05, 0x12, 0x34, 0x56, 0x00,
        0x48, 0x85, 0xC0, 0x74, 0x10
    };
    const auto hit1 = swbfvr::mem::aob_scan(buf.data(), buf.size(), "48 8B 05 ?? ?? ?? ?? 48 85 C0");
    check(hit1.has_value() && *hit1 == 5, "aob_scan wildcard match at offset 5");

    const auto hit2 = swbfvr::mem::aob_scan(buf.data(), buf.size(), "48 89 5C ? 08");
    check(hit2.has_value() && *hit2 == 0, "aob_scan single ? match at offset 0");

    const auto miss = swbfvr::mem::aob_scan(buf.data(), buf.size(), "CC CC CC CC");
    check(!miss.has_value(), "aob_scan miss");

    const auto bad = swbfvr::mem::aob_scan(buf.data(), buf.size(), "48 8Z");
    check(!bad.has_value(), "aob_scan invalid hex rejected");
}

void test_vr_math() {
    const float yaw = 1.5707963f;  // +90 deg
    const swbfvr::math::Quat q = swbfvr::math::quat_from_yaw_rad(yaw);
    const float extracted = swbfvr::math::extract_yaw_rad(q);
    check(near_f(extracted, yaw, 1e-3f), "extract_yaw_rad matches quat_from_yaw_rad");

    swbfvr::math::Vec3 qpos{};
    swbfvr::math::Quat qori{};
    swbfvr::math::compute_theater_quad_pose({1.0f, 1.5f, 2.0f}, 0.0f, 2.5f, 0.25f, qpos, qori);
    check(near_f(qpos.x, 1.0f) && near_f(qpos.y, 1.75f) && near_f(qpos.z, -0.5f),
          "compute_theater_quad_pose forward -Z at yaw=0");
    check(near_f(qori.w, 1.0f), "compute_theater_quad_pose identity orientation at yaw=0");

    // Verify pitch +30 deg rotates (0,0,-1) to (0, +0.5, -0.866)
    const swbfvr::math::Quat q_p30 = swbfvr::math::quat_from_pitch_rad(0.52359877f);
    const swbfvr::math::Vec3 fwd_p30 = swbfvr::math::rotate_vec3(q_p30, {0.0f, 0.0f, -1.0f});
    check(near_f(fwd_p30.x, 0.0f, 1e-4f) &&
          near_f(fwd_p30.y, 0.5f, 1e-4f) &&
          near_f(fwd_p30.z, -0.8660254f, 1e-4f),
          "quat_from_pitch_rad(+30deg) looks up");

    // Multi-axis Euler Y-X-Z round-trip
    const float test_y = 0.72f;
    const float test_p = -0.38f;
    const float test_r = 0.21f;
    const swbfvr::math::Quat q_yxz = swbfvr::math::mul(
        swbfvr::math::mul(swbfvr::math::quat_from_yaw_rad(test_y),
                          swbfvr::math::quat_from_pitch_rad(test_p)),
        swbfvr::math::quat_from_roll_rad(test_r));
    float out_y = 0.0f, out_p = 0.0f, out_r = 0.0f;
    swbfvr::math::extract_euler_yxz(q_yxz, out_y, out_p, out_r);
    check(near_f(out_y, test_y, 1e-4f) &&
          near_f(out_p, test_p, 1e-4f) &&
          near_f(out_r, test_r, 1e-4f),
          "extract_euler_yxz round-trip");

    // Angle wrap helpers
    constexpr float kPi = 3.14159265359f;
    check(near_f(swbfvr::math::wrap_angle_pi(-3.0f * kPi + 0.2f), -kPi + 0.2f, 1e-4f),
          "wrap_angle_pi negative wrap");
    check(near_f(swbfvr::math::wrap_angle_pi(2.5f * kPi), 0.5f * kPi, 1e-4f),
          "wrap_angle_pi positive wrap");
    check(near_f(swbfvr::math::wrap_angle_2pi(-0.1f), 2.0f * kPi - 0.1f, 1e-4f),
          "wrap_angle_2pi negative wrap");
    check(near_f(swbfvr::math::wrap_angle_2pi(2.5f * kPi), 0.5f * kPi, 1e-4f),
          "wrap_angle_2pi positive wrap");
}

void test_controller_xinput_map() {
    swbfvr::xr::ControllerState st{};
    st.active = true;
    st.a = true;
    st.x = true;
    st.left_grip = 1.0f;
    st.right_trigger = 0.5f;
    st.move_x = -1.0f;
    st.move_y = 1.0f;

    const XINPUT_GAMEPAD gp = swbfvr::xr::map_to_xinput(st);
    check((gp.wButtons & XINPUT_GAMEPAD_A) != 0, "map_to_xinput A");
    check((gp.wButtons & XINPUT_GAMEPAD_X) != 0, "map_to_xinput X");
    check((gp.wButtons & XINPUT_GAMEPAD_LEFT_SHOULDER) != 0, "map_to_xinput LB from grip");
    check((gp.wButtons & XINPUT_GAMEPAD_B) == 0, "map_to_xinput B unset");
    check(gp.bRightTrigger >= 127 && gp.bRightTrigger <= 128, "map_to_xinput RT half");
    check(gp.sThumbLX == -32767 && gp.sThumbLY == 32767, "map_to_xinput left stick");
}

void test_logger() {
    const std::filesystem::path p = std::filesystem::temp_directory_path() / "swbfvr_unit_test_log.txt";
    std::error_code ec;
    std::filesystem::remove(p, ec);

    swbfvr::log::init(p);
    swbfvr::log::write("logger probe %d", 42);
    swbfvr::log::shutdown();

    check(std::filesystem::exists(p, ec), "logger created file");
    std::ifstream ifs(p, std::ios::binary);
    std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    ifs.close();
    std::filesystem::remove(p, ec);
    check(content.find("logger probe 42") != std::string::npos, "logger wrote formatted message");
}

void test_orthonormal_matrix() {
    const float id[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        10.0f, 20.0f, 30.0f, 1.0f,
    };
    check(swbfvr::engine::is_orthonormal_transform4x4(id), "identity+translation is orthonormal");

    const float bad[16] = {
        2.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
    };
    check(!swbfvr::engine::is_orthonormal_transform4x4(bad), "scaled matrix rejected");

    const float fb_linear[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        10.0f, 20.0f, 30.0f, 0.0f,
    };
    check(swbfvr::engine::is_orthonormal_transform4x4(fb_linear), "Frostbite LinearTransform (w=0) is orthonormal");

    const float bad_col3[16] = {
        1.0f, 0.0f, 0.0f, 0.5f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 0.0f,
    };
    check(!swbfvr::engine::is_orthonormal_transform4x4(bad_col3), "non-zero perspective col3 rejected");
}

void test_stereo_math() {
    // 1. compose_vr_camera_transform identity preserves basis and adds scaled world offset
    const float game_tf[16] = {
        0.0f, 0.0f, -1.0f, 0.0f,   // Right_g = -Z
        0.0f, 1.0f,  0.0f, 0.0f,   // Up_g    = +Y
        1.0f, 0.0f,  0.0f, 0.0f,   // Back_g  = +X
        10.0f, 20.0f, 30.0f, 0.0f, // Pos_g
    };
    float out_id[16]{};
    swbfvr::math::compose_vr_camera_transform(
        game_tf, {0.5f, 0.1f, -0.2f}, {0.0f, 0.0f, 0.0f, 1.0f}, 2.0f, out_id);
    check(near_f(out_id[0], 0.0f) && near_f(out_id[2], -1.0f), "compose identity preserves Right_g");
    check(near_f(out_id[12], 10.0f - 0.4f), "compose translated X via Back_g");
    check(near_f(out_id[13], 20.0f + 0.2f), "compose translated Y via Up_g");
    check(near_f(out_id[14], 30.0f - 1.0f), "compose translated Z via Right_g");
    check(near_f(out_id[15], 0.0f), "compose preserves Frostbite w=0");

    // +90 deg yaw left turns eye +X into -Z_local (Back_g inverted -> -Back_g)
    const swbfvr::math::Quat yaw90 = swbfvr::math::quat_from_yaw_rad(1.5707963f);
    float out_rot[16]{};
    swbfvr::math::compose_vr_camera_transform(
        game_tf, {0.0f, 0.0f, 0.0f}, yaw90, 1.0f, out_rot);
    check(swbfvr::engine::is_orthonormal_transform4x4(
        std::array<float,16>{out_rot[0],out_rot[1],out_rot[2],0,
                             out_rot[4],out_rot[5],out_rot[6],0,
                             out_rot[8],out_rot[9],out_rot[10],0,
                             out_rot[12],out_rot[13],out_rot[14],1}.data()),
          "compose rotated basis remains orthonormal");

    // 2. Asymmetric Frostbite reversed-Z projection * inverse == Identity
    constexpr float kDegToRad = 0.0174532925f;
    swbfvr::math::Mat4 p{}, p_inv{};
    swbfvr::math::build_frostbite_asym_projection(
        -60.0f * kDegToRad, 45.0f * kDegToRad, 45.0f * kDegToRad, -50.0f * kDegToRad,
        5.0e-6f, 0.1f, p, p_inv);
    const swbfvr::math::Mat4 prod = swbfvr::math::mat4_mul(p, p_inv);
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            const float expected = (r == c) ? 1.0f : 0.0f;
            check(near_f(prod.m[r * 4 + c], expected, 1e-4f), "P * P_inv == I");
        }
    }

    const swbfvr::math::Mat4 pt = swbfvr::math::mat4_transpose(p);
    check(near_f(pt.m[3 * 4 + 2], p.m[2 * 4 + 3]), "mat4_transpose swaps (2,3) and (3,2)");

    // 3. Native Frostbite RenderView input scalars match asymmetric and symmetric projections
    const auto pp_asym = swbfvr::math::compute_frostbite_proj_params(
        -60.0f * kDegToRad, 45.0f * kDegToRad, 45.0f * kDegToRad, -50.0f * kDegToRad);
    const float sy_nat = 1.0f / std::tan(pp_asym.fov_y_rad * 0.5f);
    const float sx_nat = sy_nat / pp_asym.aspect;
    check(near_f(sy_nat, p.m[5], 1e-4f), "native fovY matches proj sy");
    check(near_f(sx_nat, p.m[0], 1e-4f), "native aspect matches proj sx");
    check(near_f(1.0f / std::tan(pp_asym.fov_x_rad * 0.5f), p.m[0], 1e-4f), "native fovX matches proj sx");
    check(near_f(2.0f * pp_asym.off_x, p.m[8], 1e-4f), "native off_x matches proj ox");
    check(near_f(2.0f * pp_asym.off_y, p.m[9], 1e-4f), "native off_y matches proj oy");

    const auto pp_sym = swbfvr::math::compute_frostbite_proj_params(
        -60.0f * kDegToRad, 60.0f * kDegToRad, 50.0f * kDegToRad, -50.0f * kDegToRad);
    swbfvr::math::Mat4 ps{}, ps_inv{};
    swbfvr::math::build_frostbite_asym_projection(
        -60.0f * kDegToRad, 60.0f * kDegToRad, 50.0f * kDegToRad, -50.0f * kDegToRad,
        0.0f, 0.1f, ps, ps_inv);
    check(near_f(pp_sym.off_x, 0.0f, 1e-5f), "symmetric FOV has off_x=0");
    check(near_f(pp_sym.off_y, 0.0f, 1e-5f), "symmetric FOV has off_y=0");
    check(near_f(1.0f / std::tan(pp_sym.fov_y_rad * 0.5f), ps.m[5], 1e-4f), "symmetric fovY matches proj sy");
    check(near_f(1.0f / (std::tan(pp_sym.fov_y_rad * 0.5f) * pp_sym.aspect), ps.m[0], 1e-4f), "symmetric sx matches proj sx");

    // Symmetric Vision Pro HUD-safe FOV (-60, +60, +50, -50) projects optical axis (0,0,-1) to exact NDC (0,0)
    // whereas asymmetric (+45, -50) shifts NDC_y > +0.08 above center.
    check(near_f(-ps.m[8], 0.0f, 1e-5f) && near_f(-ps.m[9], 0.0f, 1e-5f),
          "symmetric FOV optical axis projects to exact NDC (0,0)");
    const auto pp_vp_v = swbfvr::math::compute_frostbite_proj_params(
        -60.0f * kDegToRad, 60.0f * kDegToRad, 45.0f * kDegToRad, -50.0f * kDegToRad);
    swbfvr::math::Mat4 p_vp{}, p_vp_inv{};
    swbfvr::math::build_frostbite_asym_projection(
        -60.0f * kDegToRad, 60.0f * kDegToRad, 45.0f * kDegToRad, -50.0f * kDegToRad,
        0.0f, 0.1f, p_vp, p_vp_inv);
    check(near_f(pp_vp_v.off_x, 0.0f, 1e-5f), "Vision Pro asym-V FOV has off_x=0");
    check(near_f(2.0f * pp_vp_v.off_y, p_vp.m[9], 1e-4f), "Vision Pro asym-V FOV off_y matches proj oy");
    check(-p_vp.m[9] > 0.08f, "asymmetric vertical FOV (+45/-50) shifts optical axis >+0.08 NDC above HUD");
    check(near_f(1.0f / std::tan(pp_vp_v.fov_y_rad * 0.5f), p_vp.m[5], 1e-4f), "Vision Pro asym-V FOV fovY matches proj sy");

    // Asymmetric Vision Pro stereo FOV (-60,+45,+45,-50) vs (-45,+60,+45,-50):
    // Optical reticle UV = (0.5 - off_x, 0.5 + off_y) stays aligned across both eyes (u_L + u_R == 1.0, v_L == v_R)
    const auto pp_l = swbfvr::math::compute_frostbite_proj_params(
        -60.0f * kDegToRad, 45.0f * kDegToRad, 45.0f * kDegToRad, -50.0f * kDegToRad);
    const auto pp_r = swbfvr::math::compute_frostbite_proj_params(
        -45.0f * kDegToRad, 60.0f * kDegToRad, 45.0f * kDegToRad, -50.0f * kDegToRad);
    const float expected_2off_l =
        (std::tan(45.0f * kDegToRad) + std::tan(-60.0f * kDegToRad)) /
        (std::tan(45.0f * kDegToRad) - std::tan(-60.0f * kDegToRad));
    const float expected_2off_r =
        (std::tan(60.0f * kDegToRad) + std::tan(-45.0f * kDegToRad)) /
        (std::tan(60.0f * kDegToRad) - std::tan(-45.0f * kDegToRad));
    check(near_f(2.0f * pp_l.off_x, expected_2off_l, 1e-5f) && pp_l.off_x < 0.0f,
          "Vision Pro Left off_x negative and matches tan formula");
    check(near_f(2.0f * pp_r.off_x, expected_2off_r, 1e-5f) && pp_r.off_x > 0.0f,
          "Vision Pro Right off_x positive and matches tan formula");
    const float ret_u_l = 0.5f - pp_l.off_x;
    const float ret_v_l = 0.5f + pp_l.off_y;
    const float ret_u_r = 0.5f - pp_r.off_x;
    const float ret_v_r = 0.5f + pp_r.off_y;
    check(near_f(ret_u_l + ret_u_r, 1.0f, 1e-4f), "asymmetric Vision Pro reticle U mirrors across eyes");
    check(near_f(ret_v_l, ret_v_r, 1e-4f), "asymmetric Vision Pro reticle V matches across eyes");
    check(ret_u_l > 0.5f && ret_u_r < 0.5f && ret_v_l < 0.5f, "optical axis reticle UV shifts inward & upward in asym Vision Pro FOV");

    // Pitched +45 deg upright camera: world-up yaw produces zero roll (right.y == 0)
    // and leveled room translation produces zero vertical drift when moving Z.
    const float c45 = std::cos(45.0f * kDegToRad);
    const float s45 = std::sin(45.0f * kDegToRad);
    const float pitched_tf[16] = {
        1.0f,  0.0f, 0.0f, 0.0f,
        0.0f,   c45,  s45, 0.0f,
        0.0f,  -s45,  c45, 0.0f,
        10.0f, 20.0f, 30.0f, 0.0f,
    };
    const swbfvr::math::Quat yaw15 = swbfvr::math::quat_from_yaw_rad(15.0f * kDegToRad);
    float out_pitched[16]{};
    swbfvr::math::compose_vr_camera_transform(
        pitched_tf, {0.032f, 0.0f, 0.2f}, yaw15, 1.0f, out_pitched);
    check(std::fabs(out_pitched[1]) < 1e-4f, "pitched upright camera keeps zero roll on head yaw");
    check(near_f(out_pitched[13], 20.0f, 1e-4f), "pitched upright camera keeps leveled IPD/room height");

    // 3D-to-eye UV projection: optical center at infinity, 12m stereo convergence, off-axis hand reticle, behind camera
    float uv_inf_u = 0.0f, uv_inf_v = 0.0f;
    const swbfvr::math::Quat q_id{0.0f, 0.0f, 0.0f, 1.0f};
    check(swbfvr::math::project_world_point_to_eye_uv(
              {0.0f, 0.0f, -10000.0f}, {0.0f, 0.0f, 0.0f}, q_id,
              -60.0f * kDegToRad, 45.0f * kDegToRad, 45.0f * kDegToRad, -50.0f * kDegToRad,
              uv_inf_u, uv_inf_v) &&
              near_f(uv_inf_u, ret_u_l, 1e-4f) && near_f(uv_inf_v, ret_v_l, 1e-4f),
          "project_world_point_to_eye_uv at infinity matches asymmetric optical axis");

    float uv_12l_u = 0.0f, uv_12l_v = 0.0f;
    float uv_12r_u = 0.0f, uv_12r_v = 0.0f;
    check(swbfvr::math::project_world_point_to_eye_uv(
              {0.0f, 0.0f, -12.0f}, {-0.032f, 0.0f, 0.0f}, q_id,
              -60.0f * kDegToRad, 45.0f * kDegToRad, 45.0f * kDegToRad, -50.0f * kDegToRad,
              uv_12l_u, uv_12l_v) &&
              swbfvr::math::project_world_point_to_eye_uv(
                  {0.0f, 0.0f, -12.0f}, {0.032f, 0.0f, 0.0f}, q_id,
                  -45.0f * kDegToRad, 60.0f * kDegToRad, 45.0f * kDegToRad, -50.0f * kDegToRad,
                  uv_12r_u, uv_12r_v) &&
              (uv_12l_u > ret_u_l) && (uv_12r_u < ret_u_r) && near_f(uv_12l_v, uv_12r_v, 1e-4f),
          "12m target shows inward stereo convergence disparity (u_L > u_L_inf, u_R < u_R_inf)");

    // Decoupled off-axis hand point (+10 deg right of center) shifts reticle right in eye space
    float uv_hand_u = 0.0f, uv_hand_v = 0.0f;
    const float hx = 12.0f * std::sin(10.0f * kDegToRad);
    const float hz = -12.0f * std::cos(10.0f * kDegToRad);
    check(swbfvr::math::project_world_point_to_eye_uv(
              {hx, 0.0f, hz}, {0.0f, 0.0f, 0.0f}, q_id,
              -60.0f * kDegToRad, 45.0f * kDegToRad, 45.0f * kDegToRad, -50.0f * kDegToRad,
              uv_hand_u, uv_hand_v) &&
              uv_hand_u > uv_inf_u + 0.05f,
          "off-axis hand point projects right of optical center");

    // Behind-camera point is rejected
    float uv_back_u = 0.0f, uv_back_v = 0.0f;
    check(!swbfvr::math::project_world_point_to_eye_uv(
              {0.0f, 0.0f, 2.0f}, {0.0f, 0.0f, 0.0f}, q_id,
              -60.0f * kDegToRad, 45.0f * kDegToRad, 45.0f * kDegToRad, -50.0f * kDegToRad,
              uv_back_u, uv_back_v),
          "behind-camera point rejected");

    // Decoupled compose_vr_camera_transform with large pitch differential clamps cleanly
    const swbfvr::math::Quat q_dec = swbfvr::math::mul(
        swbfvr::math::quat_from_yaw_rad(1.5707963f),
        swbfvr::math::quat_from_pitch_rad(-80.0f * kDegToRad));
    float out_dec[16]{};
    swbfvr::math::compose_vr_camera_transform(pitched_tf, {0.0f, 0.0f, 0.0f}, q_dec, 1.0f, out_dec);
    check(swbfvr::engine::is_orthonormal_transform4x4(
              std::array<float, 16>{out_dec[0], out_dec[1], out_dec[2], 0,
                                    out_dec[4], out_dec[5], out_dec[6], 0,
                                    out_dec[8], out_dec[9], out_dec[10], 0,
                                    out_dec[12], out_dec[13], out_dec[14], 1}.data()),
          "decoupled +90deg yaw and -80deg pitch remains orthonormal and clamped");

    // Finite asymmetric projection matrix -> Frostbite Frustum::initFromMatrix planes recover exact FOV angles
    {
        const float l = -60.0f * kDegToRad;
        const float r = 45.0f * kDegToRad;
        const float u = 45.0f * kDegToRad;
        const float d = -50.0f * kDegToRad;
        const swbfvr::math::FrostbiteProjParams pp = swbfvr::math::compute_frostbite_proj_params(l, r, u, d);
        const float sy = 1.0f / std::tan(0.5f * pp.fov_y_rad);
        const float sx = sy / pp.aspect;
        const float ox = 2.0f * pp.off_x;
        const float oy = 2.0f * pp.off_y;
        // Plane formulas from Frustum::initFromMatrix (0x143325170) for col0=[sx,0,ox,0], col1=[0,sy,oy,0], col3=[0,0,-1,0]
        const float angle_r = std::atan((ox + 1.0f) / sx);
        const float angle_l = std::atan((ox - 1.0f) / sx);
        const float angle_u = std::atan((oy + 1.0f) / sy);
        const float angle_d = std::atan((oy - 1.0f) / sy);
        check(near_f(angle_l, l, 1e-4f) && near_f(angle_r, r, 1e-4f) &&
                  near_f(angle_u, u, 1e-4f) && near_f(angle_d, d, 1e-4f),
              "Frustum::initFromMatrix planes recover exact asymmetric Vision Pro FOV angles");
    }
}

void test_engine_offsets() {
    static_assert(swbfvr::engine::offsets::kWvdMainView == 0x00C0, "kWvdMainView offset");
    static_assert(swbfvr::engine::offsets::kWvdCullView == 0x05F0, "kWvdCullView offset");
    static_assert(swbfvr::engine::offsets::kWvdPrevView == 0x0B20, "kWvdPrevView offset");
    static_assert(swbfvr::engine::offsets::kWvdShadowCullView == 0x1050, "kWvdShadowCullView offset");
    static_assert(swbfvr::engine::offsets::kWvdForegroundView == 0x1580, "kWvdForegroundView offset");
    static_assert(swbfvr::engine::offsets::kWvdOutputColor == 0x0038, "kWvdOutputColor offset");
    static_assert(swbfvr::engine::offsets::kWvdOutputDepth == 0x0040, "kWvdOutputDepth offset");
    static_assert(swbfvr::engine::offsets::kDx11TextureD3D11ResourceOffset == 0x00A0, "kDx11TextureD3D11ResourceOffset");
    static_assert(swbfvr::engine::offsets::kDx11RtvWidthOffset == 0x0014, "kDx11RtvWidthOffset");
    static_assert(swbfvr::engine::offsets::kRvNearPlane == 0x00FC, "kRvNearPlane offset");
    static_assert(swbfvr::engine::offsets::kRvFarPlane == 0x0100, "kRvFarPlane offset");
    static_assert(swbfvr::engine::offsets::kRvInfiniteFarPlane == 0x0120, "kRvInfiniteFarPlane offset");
    static_assert(swbfvr::engine::offsets::kRvReversedZ == 0x0121, "kRvReversedZ offset");
    static_assert(swbfvr::engine::offsets::kRvFrustum == 0x0140, "kRvFrustum offset");
    static_assert(swbfvr::engine::offsets::kDx11RtvD3D11Rtv0Offset == 0x0050, "kDx11RtvD3D11Rtv0Offset");
    check(swbfvr::engine::offsets::kWvdMainView == 0x00C0, "kWvdMainView == 0xC0");
    check(swbfvr::engine::offsets::kWvdCullView == 0x05F0, "kWvdCullView == 0x5F0");
    check(swbfvr::engine::offsets::kWvdPrevView == 0x0B20, "kWvdPrevView == 0xB20");
    check(swbfvr::engine::offsets::kWvdShadowCullView == 0x1050, "kWvdShadowCullView == 0x1050");
    check(swbfvr::engine::offsets::kWvdForegroundView == 0x1580, "kWvdForegroundView == 0x1580");
    check(swbfvr::engine::offsets::kWvdOutputColor == 0x0038, "kWvdOutputColor == 0x38");
    check(swbfvr::engine::offsets::kWvdOutputDepth == 0x0040, "kWvdOutputDepth == 0x40");
    check(swbfvr::engine::offsets::kRvNearPlane == 0x00FC, "kRvNearPlane == 0xFC");
    check(swbfvr::engine::offsets::kRvFarPlane == 0x0100, "kRvFarPlane == 0x100");
    check(swbfvr::engine::offsets::kRvInfiniteFarPlane == 0x0120, "kRvInfiniteFarPlane == 0x120");
    check(swbfvr::engine::offsets::kRvReversedZ == 0x0121, "kRvReversedZ == 0x121");
    check(swbfvr::engine::offsets::kRvFrustum == 0x0140, "kRvFrustum == 0x140");
    check(swbfvr::engine::offsets::kDx11TextureD3D11ResourceOffset == 0x00A0, "kDx11TextureD3D11ResourceOffset == 0xA0");
    check(swbfvr::engine::offsets::kDx11RtvWidthOffset == 0x0014, "kDx11RtvWidthOffset == 0x14");
    check(swbfvr::engine::offsets::kDx11RtvD3D11Rtv0Offset == 0x0050, "kDx11RtvD3D11Rtv0Offset == 0x50");
    check(swbfvr::engine::offsets::kBuildSkyQuadFn == 0x14401F0E0ull, "kBuildSkyQuadFn");
    check(swbfvr::engine::offsets::kPhysicalSkyAerialPerspFn == 0x144021F70ull, "kPhysicalSkyAerialPerspFn");
    check(swbfvr::engine::offsets::kScreenQuadEyeVecFn == 0x143EB2560ull, "kScreenQuadEyeVecFn");
    static_assert(swbfvr::engine::offsets::kFrustumCornersOffset == 0x0060, "kFrustumCornersOffset");
    static_assert(swbfvr::engine::offsets::kPhysSkyCbRayTL == 0x0318, "kPhysSkyCbRayTL");
    static_assert(swbfvr::engine::offsets::kPhysSkyCbRayTR == 0x0328, "kPhysSkyCbRayTR");
    static_assert(swbfvr::engine::offsets::kPhysSkyCbRayBL == 0x0338, "kPhysSkyCbRayBL");
    static_assert(swbfvr::engine::offsets::kPhysSkyCbRayBR == 0x0348, "kPhysSkyCbRayBR");
    static_assert(swbfvr::engine::offsets::kAerialPerspShaderHash == 0xF7360720u, "kAerialPerspShaderHash");
    static_assert(swbfvr::engine::offsets::kWrsSoldierRenderFirstPersonTransformEnable == 0x0479, "kWrsSoldierRenderFirstPersonTransformEnable");
    static_assert(swbfvr::engine::offsets::kWvdFirstPersonTransform == 0x1AC0, "kWvdFirstPersonTransform");
    static_assert(swbfvr::engine::offsets::kWvdPrevFirstPersonTransform == 0x1B50, "kWvdPrevFirstPersonTransform");
    check(swbfvr::engine::offsets::kSetupFirstPersonRenderViewFn == 0x1442DBDE0ull, "kSetupFirstPersonRenderViewFn");
    check(swbfvr::engine::offsets::kSetupFirstPersonRenderViewBaseFn == 0x143B5DDA0ull, "kSetupFirstPersonRenderViewBaseFn");
    check(swbfvr::engine::offsets::kRvSetTransformFn == 0x143E42CF0ull, "kRvSetTransformFn");
    check(swbfvr::engine::offsets::kRvSetViewportOffsetFn == 0x143E42DB0ull, "kRvSetViewportOffsetFn");
    check(swbfvr::engine::offsets::kBuildSkyQuadFn == 0x14401F0E0ull, "kBuildSkyQuadFn runtime");
    check(swbfvr::engine::offsets::kPhysicalSkyAerialPerspFn == 0x144021F70ull, "kPhysicalSkyAerialPerspFn runtime");
    check(swbfvr::engine::offsets::kScreenQuadEyeVecFn == 0x143EB2560ull, "kScreenQuadEyeVecFn runtime");
    check(swbfvr::engine::offsets::kFrustumCornersOffset == 0x0060, "kFrustumCornersOffset runtime");
    check(swbfvr::engine::offsets::kPhysSkyCbRayTL == 0x0318 &&
              swbfvr::engine::offsets::kPhysSkyCbRayTR == 0x0328 &&
              swbfvr::engine::offsets::kPhysSkyCbRayBL == 0x0338 &&
              swbfvr::engine::offsets::kPhysSkyCbRayBR == 0x0348,
          "kPhysSkyCbRay* runtime");
    check(swbfvr::engine::offsets::kAerialPerspShaderHash == 0xF7360720u, "kAerialPerspShaderHash runtime");
}

void test_projective_sky_rays() {
    constexpr float kDegToRad = 0.017453292519943295f;
    constexpr float kRadToDeg = 57.29577951308232f;
    constexpr float kNear = 0.1f;
    constexpr float kFar = 1000.0f;

    auto build_corners = [&](float l_deg, float r_deg, float u_deg, float d_deg) {
        const float tl = std::tan(l_deg * kDegToRad);
        const float tr = std::tan(r_deg * kDegToRad);
        const float tu = std::tan(u_deg * kDegToRad);
        const float td = std::tan(d_deg * kDegToRad);
        std::array<float, 32> c{};
        auto set_corner = [&](int idx, float x, float y, float z) {
            c[idx * 4 + 0] = x;
            c[idx * 4 + 1] = y;
            c[idx * 4 + 2] = z;
            c[idx * 4 + 3] = 0.0f;
        };
        set_corner(0, tl * kNear, td * kNear, -kNear);  // BL near
        set_corner(1, tl * kFar,  td * kFar,  -kFar);   // BL far
        set_corner(2, tl * kNear, tu * kNear, -kNear);  // TL near
        set_corner(3, tl * kFar,  tu * kFar,  -kFar);   // TL far
        set_corner(4, tr * kNear, td * kNear, -kNear);  // BR near
        set_corner(5, tr * kFar,  td * kFar,  -kFar);   // BR far
        set_corner(6, tr * kNear, tu * kNear, -kNear);  // TR near
        set_corner(7, tr * kFar,  tu * kFar,  -kFar);   // TR far
        return c;
    };

    auto vec_len = [](const swbfvr::math::Vec3& v) -> float {
        return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    };
    auto norm3 = [&](const swbfvr::math::Vec3& v) -> swbfvr::math::Vec3 {
        const float n = vec_len(v);
        return {v.x / n, v.y / n, v.z / n};
    };

    // 1. Symmetric F8 frustum: ratio == 1.0, unit rays
    {
        const auto c_sym = build_corners(-60.0f, 60.0f, 50.0f, -50.0f);
        swbfvr::math::Vec3 bl{}, br{}, tr{}, tl{};
        float ratio = 0.0f;
        check(swbfvr::math::compute_projective_frustum_corner_rays(c_sym.data(), bl, br, tr, tl, &ratio),
              "symmetric projective sky rays succeed");
        check(near_f(ratio, 1.0f, 1e-4f), "symmetric frustum ratio == 1.0");
        check(near_f(vec_len(bl), 1.0f, 1e-4f) && near_f(vec_len(br), 1.0f, 1e-4f) &&
                  near_f(vec_len(tr), 1.0f, 1e-4f) && near_f(vec_len(tl), 1.0f, 1e-4f),
              "symmetric projective rays have unit length");
    }

    // 2. Asymmetric Vision Pro Left & Right frustums
    const auto c_l = build_corners(-60.0f, 45.0f, 45.0f, -50.0f);
    const auto c_r = build_corners(-45.0f, 60.0f, 45.0f, -50.0f);
    swbfvr::math::Vec3 l_bl{}, l_br{}, l_tr{}, l_tl{};
    swbfvr::math::Vec3 r_bl{}, r_br{}, r_tr{}, r_tl{};
    float ratio_l = 0.0f, ratio_r = 0.0f;
    check(swbfvr::math::compute_projective_frustum_corner_rays(c_l.data(), l_bl, l_br, l_tr, l_tl, &ratio_l) &&
              swbfvr::math::compute_projective_frustum_corner_rays(c_r.data(), r_bl, r_br, r_tr, r_tl, &ratio_r),
          "asymmetric Vision Pro projective sky rays succeed");
    check(ratio_l > 1.34f && ratio_r > 1.34f, "asymmetric corner length ratio > 1.34");
    for (const auto& v : {l_bl, l_br, l_tr, l_tl, r_bl, r_br, r_tr, r_tl}) {
        const float len = vec_len(v);
        check(len > 0.5f && len <= 1.0001f, "projective corner ray length bounded in (0.5, 1.0]");
    }

    auto interp_quad_angles = [&](float l_deg, float r_deg, float u_deg, float d_deg,
                                  const swbfvr::math::Vec3& v0, const swbfvr::math::Vec3& v1,
                                  const swbfvr::math::Vec3& v2, const swbfvr::math::Vec3& v3,
                                  float ax_deg, float ay_deg, float& out_sx_deg, float& out_sy_deg) {
        const float tl = std::tan(l_deg * kDegToRad);
        const float tr = std::tan(r_deg * kDegToRad);
        const float tu = std::tan(u_deg * kDegToRad);
        const float td = std::tan(d_deg * kDegToRad);
        const float u = (std::tan(ax_deg * kDegToRad) - tl) / (tr - tl);
        const float v = (std::tan(ay_deg * kDegToRad) - td) / (tu - td);
        swbfvr::math::Vec3 ray{};
        if (u >= v) {
            const float w0 = 1.0f - u;
            const float w1 = u - v;
            const float w2 = v;
            ray = {w0 * v0.x + w1 * v1.x + w2 * v2.x,
                   w0 * v0.y + w1 * v1.y + w2 * v2.y,
                   w0 * v0.z + w1 * v1.z + w2 * v2.z};
        } else {
            const float w0 = 1.0f - v;
            const float w2 = u;
            const float w3 = v - u;
            ray = {w0 * v0.x + w2 * v2.x + w3 * v3.x,
                   w0 * v0.y + w2 * v2.y + w3 * v3.y,
                   w0 * v0.z + w2 * v2.z + w3 * v3.z};
        }
        // c_near - c_far points along (-tx, -ty, +1)
        out_sx_deg = std::atan2(-ray.x, ray.z) * kRadToDeg;
        out_sy_deg = std::atan2(-ray.y, ray.z) * kRadToDeg;
    };

    float max_mono_err_deg = 0.0f;
    float max_bino_disp_deg = 0.0f;
    for (float ay : {-20.0f, 0.0f, 20.0f}) {
        for (float ax : {-30.0f, -15.0f, 0.0f, 15.0f, 30.0f}) {
            float lsx = 0.0f, lsy = 0.0f, rsx = 0.0f, rsy = 0.0f;
            interp_quad_angles(-60.0f, 45.0f, 45.0f, -50.0f, l_bl, l_br, l_tr, l_tl, ax, ay, lsx, lsy);
            interp_quad_angles(-45.0f, 60.0f, 45.0f, -50.0f, r_bl, r_br, r_tr, r_tl, ax, ay, rsx, rsy);
            max_mono_err_deg = std::max(max_mono_err_deg,
                                        std::max(std::hypot(lsx - ax, lsy - ay), std::hypot(rsx - ax, rsy - ay)));
            max_bino_disp_deg = std::max(max_bino_disp_deg, std::hypot(lsx - rsx, lsy - rsy));
        }
    }
    check(max_mono_err_deg < 1e-3f, "projective sky rays eliminate monocular angular warp (< 0.001 deg)");
    check(max_bino_disp_deg < 1e-3f, "projective sky rays eliminate binocular sky disparity (< 0.001 deg)");

    // Control assertion: per-corner normalized rays reproduce >15 deg H / >9 deg V binocular disparity at (0,0)
    {
        float lsx = 0.0f, lsy = 0.0f, rsx = 0.0f, rsy = 0.0f;
        interp_quad_angles(-60.0f, 45.0f, 45.0f, -50.0f,
                           norm3(l_bl), norm3(l_br), norm3(l_tr), norm3(l_tl),
                           0.0f, 0.0f, lsx, lsy);
        interp_quad_angles(-45.0f, 60.0f, 45.0f, -50.0f,
                           norm3(r_bl), norm3(r_br), norm3(r_tr), norm3(r_tl),
                           0.0f, 0.0f, rsx, rsy);
        check(std::fabs(lsx - rsx) > 15.0f && std::fabs(lsy - rsy) > 9.0f,
              "control: per-corner normalized rays exhibit >15deg H and >9deg V disparity");
    }
}

void test_safe_resolution_scale() {
    check(near_f(swbfvr::engine::compute_safe_resolution_scale(1.75f, 3440, 1440), 1.75f, 1e-4f),
          "safe resScale keeps 1.75 at 3440x1440");
    check(near_f(swbfvr::engine::compute_safe_resolution_scale(1.75f, 5160, 2160), 1.24f, 1e-4f),
          "safe resScale caps 5160x2160 DLDSR to 1.24");
    check(near_f(swbfvr::engine::compute_safe_resolution_scale(1.75f, 6880, 2880), 1.00f, 1e-4f),
          "safe resScale caps 6880x2880 DSR to 1.00");
    check(near_f(swbfvr::engine::compute_safe_resolution_scale(0.80f, 5160, 2160), 0.80f, 1e-4f),
          "safe resScale preserves sub-1.0 scale");
    check(near_f(swbfvr::engine::compute_safe_resolution_scale(1.75f, 0, 0), 1.75f, 1e-4f),
          "safe resScale keeps requested scale when backbuffer unknown");
}

void test_camera_patch_ring_buffer() {
    auto make_tf = [](float yaw_rad, float pitch_rad, float px, float py, float pz) {
        const swbfvr::math::Quat q = swbfvr::math::normalize(
            swbfvr::math::mul(swbfvr::math::quat_from_yaw_rad(yaw_rad),
                              swbfvr::math::quat_from_pitch_rad(pitch_rad)));
        const swbfvr::math::Vec3 r = swbfvr::math::rotate_vec3(q, {1.0f, 0.0f, 0.0f});
        const swbfvr::math::Vec3 u = swbfvr::math::rotate_vec3(q, {0.0f, 1.0f, 0.0f});
        const swbfvr::math::Vec3 b = swbfvr::math::rotate_vec3(q, {0.0f, 0.0f, 1.0f});
        return std::array<float, 16>{
            r.x, r.y, r.z, 0.0f,
            u.x, u.y, u.z, 0.0f,
            b.x, b.y, b.z, 0.0f,
            px,  py,  pz,  0.0f,
        };
    };

    swbfvr::hooks::reset_camera_patch_history();

    // Pipelined Sim frames N, N+1 (standing-still tremor < 1e-2), N+2 (larger turn > 1e-2)
    const auto base0 = make_tf(0.20f, 0.05f, 10.0f, 2.0f, -5.0f);
    const auto base1 = make_tf(0.202f, 0.051f, 10.001f, 2.0f, -5.0f);
    const auto base2 = make_tf(0.35f, 0.08f, 10.12f, 2.0f, -5.08f);
    const swbfvr::xr::HeadAimTracking aim0{true, 0.20f, 0.05f, false, false};
    const swbfvr::xr::HeadAimTracking aim1{true, 0.202f, 0.051f, false, false};
    const swbfvr::xr::HeadAimTracking aim2{true, 0.35f, 0.08f, true, true};

    float patch0[16]{}, patch1[16]{}, patch2[16]{};
    swbfvr::math::compose_vr_camera_transform(base0.data(), {0.25f, 0.02f, -0.15f}, swbfvr::math::quat_from_roll_rad(0.01f), 1.0f, patch0);
    swbfvr::math::compose_vr_camera_transform(base1.data(), {0.251f, 0.02f, -0.15f}, swbfvr::math::quat_from_roll_rad(0.011f), 1.0f, patch1);
    swbfvr::math::compose_vr_camera_transform(base2.data(), {0.26f, 0.02f, -0.14f}, swbfvr::math::quat_from_roll_rad(0.02f), 1.0f, patch2);

    swbfvr::hooks::record_camera_patch(base0.data(), patch0, aim0, 1000);
    swbfvr::hooks::record_camera_patch(base1.data(), patch1, aim1, 1011);
    swbfvr::hooks::record_camera_patch(base2.data(), patch2, aim2, 1022);

    // Render thread arrives with frame N (patch0) after Sim already wrote N+1 and N+2
    swbfvr::hooks::CameraPatchMatch m0{};
    check(swbfvr::hooks::match_camera_patch(patch0, m0, 1025), "ring buffer matches pipelined frame N");
    check(m0.age == 2, "ring buffer reports exact age=2 for frame N");
    check(near_f(m0.base_transform[12], base0[12], 1e-5f) && near_f(m0.base_transform[0], base0[0], 1e-5f),
          "ring buffer recovers exact base_N transform");
    check(m0.aim.live && !m0.aim.is_hand && near_f(m0.aim.applied_yaw, aim0.applied_yaw, 1e-6f) &&
              near_f(m0.aim.applied_pitch, aim0.applied_pitch, 1e-6f),
          "ring buffer recovers exact aim_N snapshot");

    // Standing-still tremor entry N+1 matches exact age=1 (does not alias onto N+2)
    swbfvr::hooks::CameraPatchMatch m1{};
    check(swbfvr::hooks::match_camera_patch(patch1, m1, 1026), "ring buffer matches frame N+1");
    check(m1.age == 1 && near_f(m1.aim.applied_yaw, aim1.applied_yaw, 1e-6f),
          "ring buffer recovers exact frame N+1 despite tiny tremor");

    // Stale (>500ms) entries are rejected
    swbfvr::hooks::CameraPatchMatch m_old{};
    check(!swbfvr::hooks::match_camera_patch(patch2, m_old, 2000),
          "ring buffer rejects expired (>500ms) entries");

    const auto stats = swbfvr::hooks::get_camera_match_stats();
    check(stats.hits == 2 && stats.aged_hits == 2 && stats.misses == 1,
          "camera match stats track hits, aged_hits, and misses");

    swbfvr::hooks::reset_camera_patch_history();
    const auto cleared = swbfvr::hooks::get_camera_match_stats();
    check(cleared.hits == 0 && cleared.aged_hits == 0 && cleared.misses == 0,
          "reset_camera_patch_history clears counters");
}

void test_sbs_aim_cancellation_and_reticle() {
    constexpr float kDegToRad = 0.017453292519943295f;
    // Build base_N with aim_N baked in: soldier looks at yaw=+0.25, pitch=+0.10
    const float aim_n_yaw = 0.25f;
    const float aim_n_pitch = 0.10f;
    const swbfvr::math::Quat q_base_n = swbfvr::math::normalize(
        swbfvr::math::mul(swbfvr::math::quat_from_yaw_rad(aim_n_yaw),
                          swbfvr::math::quat_from_pitch_rad(aim_n_pitch)));
    const swbfvr::math::Vec3 r0 = swbfvr::math::rotate_vec3(q_base_n, {1.0f, 0.0f, 0.0f});
    const swbfvr::math::Vec3 u0 = swbfvr::math::rotate_vec3(q_base_n, {0.0f, 1.0f, 0.0f});
    const swbfvr::math::Vec3 b0 = swbfvr::math::rotate_vec3(q_base_n, {0.0f, 0.0f, 1.0f});
    const float base_n[16] = {
        r0.x, r0.y, r0.z, 0.0f,
        u0.x, u0.y, u0.z, 0.0f,
        b0.x, b0.y, b0.z, 0.0f,
        0.0f, 1.7f, 0.0f, 0.0f,
    };

    // Target eye pose at render time: head moved slightly to (yaw=+0.28, pitch=+0.12, roll=+0.03)
    // Sim thread already advanced aim_{N+1} to (+0.28, +0.12)
    const float target_yaw = 0.28f;
    const float target_pitch = 0.12f;
    const float target_roll = 0.03f;
    const swbfvr::math::Quat q_target = swbfvr::math::normalize(
        swbfvr::math::mul(swbfvr::math::mul(swbfvr::math::quat_from_yaw_rad(target_yaw),
                                            swbfvr::math::quat_from_pitch_rad(target_pitch)),
                          swbfvr::math::quat_from_roll_rad(target_roll)));
    const swbfvr::math::Vec3 target_fwd = swbfvr::math::rotate_vec3(q_target, {0.0f, 0.0f, -1.0f});

    // Canceling matched aim_N yields exact target_fwd
    const swbfvr::math::Quat rel_matched = swbfvr::math::normalize(
        swbfvr::math::mul(swbfvr::math::mul(swbfvr::math::quat_from_yaw_rad(target_yaw - aim_n_yaw),
                                            swbfvr::math::quat_from_pitch_rad(target_pitch - aim_n_pitch)),
                          swbfvr::math::quat_from_roll_rad(target_roll)));
    float tf_matched[16]{};
    swbfvr::math::compose_vr_camera_transform(base_n, {0.0f, 0.0f, 0.0f}, rel_matched, 1.0f, tf_matched);
    const swbfvr::math::Vec3 fwd_matched{-tf_matched[8], -tf_matched[9], -tf_matched[10]};
    check(near_f(fwd_matched.x, target_fwd.x, 1e-4f) &&
              near_f(fwd_matched.y, target_fwd.y, 1e-4f) &&
              near_f(fwd_matched.z, target_fwd.z, 1e-4f),
          "matched aim_N cancellation produces exact target eye forward (zero shake)");

    // Control: canceling live aim_{N+1} against base_N leaves a ~0.036 rad camera shake
    const swbfvr::math::Quat rel_raced = swbfvr::math::quat_from_roll_rad(target_roll);
    float tf_raced[16]{};
    swbfvr::math::compose_vr_camera_transform(base_n, {0.0f, 0.0f, 0.0f}, rel_raced, 1.0f, tf_raced);
    const swbfvr::math::Vec3 fwd_raced{-tf_raced[8], -tf_raced[9], -tf_raced[10]};
    const float race_err = std::hypot(fwd_raced.x - target_fwd.x,
                                      std::hypot(fwd_raced.y - target_fwd.y, fwd_raced.z - target_fwd.z));
    check(race_err > 0.03f, "control: mismatched live aim_{N+1} injects >0.03 rad shake");

    // Reticle alignment in Head, Hand, and Off (anchor_yaw) modes
    const float anchor_yaw = 0.0f;
    const swbfvr::math::Quat head_q = swbfvr::math::quat_from_yaw_rad(20.0f * kDegToRad);  // looking 20 deg left
    const swbfvr::math::Vec3 head_pos{0.0f, 0.0f, 0.0f};
    const float sym_l = -60.0f * kDegToRad;
    const float sym_r = 60.0f * kDegToRad;
    const float sym_u = 50.0f * kDegToRad;
    const float sym_d = -50.0f * kDegToRad;

    // Head-Aim: reticle projects to exact center (0.5, 0.5) in symmetric Mono6DOF FOV
    float u_head = 0.0f, v_head = 0.0f;
    const swbfvr::math::Vec3 dir_head = swbfvr::math::rotate_vec3(head_q, {0.0f, 0.0f, -1.0f});
    check(swbfvr::math::project_world_point_to_eye_uv(
              {dir_head.x * 12.0f, dir_head.y * 12.0f, dir_head.z * 12.0f},
              head_pos, head_q, sym_l, sym_r, sym_u, sym_d, u_head, v_head) &&
              near_f(u_head, 0.5f, 1e-4f) && near_f(v_head, 0.5f, 1e-4f),
          "head-aim reticle projects to exact optical center");

    // Hand-Aim: hand aimed 12 deg right and 6 deg up from head -> reticle shifts right (u > 0.5) & up (v < 0.5)
    float u_hand = 0.0f, v_hand = 0.0f;
    const swbfvr::math::Quat hand_q = swbfvr::math::mul(
        swbfvr::math::quat_from_yaw_rad((20.0f - 12.0f) * kDegToRad),
        swbfvr::math::quat_from_pitch_rad(6.0f * kDegToRad));
    const swbfvr::math::Vec3 dir_hand = swbfvr::math::rotate_vec3(hand_q, {0.0f, 0.0f, -1.0f});
    check(swbfvr::math::project_world_point_to_eye_uv(
              {dir_hand.x * 12.0f, dir_hand.y * 12.0f, dir_hand.z * 12.0f},
              head_pos, head_q, sym_l, sym_r, sym_u, sym_d, u_hand, v_hand) &&
              u_hand > 0.55f && v_hand < 0.46f,
          "hand-aim reticle tracks decoupled controller direction");

    // Aim-Off (!aim.live): gun stays along anchor_yaw=0 while head turns 20 deg left -> reticle stays to the right (u > 0.5)
    float u_off = 0.0f, v_off = 0.0f;
    const swbfvr::math::Vec3 dir_off = swbfvr::math::rotate_vec3(
        swbfvr::math::quat_from_yaw_rad(anchor_yaw), {0.0f, 0.0f, -1.0f});
    check(swbfvr::math::project_world_point_to_eye_uv(
              {dir_off.x * 12.0f, dir_off.y * 12.0f, dir_off.z * 12.0f},
              head_pos, head_q, sym_l, sym_r, sym_u, sym_d, u_off, v_off) &&
              u_off > 0.60f && near_f(v_off, 0.5f, 1e-4f),
          "aim-off reticle stays on true gun axis (anchor_yaw) instead of falsely following head");

    // 6DOF head translation parallax: camera leans 0.5m left of anchor_pos (and walks 4m forward).
    // Gun fires from anchor_pos along dir_head; compute_gun_reticle_world_point stays on the true
    // gun line at 12m in front of the eyes and matches the patched-camera projection of the gun ray.
    {
        const swbfvr::math::Vec3 anchor{0.0f, 0.0f, 0.0f};
        const swbfvr::math::Vec3 fwd_0{0.0f, 0.0f, -1.0f};
        const swbfvr::math::Quat q_0{0.0f, 0.0f, 0.0f, 1.0f};
        const swbfvr::math::Vec3 leaned_eye{-0.50f, 0.15f, -4.0f};
        const swbfvr::math::Vec3 aim_pt = swbfvr::math::compute_gun_reticle_world_point(
            anchor, leaned_eye, fwd_0, 12.0f, 1.0f);
        // Must lie on gun line (x == 0, y == 0) and 12m in front of leaned_eye (z == -16)
        check(near_f(aim_pt.x, 0.0f, 1e-5f) && near_f(aim_pt.y, 0.0f, 1e-5f) &&
                  near_f(aim_pt.z, -16.0f, 1e-5f),
              "6DOF reticle world point stays on anchor gun ray at 12m eye depth");

        float u_lean = 0.0f, v_lean = 0.0f;
        const bool ok_lean = swbfvr::math::project_world_point_to_eye_uv(
            aim_pt, leaned_eye, q_0, sym_l, sym_r, sym_u, sym_d, u_lean, v_lean);
        const float expected_u = (0.50f / 12.0f - std::tan(sym_l)) / (std::tan(sym_r) - std::tan(sym_l));
        const float expected_v = (std::tan(sym_u) - (-0.15f / 12.0f)) / (std::tan(sym_u) - std::tan(sym_d));
        check(ok_lean && near_f(u_lean, expected_u, 1e-4f) && near_f(v_lean, expected_v, 1e-4f) &&
                  u_lean > 0.51f && v_lean > 0.505f,
              "6DOF leaned-left camera shifts reticle right/down onto true gun impact ray");
    }
}

void test_weapon_offsets_and_turning() {
    using namespace swbfvr::config;
    Config c{};
    c.grip_right_m = 0.06f;
    WeaponOffsetSwitcher w;
    check(!w.set_own(c, true), "no own offsets without a weapon");
    c.grip_right_m = 0.05f;
    check(!w.select(c, "Weapons/E11") && w.has_own(c) && near_f(c.grip_right_m, 0.05f),
          "a new weapon starts on the shared values");
    check(w.for_saving(c).weapons.empty(), "a gun nobody adjusted isn't stored");
    c.grip_right_m = -0.10f;  // Just adjusting it makes the change its own
    c.muzzle_forward_m = 0.40f;
    check(w.select(c, "Weapons/DL44") && near_f(c.grip_right_m, 0.05f) && near_f(c.muzzle_forward_m, 0.85f),
          "other guns are not affected");
    w.select(c, "Weapons/E11");
    check(near_f(c.grip_right_m, -0.10f) && near_f(c.muzzle_forward_m, 0.40f),
          "own offsets come back with the weapon");
    Config loaded{};
    parse_ini(format_default_ini(w.for_saving(c)), loaded);
    check(near_f(loaded.grip_right_m, 0.05f) && loaded.weapons.size() == 1 &&
              near_f(loaded.weapons["Weapons/E11"].grip_right_m, -0.10f) &&
              near_f(loaded.weapons["Weapons/E11"].muzzle_forward_m, 0.40f),
          "shared and own offsets survive saving");
    WeaponOffsetSwitcher w2;
    check(w2.select(loaded, "Weapons/E11") && near_f(loaded.grip_right_m, -0.10f),
          "own offsets apply after a restart");
    w.set_own(c, false);
    check(!w.has_own(c) && near_f(c.grip_right_m, 0.05f), "switched to shared");
    c.grip_up_m = 0.02f;
    w.select(c, "Weapons/DL44");
    check(w.has_own(c) && near_f(c.grip_up_m, 0.02f), "shared edits reach guns nobody adjusted");
    w.select(c, "Weapons/E11");
    parse_ini(format_default_ini(w.for_saving(c)), loaded = Config{});
    check(!loaded.weapons["Weapons/E11"].own, "the choice of shared is saved");
    w.set_own(c, true);
    check(near_f(c.grip_right_m, -0.10f), "own offsets are remembered while off");
    Config bad{};
    parse_ini("[weapons]\nweapon = broken | 1 2\nweapon = x | nan 0 0 | 0 | 0 0 0 | 1\nweapon = old | 0.1 0 0 | 0 | 1 0 0 | 0\nweapon = far | 9 0 0 | 0 | 1 0 0 | 1\n", bad);
    check(bad.weapons.size() == 2 && bad.weapons["old"].own && near_f(bad.weapons["far"].grip_right_m, 0.30f),
          "damaged weapon lines are ignored or limited");

    using swbfvr::hooks::cap_turn;
    check(near_f(cap_turn(0.02f, 1 / 60.0f, 180), 0.02f) && near_f(cap_turn(-0.01f, 1 / 60.0f, 180), -0.01f),
          "normal turning is left alone");
    check(near_f(cap_turn(0.5f, 1 / 60.0f, 180) * 57.29578f, 3.0f, 1e-3f) &&
              near_f(cap_turn(-0.5f, 1 / 60.0f, 180) * 57.29578f, -3.0f, 1e-3f),
          "runaway turning is capped");
}

void test_firing_data() {
    namespace fd = swbfvr::engine::firing;
    // A small stand-in for the game's image: names, field tables, type objects, getType code and a vtable.
    std::vector<uint64_t> image(8192);
    auto* b = reinterpret_cast<uint8_t*>(image.data());
    const uintptr_t base = reinterpret_cast<uintptr_t>(b);
    constexpr size_t kStr = 0, kTab = 0x2000, kCode = 0x6000, kVt = 0x7000, kHeap = 0x8000;
    size_t so = 8;
    auto str = [&](const char* s) {
        const size_t at = so;
        std::strcpy(reinterpret_cast<char*>(b + at), s);
        so += (std::strlen(s) + 8) & ~size_t{7};
        return base + at;
    };
    auto q = [&](size_t at, uint64_t v) { std::memcpy(b + at, &v, 8); };
    auto field = [&](size_t at, uintptr_t name, uint16_t off) {
        q(at, name);
        const uint16_t f[2] = {0x35, off};
        std::memcpy(b + at + 8, f, 4);
        q(at + 16, base + kTab);
    };
    const uintptr_t pos = str("InitialPosition"), dir = str("InitialDirection"), spd = str("InitialSpeed");
    const uintptr_t vis = str("SpawnVisualAtWeaponBone"), frc = str("ForceSpawnToCamera"), heat = str("OverHeat"), shot = str("Shot");
    const uintptr_t type = str("FiringFunctionData");
    field(kTab + 0x100, pos, 0x88);  // The same name in an unrelated type
    const size_t f = kTab + 0x1000;
    field(f, pos, 0x00);
    field(f + 0x18, dir, 0x10);
    field(f + 0x30, spd, 0x20);
    field(f + 0x48, frc, 0x61);
    field(f + 0x60, vis, 0x62);
    field(f + 0x800, shot, 0x60);
    field(f + 0x818, heat, 0x140);
    field(kTab + 0x200, shot, 0x08);
    q(kTab + 0x3000, type);                  // description
    q(kTab + 0x3100, base + kTab + 0x3000);  // type object
    const size_t fn = kCode + 0x40;
    const int32_t rel = static_cast<int32_t>((kTab + 0x3100) - (fn + 7));
    b[fn] = 0x48;
    b[fn + 1] = 0x8D;
    b[fn + 2] = 0x05;
    std::memcpy(b + fn + 3, &rel, 4);
    b[fn + 7] = 0xC3;
    q(kVt + 0x40, base + fn);
    fd::Image im;
    im.strings = {{base + kStr, 0x2000}};
    im.tables = {{base + kTab, 0x4000}};
    im.code = {{base + kCode, 0x1000}};
    im.vtables = {{base + kVt, 0x1000}};
    std::string report;
    const fd::Layout l = fd::resolve(im, report);
    check(l.valid && l.shot == 0x60 && l.position == 0 && l.direction == 0x10 && l.speed == 0x20 &&
              l.force_to_camera == 0x61 && l.visual_at_bone == 0x62 && l.vtables.size() == 4 &&
              l.vtables[0] == fd::hide(base + kVt + 0x40),
          "weapon data layout is found by name");
    const size_t obj = kHeap + 0x400;
    q(obj, base + kVt + 0x40);
    const float speed[3] = {0, 0, 300};
    std::memcpy(b + obj + 0x80, speed, 12);
    b[obj + 0x60 + 0x62] = 1;
    const auto hits = fd::find_values({{base + kHeap, 0x4000}}, l.vtables, 10, true);
    fd::Shot s{};
    check(hits.size() == 1 && hits[0].at == fd::hide(base + obj) && fd::read_shot(fd::show(hits[0].at), l, s) &&
              fd::is_plausible(s) && near_f(s.speed[2], 300) && s.visual_at_bone == 1,
          "weapon object is found and read");
    // aimer -> weapon -> firing data, with another weapon further away
    q(kHeap + 0x1008, base + kHeap + 0x2000);
    q(kHeap + 0x2010, base + obj);
    q(obj + 0x300, base + kHeap + 0x3000);
    const auto reached = fd::reach_targets({{fd::hide(base + kHeap + 0x1000), 0x100}},
                                           {fd::hide(base + obj), fd::hide(base + kHeap + 0x3000)}, 4, 1000);
    check(reached.size() == 2 && reached[0].target == fd::hide(base + obj) && reached[0].depth == 2 &&
              reached[1].depth == 3,
          "the player's own weapon is the nearest one");
    // Weapon name through the same type tables
    const uintptr_t bp_type = str("SoldierWeaponBlueprint"), bp_name = str("Gameplay/Weapons/E11/E11");
    q(kTab + 0x3200, bp_type);
    q(kTab + 0x3300, base + kTab + 0x3200);
    const int32_t rel2 = static_cast<int32_t>((kTab + 0x3300) - (fn + 0x20 + 7));
    b[fn + 0x20] = 0x48;
    b[fn + 0x21] = 0x8D;
    b[fn + 0x22] = 0x05;
    std::memcpy(b + fn + 0x23, &rel2, 4);
    b[fn + 0x27] = 0xC3;
    q(kVt + 0x80, base + fn + 0x20);
    const uintptr_t w_type = str("ClientSoldierWeapon"), bp2_name = str("Gameplay/Weapons/DH17/DH17");
    q(kTab + 0x3400, w_type);
    q(kTab + 0x3500, base + kTab + 0x3400);
    const int32_t rel3 = static_cast<int32_t>((kTab + 0x3500) - (fn + 0x40 + 7));
    b[fn + 0x40] = 0x48;
    b[fn + 0x41] = 0x8D;
    b[fn + 0x42] = 0x05;
    std::memcpy(b + fn + 0x43, &rel3, 4);
    b[fn + 0x47] = 0xC3;
    q(kVt + 0xC0, base + fn + 0x40);
    q(kHeap + 0x4000, base + kVt + 0x80);
    q(kHeap + 0x4018, bp_name);
    q(kHeap + 0x4800, base + kVt + 0x80);
    q(kHeap + 0x4818, bp2_name);  // A leftover closer to the link
    q(kHeap + 0x1010, base + kHeap + 0x5000);
    q(kHeap + 0x1000, base + kHeap + 0x4800);
    q(kHeap + 0x5000, base + kVt + 0xC0);
    q(kHeap + 0x5038, base + kHeap + 0x5800);
    q(kHeap + 0x5820, base + kHeap + 0x4000);
    fd::TypeNames types(im);
    const auto named = fd::named_weapons(types, {fd::hide(base + kHeap + 0x1008)}, 3, 5000);
    check(!named.empty() && fd::weapon_beside(types, fd::hide(base + kHeap + 0x1008)) == fd::hide(base + kHeap + 0x5000) &&
              fd::weapon_beside(types, fd::hide(base + kHeap + 0x2008)) == 0 &&
              fd::weapon_name(types, fd::hide(base + kHeap + 0x5000)) == "Gameplay/Weapons/E11/E11" &&
              fd::short_weapon_name("Gameplay/Weapons/E11/E11") == "E11",
          "weapon in hand is named");
    const auto part = fd::spans_near({{0x100000, 0x100000}, {0x900000, 0x1000}},
                                     {fd::hide(0x110000), fd::hide(0x118000)}, 0x10000);
    size_t covered = 0;
    for (const auto& p : part) covered += p.size;
    check(!part.empty() && part.front().base == 0x100000 && covered == 0x28000, "nearby search covers each byte once");
    b[fn + 7] = 0x90;
    check(!fd::resolve(im, report).valid, "an unrecognised layout is refused");
}

void test_stick_dpad() {
    using namespace swbfvr::xr;
    StickDpadProcessor d;
    auto step = [&](bool rest, bool menu, float x, float y, ControllerState& st, bool swap = false) {
        st = ControllerState{};
        st.active = true;
        st.thumbrest[swap ? 1 : 0] = rest;
        st.menu = menu;
        (swap ? st.move_x : st.look_x) = x;
        (swap ? st.move_y : st.look_y) = y;
        return d.process(st, true, swap);
    };
    ControllerState st;
    check(step(false, false, 0.9f, 0, st) == 0 && near_f(st.look_x, 0.9f) && st.dpad == 0, "stick turns normally without the thumbrest");
    check(step(true, false, 0.9f, 0, st) == 0 && near_f(st.look_x, 0.9f) && st.dpad == 0, "touching the rest mid-turn does not interrupt it");
    step(true, false, 0, 0, st);
    check(step(true, false, 0.2f, -0.9f, st) == XINPUT_GAMEPAD_DPAD_DOWN && near_f(st.look_x, 0) && near_f(st.look_y, 0), "rest + stick down is D-pad down");
    check(map_to_xinput(st).wButtons == XINPUT_GAMEPAD_DPAD_DOWN && map_to_xinput(st).sThumbRX == 0, "game sees only D-pad down");
    check(step(true, false, 0.2f, -0.9f, st) == 0 && st.dpad == XINPUT_GAMEPAD_DPAD_DOWN, "press is reported once and held");
    check(step(false, false, 0.7f, -0.8f, st) == 0 && st.dpad == XINPUT_GAMEPAD_DPAD_DOWN && near_f(st.look_x, 0), "thumb slip does not double-press or turn");
    step(false, false, 0, 0, st);
    check(st.dpad == 0, "centering releases");
    check(step(false, false, 0.5f, 0, st) == 0 && near_f(st.look_x, 0.5f), "stick turns again afterwards");
    step(true, false, 0, 0, st);
    step(true, false, 0.1f, 0, st);
    check(near_f(st.look_x, 0), "rest holds small stick movement");
    check(step(false, false, 0.5f, 0, st) == 0 && near_f(st.look_x, 0.5f), "lifting off the rest gives the stick back at once");
    step(true, false, 0, 0, st);
    check(step(true, false, 0, 0.9f, st) == XINPUT_GAMEPAD_DPAD_UP, "up"); step(true, false, 0, 0, st);
    check(step(true, false, -0.9f, 0, st) == XINPUT_GAMEPAD_DPAD_LEFT, "left"); step(true, false, 0, 0, st);
    check(step(true, false, 0.9f, 0, st) == XINPUT_GAMEPAD_DPAD_RIGHT, "right"); step(false, false, 0, 0, st);
    step(true, false, 0, 0, st, true);
    check(step(true, false, 0, -0.9f, st, true) == XINPUT_GAMEPAD_DPAD_DOWN && near_f(st.move_y, 0), "mirrored for swapped sticks");
    d.reset();

    // Menu + stick, and releasing Menu quickly must not open the pause menu
    ControllerShortcutProcessor sc;
    step(false, true, 0, 0, st); sc.process(st, 1000, true);
    const auto hit = step(false, true, 0, -1, st);
    sc.process(st, 1050, true);
    if (hit) sc.mark_menu_used();
    check(hit == XINPUT_GAMEPAD_DPAD_DOWN && map_to_xinput(st).wButtons == XINPUT_GAMEPAD_DPAD_DOWN, "Menu + stick down is D-pad down");
    step(false, false, 0, 0, st);
    check(!sc.process(st, 1100, true).emit_menu_start_pulse, "Menu release after D-pad does not pause");
    st = ControllerState{}; st.active = true; st.look_y = -1; st.thumbrest[0] = true;
    check(d.process(st, false, false) == 0 && near_f(st.look_y, -1), "off leaves the stick alone");
}

void test_controller_shortcuts() {
    swbfvr::xr::ControllerShortcutProcessor proc;

    // 1. Short Menu tap (< 450 ms) emits START pulse on release without leaking while held
    {
        swbfvr::xr::ControllerState st{};
        st.active = true;
        st.menu = true;
        const auto r1 = proc.process(st, 1000, true);
        check(r1.action == swbfvr::xr::ShortcutAction::None && !r1.emit_menu_start_pulse && !st.menu,
              "shortcut Menu press suppresses immediate START");

        st.menu = false;
        const auto r2 = proc.process(st, 1180, true);
        check(r2.action == swbfvr::xr::ShortcutAction::None && r2.emit_menu_start_pulse,
              "shortcut Menu short release emits START pulse");
    }

    // 2. Menu + X triggers ToggleAimMode, suppresses Menu & X even if Menu released first
    {
        swbfvr::xr::ControllerState st{};
        st.active = true;
        st.menu = true;
        proc.process(st, 2000, true);

        st.menu = true;
        st.x = true;
        const auto r1 = proc.process(st, 2050, true);
        check(r1.action == swbfvr::xr::ShortcutAction::ToggleAimMode && !st.menu && !st.x,
              "shortcut Menu+X triggers ToggleAimMode and suppresses X");

        // User releases Menu while X is still physically down -> X remains suppressed, NO START pulse
        st.menu = false;
        st.x = true;
        const auto r2 = proc.process(st, 2100, true);
        check(r2.action == swbfvr::xr::ShortcutAction::None && !r2.emit_menu_start_pulse && !st.x,
              "shortcut Menu+X release does not leak X or START");

        // Once X is released, subsequent normal X press passes through cleanly
        st.x = false;
        proc.process(st, 2150, true);
        st.x = true;
        proc.process(st, 2200, true);
        check(st.x, "shortcut normal X passes through after chord release");
    }

    // 3. Menu + Y/B/A/L3/R3 map to their expected actions
    {
        auto run_chord = [&](auto setter, uint64_t t0) {
            swbfvr::xr::ControllerState st{};
            st.active = true;
            st.menu = true;
            proc.process(st, t0, true);
            st.menu = true;
            setter(st, true);
            const auto r = proc.process(st, t0 + 30, true);
            st.menu = false;
            setter(st, false);
            proc.process(st, t0 + 60, true);
            return r.action;
        };
        check(run_chord([](auto& s, bool v) { s.a = v; }, 3000) == swbfvr::xr::ShortcutAction::Recenter,
              "shortcut Menu+A -> Recenter");
        check(run_chord([](auto& s, bool v) { s.y = v; }, 3200) == swbfvr::xr::ShortcutAction::ToggleHud,
              "shortcut Menu+Y -> ToggleHud");
        check(run_chord([](auto& s, bool v) { s.b = v; }, 3400) == swbfvr::xr::ShortcutAction::CycleVrMode,
              "shortcut Menu+B -> CycleVrMode");
        check(run_chord([](auto& s, bool v) { s.left_stick_click = v; }, 3600) == swbfvr::xr::ShortcutAction::ToggleFirstPerson,
              "shortcut Menu+L3 -> ToggleFirstPerson");
    }

    // 4. L3 + R3 simultaneous hold >= 350ms triggers Recenter once and suppresses stick clicks
    {
        swbfvr::xr::ControllerState st{};
        st.active = true;
        st.left_stick_click = true;
        st.right_stick_click = true;
        const auto r0 = proc.process(st, 5000, true);
        check(r0.action == swbfvr::xr::ShortcutAction::None && !st.left_stick_click && !st.right_stick_click,
              "shortcut L3+R3 hold starts cleanly with suppression");

        st.left_stick_click = true;
        st.right_stick_click = true;
        const auto r1 = proc.process(st, 5360, true);
        check(r1.action == swbfvr::xr::ShortcutAction::Recenter && !st.left_stick_click && !st.right_stick_click,
              "shortcut L3+R3 fires Recenter after 350ms");

        st.left_stick_click = true;
        st.right_stick_click = true;
        const auto r2 = proc.process(st, 5500, true);
        check(r2.action == swbfvr::xr::ShortcutAction::None,
              "shortcut L3+R3 does not repeat while held");
    }
}

void test_first_person_weapon_6dof_math() {
    constexpr float kDegToRad = 0.017453292519943295f;

    // Non-trivial base aim transform (yaw=30deg, pitch=20deg, pos=(12, 4, -7))
    const float aim_yaw = 30.0f * kDegToRad;
    const float aim_pitch = 20.0f * kDegToRad;
    const swbfvr::math::Quat q_base = swbfvr::math::normalize(
        swbfvr::math::mul(swbfvr::math::quat_from_yaw_rad(aim_yaw),
                          swbfvr::math::quat_from_pitch_rad(aim_pitch)));
    const swbfvr::math::Vec3 rb = swbfvr::math::rotate_vec3(q_base, {1.0f, 0.0f, 0.0f});
    const swbfvr::math::Vec3 ub = swbfvr::math::rotate_vec3(q_base, {0.0f, 1.0f, 0.0f});
    const swbfvr::math::Vec3 bb = swbfvr::math::rotate_vec3(q_base, {0.0f, 0.0f, 1.0f});
    const float base_tf[16] = {
        rb.x, rb.y, rb.z, 0.0f,
        ub.x, ub.y, ub.z, 0.0f,
        bb.x, bb.y, bb.z, 0.0f,
        12.0f, 4.0f, -7.0f, 0.0f,
    };

    // Decoupled eye transform (looking 25deg left, leaned right +0.08m with stereo IPD)
    float eye_tf[16]{};
    swbfvr::math::compose_vr_camera_transform(
        base_tf,
        {0.08f, 0.03f, -0.05f},
        swbfvr::math::mul(swbfvr::math::quat_from_yaw_rad(25.0f * kDegToRad),
                          swbfvr::math::quat_from_roll_rad(-0.04f)),
        1.0f, eye_tf);

    // 1. Head-Aim with 26cm room lean (rel_xr=(-0.15,+0.09,-0.19)m) + stereo IPD (-3.2cm) + -15deg head roll:
    //    T_fp must cancel the 26cm room lean completely while preserving exact -3.2cm stereo IPD!
    {
        const swbfvr::math::Vec3 head_off_world{-0.15f, 0.09f, -0.19f};
        const swbfvr::math::Vec3 head_in_h = swbfvr::math::rotate_vec3(
            swbfvr::math::quat_from_yaw_rad(-aim_yaw), head_off_world);
        const swbfvr::math::Vec3 left_ipd_h{-0.032f, 0.0f, 0.0f};
        const swbfvr::math::Vec3 eye_rel_with_lean{
            head_in_h.x + left_ipd_h.x,
            head_in_h.y + left_ipd_h.y,
            head_in_h.z + left_ipd_h.z,
        };
        const swbfvr::math::Quat q_head_roll = swbfvr::math::quat_from_roll_rad(-15.0f * kDegToRad);

        float eye_lean_tf[16]{};
        float eye_ipd_only_tf[16]{};
        swbfvr::math::compose_vr_camera_transform(base_tf, eye_rel_with_lean, q_head_roll, 1.0f, eye_lean_tf);
        swbfvr::math::compose_vr_camera_transform(base_tf, left_ipd_h, q_head_roll, 1.0f, eye_ipd_only_tf);

        swbfvr::math::FirstPersonWeaponDelta d{};
        d.head_offset_world = head_off_world;
        d.aim_yaw_rad = aim_yaw;
        d.cancel_head_translation = true;
        d.apply_hand_6dof = false;

        float fp_tf[16]{};
        swbfvr::math::compute_first_person_weapon_view_transform(base_tf, eye_lean_tf, d, 1.0f, fp_tf);
        bool all_eq = true;
        for (int i = 0; i < 16; ++i) {
            if (!near_f(fp_tf[i], eye_ipd_only_tf[i], 1e-4f)) {
                all_eq = false;
            }
        }
        check(all_eq, "1P weapon transform in Head-Aim cancels 26cm room lean and keeps exact stereo IPD");
    }

    // 2. Hand-Aim after walking 1.5m away from anchor_pos + hand offset + 45deg wrist roll:
    //    Verify rendered eye-space position p_world * T_fp^-1 == desired p_world_moved * T_eye^-1!
    {
        const swbfvr::math::Vec3 walk_off_world{1.10f, -0.05f, -1.05f};
        const swbfvr::math::Vec3 walk_h = swbfvr::math::rotate_vec3(
            swbfvr::math::quat_from_yaw_rad(-aim_yaw), walk_off_world);
        const swbfvr::math::Vec3 eye_ipd_h{0.032f, 0.0f, 0.0f};
        const swbfvr::math::Vec3 eye_walk_rel{
            walk_h.x + eye_ipd_h.x,
            walk_h.y + eye_ipd_h.y,
            walk_h.z + eye_ipd_h.z,
        };
        float eye_walk_tf[16]{};
        swbfvr::math::compose_vr_camera_transform(
            base_tf,
            eye_walk_rel,
            swbfvr::math::mul(swbfvr::math::quat_from_yaw_rad(25.0f * kDegToRad),
                              swbfvr::math::quat_from_roll_rad(-0.04f)),
            1.0f, eye_walk_tf);

        // Hand moved (+0.12m right, +0.10m up, -0.08m forward) from natural rest (+0.16, -0.24, -0.32) relative to head
        const swbfvr::math::Vec3 hand_rel_head_h{0.16f + 0.12f, -0.24f + 0.10f, -0.32f - 0.08f};
        const swbfvr::math::Vec3 hand_rel_head_world = swbfvr::math::rotate_vec3(
            swbfvr::math::quat_from_yaw_rad(aim_yaw), hand_rel_head_h);
        const float roll = 45.0f * kDegToRad;

        swbfvr::math::FirstPersonWeaponDelta d{};
        d.head_offset_world = walk_off_world;
        d.hand_offset_from_head = hand_rel_head_world;
        d.hand_roll_rad = roll;
        d.aim_yaw_rad = aim_yaw;
        d.cancel_head_translation = true;
        d.apply_hand_6dof = true;

        float fp_tf[16]{};
        swbfvr::math::compute_first_person_weapon_view_transform(base_tf, eye_walk_tf, d, 1.0f, fp_tf);
        check(swbfvr::engine::is_orthonormal_transform4x4(fp_tf),
              "1P weapon 6DOF transform remains orthonormal Frostbite LinearTransform");

        auto world_from_local = [](const float tf[16], const swbfvr::math::Vec3& p) -> swbfvr::math::Vec3 {
            return {
                p.x * tf[0] + p.y * tf[4] + p.z * tf[8] + tf[12],
                p.x * tf[1] + p.y * tf[5] + p.z * tf[9] + tf[13],
                p.x * tf[2] + p.y * tf[6] + p.z * tf[10] + tf[14],
            };
        };
        auto view_from_world = [](const float cam[16], const swbfvr::math::Vec3& w) -> swbfvr::math::Vec3 {
            const float dx = w.x - cam[12];
            const float dy = w.y - cam[13];
            const float dz = w.z - cam[14];
            return {
                dx * cam[0] + dy * cam[1] + dz * cam[2],
                dx * cam[4] + dy * cam[5] + dz * cam[6],
                dx * cam[8] + dy * cam[9] + dz * cam[10],
            };
        };

        // Test muzzle vertex at p_local = (0.15, -0.10, -0.65) (0.08m above grip pivot g=(0.15,-0.18,-0.32))
        const swbfvr::math::Vec3 p_local{0.15f, -0.10f, -0.65f};
        const swbfvr::math::Vec3 p_world_orig = world_from_local(base_tf, p_local);
        const swbfvr::math::Vec3 p_eye_rendered = view_from_world(fp_tf, p_world_orig);

        // Expected moved local vertex: roll around grip g by +45deg, then add walk_h + arm delta (+0.12, +0.10, -0.08)
        const swbfvr::math::Vec3 g{0.15f, -0.18f, -0.32f};
        const swbfvr::math::Vec3 rel{p_local.x - g.x, p_local.y - g.y, p_local.z - g.z};
        const swbfvr::math::Vec3 rel_rot = swbfvr::math::rotate_vec3(swbfvr::math::quat_from_roll_rad(roll), rel);
        const swbfvr::math::Vec3 p_rolled_local{g.x + rel_rot.x, g.y + rel_rot.y, g.z + rel_rot.z};
        const swbfvr::math::Vec3 p_world_rolled = world_from_local(base_tf, p_rolled_local);

        const float len_xz = std::hypot(bb.x, bb.z);
        const swbfvr::math::Vec3 back_h{bb.x / len_xz, 0.0f, bb.z / len_xz};
        const swbfvr::math::Vec3 right_h{back_h.z, 0.0f, -back_h.x};
        const swbfvr::math::Vec3 tot_h{walk_h.x + 0.12f, walk_h.y + 0.10f, walk_h.z - 0.08f};
        const swbfvr::math::Vec3 p_world_expected{
            p_world_rolled.x + tot_h.x * right_h.x + tot_h.z * back_h.x,
            p_world_rolled.y + tot_h.y,
            p_world_rolled.z + tot_h.x * right_h.z + tot_h.z * back_h.z,
        };
        const swbfvr::math::Vec3 p_eye_expected = view_from_world(eye_walk_tf, p_world_expected);

        check(near_f(p_eye_rendered.x, p_eye_expected.x, 1e-4f) &&
                  near_f(p_eye_rendered.y, p_eye_expected.y, 1e-4f) &&
                  near_f(p_eye_rendered.z, p_eye_expected.z, 1e-4f),
              "1P weapon 6DOF eye-space projection matches exact rolled+translated blaster even after 1.5m room walk");
    }

    // 3. StereoSBS local Y/Z lowering offset shifts rendered 1P blaster lower (-Y) and forward (-Z) in eye space
    {
        swbfvr::math::FirstPersonWeaponDelta d{};
        d.cancel_head_translation = false;
        d.apply_hand_6dof = false;
        d.base_y_offset = -0.12f;
        d.base_z_offset = -0.04f;
        float fp_tf[16]{};
        swbfvr::math::compute_first_person_weapon_view_transform(base_tf, base_tf, d, 1.0f, fp_tf);
        // Weapon vertex at (0,0,0) in base_tf should appear at (0, -0.12, -0.04) in fp_tf eye space
        const float dx = base_tf[12] - fp_tf[12];
        const float dy = base_tf[13] - fp_tf[13];
        const float dz = base_tf[14] - fp_tf[14];
        const float vx = dx * fp_tf[0] + dy * fp_tf[1] + dz * fp_tf[2];
        const float vy = dx * fp_tf[4] + dy * fp_tf[5] + dz * fp_tf[6];
        const float vz = dx * fp_tf[8] + dy * fp_tf[9] + dz * fp_tf[10];
        check(near_f(vx, 0.0f, 1e-4f) && near_f(vy, -0.12f, 1e-4f) && near_f(vz, -0.04f, 1e-4f),
              "StereoSBS base_y/z_offset lowers blaster 12cm down and 4cm forward in T_base local space");
    }
}

void test_weapon_grip_and_sync() {
    using namespace swbfvr::math;
    constexpr float kD = 0.0174532925f;
    const Vec3 anchor{0.2f, 1.6f, -0.1f};
    const Vec3 head{0.35f, 1.55f, -0.25f};
    const Vec3 eye{0.382f, 1.55f, -0.25f};
    const Vec3 hand{0.50f, 1.28f, -0.62f};
    const Quat q_eye = mul(mul(quat_from_yaw_rad(12 * kD), quat_from_pitch_rad(-9 * kD)), quat_from_roll_rad(3 * kD));
    const float hy = -14 * kD, hp = 22 * kD, hr = 35 * kD;
    const Quat q_hand = mul(mul(quat_from_yaw_rad(hy), quat_from_pitch_rad(hp)), quat_from_roll_rad(hr));
    const float world0[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 340,327,446,0};
    auto sub3 = [](Vec3 a, Vec3 b) { return Vec3{a.x - b.x, a.y - b.y, a.z - b.z}; };
    auto to_world = [](const float m[16], Vec3 p) {
        return Vec3{p.x*m[0]+p.y*m[4]+p.z*m[8]+m[12], p.x*m[1]+p.y*m[5]+p.z*m[9]+m[13], p.x*m[2]+p.y*m[6]+p.z*m[10]+m[14]}; };
    auto to_view = [](const float m[16], Vec3 w) {
        const Vec3 d{w.x-m[12], w.y-m[13], w.z-m[14]};
        return Vec3{d.x*m[0]+d.y*m[1]+d.z*m[2], d.x*m[4]+d.y*m[5]+d.z*m[6], d.x*m[8]+d.y*m[9]+d.z*m[10]}; };
    // Where a weapon vertex ends up in tracking space when the game camera was built from aim (ay, ap).
    auto place = [&](float ay, float ap, Vec3 vertex, Vec3 offset, bool locked) {
        float base[16]{}, eye_tf[16]{}, fp[16]{};
        compose_vr_camera_transform(world0, {0, 0, 0}, mul(quat_from_yaw_rad(ay), quat_from_pitch_rad(ap)), 1.0f, base);
        float ey = 0, ep = 0, er = 0;
        extract_euler_yxz(q_eye, ey, ep, er);
        compose_vr_camera_transform(base, rotate_vec3(quat_from_yaw_rad(-ay), sub3(eye, anchor)),
            mul(mul(quat_from_yaw_rad(ey - ay), quat_from_pitch_rad(ep - ap)), quat_from_roll_rad(er)), 1.0f, eye_tf);
        FirstPersonWeaponDelta d{};
        d.head_offset_world = sub3(head, anchor);
        d.hand_offset_from_head = sub3(hand, head);
        d.hand_roll_rad = hr;
        d.aim_yaw_rad = ay;
        d.aim_pitch_rad = ap;
        d.base_y_offset = -0.12f;
        d.base_z_offset = -0.04f;
        d.apply_hand_6dof = true;
        d.lock_grip_to_hand = locked;
        d.hand_orient = q_hand;
        d.grip_offset = offset;
        compute_first_person_weapon_view_transform(base, eye_tf, d, 1.0f, fp);
        check(swbfvr::engine::is_orthonormal_transform4x4(fp), "locked weapon transform is a rigid transform");
        const Vec3 v = to_view(fp, to_world(base, vertex));
        const Vec3 r = rotate_vec3(q_eye, v);
        return Vec3{r.x + eye.x, r.y + eye.y, r.z + eye.z};
    };
    auto dist = [](Vec3 a, Vec3 b) { return std::sqrt((a.x-b.x)*(a.x-b.x)+(a.y-b.y)*(a.y-b.y)+(a.z-b.z)*(a.z-b.z)); };
    const Vec3 grip{0.15f, -0.18f, -0.32f}, muzzle{0.15f, -0.10f, -0.85f};
    // The aim used by the game is up to several degrees old while the hand moves.
    float worst_new = 0.0f, worst_old = 0.0f;
    const Vec3 fresh_g = place(hy, hp, grip, {}, true), fresh_m = place(hy, hp, muzzle, {}, true);
    const Vec3 old_g = place(hy, hp, grip, {}, false), old_m = place(hy, hp, muzzle, {}, false);
    for (float e : {-6.0f, -2.0f, 1.0f, 4.0f}) {
        const float ay = hy + e * kD, ap = hp - 0.7f * e * kD;
        worst_new = std::max({worst_new, dist(place(ay, ap, grip, {}, true), fresh_g), dist(place(ay, ap, muzzle, {}, true), fresh_m)});
        worst_old = std::max({worst_old, dist(place(ay, ap, grip, {}, false), old_g), dist(place(ay, ap, muzzle, {}, false), old_m)});
    }
    std::printf("weapon shift from a stale aim: before %.1f mm, now %.3f mm\n", worst_old * 1000, worst_new * 1000);
    check(worst_new < 5e-4f, "weapon does not move when the game's aim sample is stale");
    check(worst_old > 0.02f, "test covers a case the old maths got wrong");

    // Arms placed by the game at a different moment than the camera: with the right rig transform they stay put.
    {
        float cam_tf[16]{}, rig_tf[16]{}, eye_tf[16]{}, fp[16]{}, same[16]{};
        turn_transform_to(world0, hy, hp, cam_tf);
        compose_vr_camera_transform(cam_tf, {0.03f, 0, 0}, quat_from_yaw_rad(0.1f), 1.0f, eye_tf);
        FirstPersonWeaponDelta d{};
        d.apply_hand_6dof = d.lock_grip_to_hand = d.cancel_head_translation = true;
        d.aim_yaw_rad = hy;
        d.aim_pitch_rad = hp;
        d.hand_orient = q_hand;
        d.hand_offset_from_head = sub3(hand, head);
        compute_first_person_weapon_view_transform(cam_tf, eye_tf, d, 1.0f, same);
        const Vec3 want = to_view(same, to_world(cam_tf, muzzle));
        float worst = 0.0f, worst_before = 0.0f;
        for (float e : {-3.0f, 1.0f, 4.0f}) {
            turn_transform_to(cam_tf, hy + e * kD, hp, rig_tf);
            rig_tf[12] += 0.02f;
            const Vec3 vertex = to_world(rig_tf, muzzle);
            compute_first_person_weapon_view_transform(cam_tf, eye_tf, d, 1.0f, fp, rig_tf);
            worst = std::max(worst, dist(to_view(fp, vertex), want));
            worst_before = std::max(worst_before, dist(to_view(same, vertex), want));
        }
        std::printf("arms placed at another moment: before %.1f mm, now %.3f mm\n", worst_before * 1000, worst * 1000);
        check(worst < 5e-4f && worst_before > 0.03f, "arms stay put when their own transform is used");
        swbfvr::hooks::CameraPatchMatch cam{};
        std::memcpy(cam.base_transform, cam_tf, sizeof(cam_tf));
        std::memcpy(cam.previous_transform, world0, sizeof(world0));
        cam.trail.count = 1;
        cam.trail.records[0].game_yaw = 3.14159265f - (hy + 2.0f * kD);
        cam.trail.records[0].game_pitch = hp;
        check(swbfvr::hooks::choose_rig_transform(1, cam, rig_tf) && near_f(std::atan2(rig_tf[8], rig_tf[10]), hy + 2.0f * kD, 1e-4f),
              "arms follow the latest aim");
        check(!swbfvr::hooks::choose_rig_transform(0, cam, rig_tf) && !swbfvr::hooks::choose_rig_transform(2, cam, rig_tf),
              "off, or no older aim");
        cam.trail.records[0].game_yaw += 1.0f;
        check(!swbfvr::hooks::choose_rig_transform(1, cam, rig_tf), "a jump is ignored");
    }

    // Barrel direction follows the hand.
    const Vec3 b0 = place(hy, hp, {0.15f, -0.18f, -0.32f}, {}, true), b1 = place(hy, hp, {0.15f, -0.18f, -1.32f}, {}, true);
    check(dist(sub3(b1, b0), rotate_vec3(q_hand, {0, 0, -1})) < 1e-3f, "barrel points along the hand");
    // Offsets move the weapon along the hand's own axes.
    const Vec3 mv = sub3(place(hy, hp, grip, {0.05f, 0.03f, 0.08f}, true), fresh_g);
    check(dist(mv, rotate_vec3(q_hand, {0.05f, 0.03f, -0.08f})) < 1e-3f, "grip offsets are right/up/forward of the hand");

    // Shots start at the same point of the drawn weapon, whatever the aim's age or the pitch
    for (float e : {0.0f, 3.0f}) {
        const float ay = hy + e * kD, ap = hp - e * kD;
        const Vec3 off{0.08f, -0.03f, -0.13f};
        FirstPersonWeaponDelta d{};
        d.head_offset_world = sub3(head, anchor);
        d.hand_offset_from_head = sub3(hand, head);
        d.aim_yaw_rad = ay;
        d.aim_pitch_rad = ap;
        d.base_y_offset = -0.12f;
        d.base_z_offset = -0.04f;
        d.apply_hand_6dof = true;
        d.lock_grip_to_hand = true;
        d.hand_orient = q_hand;
        d.grip_offset = off;
        const Vec3 m = compute_muzzle_in_aim_space(d, -0.03f, 0.08f, 0.40f);
        const Vec3 w = rotate_vec3(mul(quat_from_yaw_rad(ay), quat_from_pitch_rad(ap)), m);
        const Vec3 drawn = place(ay, ap, {0.15f - 0.03f, -0.18f + 0.08f, -0.32f - 0.40f}, off, true);
        check(dist({w.x + anchor.x, w.y + anchor.y, w.z + anchor.z}, drawn) < 1e-3f,
              "shot origin sits on the drawn weapon");
    }

    // Smoothing
    PoseSmoother sm;
    float jitter_in = 0, jitter_out = 0;
    Vec3 prev{};
    for (int i = 0; i < 200; ++i) {
        const float n = ((i * 7919) % 17 - 8) * 0.0001f;
        Vec3 p{n, 0, 0};
        Quat q{};
        sm.update(p, q, 1 / 72.0f, 1);
        if (i > 20) { jitter_in = std::max(jitter_in, std::fabs(n)); jitter_out = std::max(jitter_out, std::fabs(p.x - prev.x)); }
        prev = p;
    }
    check(jitter_out < jitter_in, "smoothing steadies a still hand");
    PoseSmoother mv_sm;
    float lag = 0;
    for (int i = 0; i < 72; ++i) { Vec3 p{i / 72.0f, 0, 0}; const float raw = p.x; Quat q{}; mv_sm.update(p, q, 1 / 72.0f, 1); lag = raw - p.x; }
    std::printf("smoothing lag at 1 m/s (Low): %.1f ms\n", lag * 1000);
    check(lag < 0.005f, "Low smoothing lags a 1 m/s hand by under 5 ms");
    PoseSmoother off;
    Vec3 p0{1, 2, 3}, p1{1.01f, 2, 3};
    Quat q0{};
    off.update(p0, q0, 0.014f, 0);
    off.update(p1, q0, 0.014f, 0);
    check(near_f(p1.x, 1.01f), "smoothing off passes poses through");

    // Pairing a camera with the aim update that produced it
    using namespace swbfvr::hooks;
    constexpr float kPi = 3.14159265f;
    const AimRecord rec[3] = {{0.30f, 0.10f, -0.50f, 0.10f}, {0.26f, 0.08f, -0.46f, 0.08f}, {0.22f, 0.06f, -0.42f, 0.06f}};
    AimRecord out{};
    check(match_aim_record(rec, 3, kPi - 0.30f, 0.10f, out) == AimMatch::Newest && near_f(out.applied_yaw, -0.50f), "camera from newest aim");
    check(match_aim_record(rec, 3, kPi - 0.26f, 0.08f, out) == AimMatch::Older && near_f(out.applied_yaw, -0.46f), "camera from previous aim");
    check(match_aim_record(rec, 3, kPi - 0.28f, 0.09f, out) == AimMatch::Between && near_f(out.applied_yaw, -0.48f, 1e-3f), "camera between two aims");
    check(match_aim_record(rec, 3, kPi - 0.60f, 0.10f, out) == AimMatch::None, "unrelated camera is not paired");
    const AimRecord same[2] = {{0.3f, 0.1f, 0.5f, 0.1f}, {0.3f, 0.1f, 0.4f, 0.1f}};
    check(match_aim_record(same, 2, kPi - 0.3f, 0.1f, out) == AimMatch::Newest && near_f(out.applied_yaw, 0.5f), "still aim uses the newest");
}

void test_frostbite_quality_controls() {
    using namespace swbfvr::engine;
    check(offsets::kCiMeshSettings == 0x142FE8670ull, "address");
    check(offsets::kCiShaderSystemSettings == 0x142FE7EF0ull, "address");
    static_assert(offsets::kMsGlobalLodScale == 0x0024);
    static_assert(offsets::kMsShadowDistanceScale == 0x0028);
    static_assert(offsets::kSssMipmapBias == 0x0064);
    static_assert(offsets::kSssForceMaxAnisotropy == 0x0070);
    static_assert(offsets::kWrsTemporalAASharpness == 0x0280);
    static_assert(offsets::kWrsSmaaPredicatedThresholdingEnable == 0x041A);
    static_assert(offsets::kPpsDynamicAOMethod == 0x01A0);
    static_assert(offsets::kAaModeSmaa1x == 6u);
    static_assert(offsets::kAaModeTemporalAA == 8u);
    static_assert(offsets::kResampleLanczosSeparable == 4u);
    static_assert(offsets::kResampleBicubicSharpSeparable == 6u);

    check(parse_aa_mode("smaa") == offsets::kAaModeSmaa1x, "parse_aa_mode smaa=6");
    check(parse_aa_mode("taa") == offsets::kAaModeTemporalAA, "parse_aa_mode taa=8");
    check(parse_aa_mode("fxaa") == offsets::kAaModeFxaaHigh, "parse_aa_mode fxaa=3");
    check(parse_aa_mode("none") == offsets::kAaModeNone, "parse_aa_mode none=0");
    check(parse_aa_mode("invalid") == offsets::kAaModeSmaa1x, "parse_aa_mode fallback=smaa");
    check(std::string(aa_mode_name(offsets::kAaModeSmaa1x)) == "smaa", "aa_mode_name smaa");
    check(std::string(aa_mode_name(offsets::kAaModeTemporalAA)) == "taa", "aa_mode_name taa");

    check(parse_resample_mode("lanczos") == offsets::kResampleLanczosSeparable, "parse_resample lanczos=4");
    check(parse_resample_mode("bicubic_sharp") == offsets::kResampleBicubicSharpSeparable, "parse_resample bicubic_sharp=6");
    check(parse_resample_mode("bicubic") == offsets::kResampleBicubic, "parse_resample bicubic=2");
    check(parse_resample_mode("linear") == offsets::kResampleLinear, "parse_resample linear=1");

    // Vision Pro M5 SSAA preset (vr_scale=0.85 -> 3488x2800, sbs_res_scale=1.15 -> 4012x3220)
    uint32_t rw = 0, rh = 0;
    compute_sbs_internal_size(3488, 2800, 1.15f, true, rw, rh);
    check(rw == 4012u && rh == 3220u, "SSAA 3488x2800 * 1.15 = 4012x3220 (unlocked past 3200x2560)");

    // Vision Pro native 4K/eye 1:1 (vr_scale=1.00 -> 4096x3288, sbs_res_scale=1.00)
    compute_sbs_internal_size(4096, 3288, 1.00f, true, rw, rh);
    check(rw == 4096u && rh == 3288u, "Native 4K/eye 4096x3288 * 1.00 stays exact 1:1");

    // Vision Pro Max SSAA (4096x3288 * 1.10 -> 4508x3620, safely inside 4608x3840 & 16.5 MP/eye)
    compute_sbs_internal_size(4096, 3288, 1.10f, true, rw, rh);
    check(rw >= 4480u && rw <= 4608u && rh >= 3600u && rh <= 3840u && (rw % 4u == 0u) && (rh % 4u == 0u),
          "Max SSAA 4096x3288 * 1.10 stays aligned and within DX11 ceiling");

    // Extreme request (4096x3288 * 1.50) gets safely clamped to <= 4608x3840 and <= 16.6 MP/eye
    compute_sbs_internal_size(4096, 3288, 1.50f, true, rw, rh);
    check(rw <= 4608u && rh <= 3840u && (static_cast<uint64_t>(rw) * rh) <= 16700000ull,
          "Extreme SSAA request clamps safely to VRAM ceiling");

    // Downscaling (3072x2472 * 0.75) works cleanly
    compute_sbs_internal_size(3072, 2472, 0.75f, true, rw, rh);
    check(rw == 2304u && rh == 1856u, "Downscale 3072x2472 * 0.75 = 2304x1856");
}

void test_v013_comfort_twohanded_gestures_and_menu() {
    constexpr float kDegToRad = 0.017453292519943295f;

    // 1. Config defaults, parsing, and atomic config::save round-trip
    {
        const swbfvr::config::Config def{};
        check(def.turn_mode == "smooth", "v0.13 default turn_mode=smooth");
        check(near_f(def.snap_turn_deg, 30.0f), "v0.13 default snap_turn_deg=30");
        check(near_f(def.comfort_vignette, 0.0f), "v0.13 default comfort_vignette=0");
        check(!def.left_handed && !def.left_handed_swap_sticks, "v0.13 default left_handed=0");
        check(def.horizon_lock, "default horizon_lock=true");
        check(def.two_handed_grip, "v0.13 default two_handed_grip=true");
        check(near_f(def.height_offset_m, 0.0f), "v0.13 default height_offset_m=0");
        check(def.reticle_style == "crosshair", "v0.13 default reticle_style=crosshair");
        check(def.vr_melee_gesture, "v0.13 default vr_melee_gesture=true");
        check(!def.vr_cooling_gesture, "v0.13 default vr_cooling_gesture=false");

        swbfvr::config::Config cfg{};
        cfg.vr_scale = 0.90f;
        cfg.turn_mode = "snap";
        cfg.snap_turn_deg = 45.0f;
        cfg.comfort_vignette = 0.50f;
        cfg.left_handed = true;
        cfg.left_handed_swap_sticks = true;
        cfg.horizon_lock = false;
        cfg.thumbrest_dpad = false;
        cfg.grip_right_m = 0.03f;
        cfg.grip_up_m = -0.07f;
        cfg.grip_forward_m = 0.12f;
        cfg.weapon_smoothing = 3;
        cfg.arm_sync = 2;
        cfg.fire_from_gun = false;
        cfg.muzzle_forward_m = 0.55f;
        cfg.muzzle_up_m = -0.05f;
        cfg.muzzle_right_m = 0.07f;
        cfg.turn_speed_deg = 200.0f;
        cfg.two_handed_grip = false;
        cfg.height_offset_m = 0.25f;
        cfg.reticle_style = "dot";
        cfg.vr_melee_gesture = false;
        cfg.vr_cooling_gesture = true;

        const std::filesystem::path tmp_ini = std::filesystem::temp_directory_path() / "swbfvr_v013_save_test.ini";
        std::error_code ec;
        std::filesystem::remove(tmp_ini, ec);
        check(swbfvr::config::save(tmp_ini, cfg), "config::save writes INI atomically");
        const swbfvr::config::Config reloaded = swbfvr::config::load(tmp_ini);
        std::filesystem::remove(tmp_ini, ec);

        check(near_f(reloaded.vr_scale, 0.90f), "save round-trip vr_scale=0.90");
        check(reloaded.turn_mode == "snap", "save round-trip turn_mode=snap");
        check(near_f(reloaded.snap_turn_deg, 45.0f), "save round-trip snap_turn_deg=45");
        check(near_f(reloaded.comfort_vignette, 0.50f), "save round-trip comfort_vignette=0.50");
        check(reloaded.left_handed && reloaded.left_handed_swap_sticks, "save round-trip left_handed+sticks");
        check(near_f(reloaded.grip_right_m, 0.03f) && near_f(reloaded.grip_up_m, -0.07f) &&
                  near_f(reloaded.grip_forward_m, 0.12f) && reloaded.weapon_smoothing == 3 && reloaded.arm_sync == 2,
              "save round-trip grip offsets");
        check(!reloaded.thumbrest_dpad, "save round-trip thumbrest_dpad");
        check(!reloaded.fire_from_gun && near_f(reloaded.muzzle_forward_m, 0.55f) &&
                  near_f(reloaded.muzzle_up_m, -0.05f) && near_f(reloaded.muzzle_right_m, 0.07f) &&
                  near_f(reloaded.turn_speed_deg, 200.0f),
              "save round-trip muzzle and turn speed");
        check(!reloaded.horizon_lock, "save round-trip horizon_lock=0");
        {
            swbfvr::xr::ControllerState hs{};
            hs.active = true; hs.look_x = 0.8f; hs.look_y = 0.9f; hs.move_y = 0.7f;
            swbfvr::xr::XInputMappingOptions ho{};
            check(swbfvr::xr::map_to_xinput(hs, ho).sThumbRY > 20000, "look pitch passes when unlocked");
            ho.lock_look_pitch = true;
            const auto hg = swbfvr::xr::map_to_xinput(hs, ho);
            check(hg.sThumbRY == 0 && hg.sThumbRX > 20000 && hg.sThumbLY > 15000, "horizon lock drops only look pitch");
            using swbfvr::hooks::next_aim_pitch;
            check(near_f(next_aim_pitch(0.12f, 0.09f, 0.01f, true, 1.0f, true), 0.09f), "locked pitch equals head pitch");
            check(near_f(next_aim_pitch(0.12f, 0.09f, 2.0f, false, 1.0f, true), 0.09f), "locked pitch survives tracking jump");
            check(near_f(next_aim_pitch(0.12f, 0.09f, 0.01f, true, 1.0f, false), 0.13f), "unlocked pitch keeps old behaviour");
            check(near_f(next_aim_pitch(0.12f, 0.09f, 2.0f, false, 1.0f, false), 0.12f), "unlocked pitch ignores tracking jump");
            check(near_f(next_aim_pitch(0.0f, 1.6f, 0.0f, true, 1.0f, true), 1.466f), "locked pitch is clamped");
        }
        check(!reloaded.two_handed_grip, "save round-trip two_handed_grip=0");
        check(near_f(reloaded.height_offset_m, 0.25f), "save round-trip height_offset_m=0.25");
        check(reloaded.reticle_style == "dot", "save round-trip reticle_style=dot");
        check(!reloaded.vr_melee_gesture && reloaded.vr_cooling_gesture, "save round-trip gestures");
    }

    // 2. Two-handed virtual stock aim quaternion
    {
        const swbfvr::math::Vec3 pri_pos{0.15f, -0.20f, -0.25f};
        const swbfvr::math::Quat pri_ori = swbfvr::math::quat_from_roll_rad(18.0f * kDegToRad);
        // Support hand 0.35m ahead, slightly left (-X) and up (+Y)
        const swbfvr::math::Vec3 sup_pos{0.15f - 0.08f, -0.20f + 0.05f, -0.25f - 0.34f};
        swbfvr::math::Quat two_q{};
        check(swbfvr::math::compute_two_handed_aim_quat(pri_pos, pri_ori, sup_pos, two_q),
              "compute_two_handed_aim_quat succeeds for realistic foregrip");

        const swbfvr::math::Vec3 aim_fwd = swbfvr::math::rotate_vec3(two_q, {0.0f, 0.0f, -1.0f});
        const float dist = std::sqrt(0.08f * 0.08f + 0.05f * 0.05f + 0.34f * 0.34f);
        check(near_f(aim_fwd.x, -0.08f / dist, 1e-4f) &&
              near_f(aim_fwd.y, 0.05f / dist, 1e-4f) &&
              near_f(aim_fwd.z, -0.34f / dist, 1e-4f),
              "two-handed aim -Z aligns exactly along primary->support vector");

        float ty = 0.0f, tp = 0.0f, tr = 0.0f;
        swbfvr::math::extract_euler_yxz(two_q, ty, tp, tr);
        check(near_f(tr, 18.0f * kDegToRad, 1e-3f), "two-handed aim preserves primary hand roll");

        // Rejects too close (<10cm), too far (>65cm), and behind primary hand
        check(!swbfvr::math::compute_two_handed_aim_quat(pri_pos, pri_ori, {0.15f, -0.20f, -0.30f}, two_q),
              "two-handed rejects support hand < 10cm");
        check(!swbfvr::math::compute_two_handed_aim_quat(pri_pos, pri_ori, {0.15f, -0.20f, -1.10f}, two_q),
              "two-handed rejects support hand > 65cm");
        check(!swbfvr::math::compute_two_handed_aim_quat(pri_pos, pri_ori, {0.15f, -0.20f, +0.10f}, two_q),
              "two-handed rejects support hand behind primary hand");
    }

    // 3. SnapTurnProcessor (hysteresis, direction, repeat cadence)
    {
        swbfvr::xr::SnapTurnProcessor snap;
        const float d0 = snap.update(0.20f, 1000, 30.0f);
        check(near_f(d0, 0.0f), "snap turn ignores deadzone");
        const float d1 = snap.update(0.85f, 1020, 30.0f);
        check(near_f(d1, -30.0f * kDegToRad, 1e-4f), "snap turn right returns -30 deg");
        const float d2 = snap.update(0.85f, 1150, 30.0f);
        check(near_f(d2, 0.0f), "snap turn suppresses repeat before 320ms");
        const float d3 = snap.update(0.85f, 1360, 30.0f);
        check(near_f(d3, -30.0f * kDegToRad, 1e-4f), "snap turn repeats after 320ms hold");
        const float d4 = snap.update(0.0f, 1400, 30.0f);
        check(near_f(d4, 0.0f), "snap turn resets on neutral");
        const float d5 = snap.update(-0.90f, 1420, 45.0f);
        check(near_f(d5, +45.0f * kDegToRad, 1e-4f), "snap turn left returns +45 deg immediately after reset");
    }

    // 4. PhysicalGestureDetector (melee swing + glitch rejection + cooling tap)
    {
        swbfvr::xr::PhysicalGestureDetector gest;
        swbfvr::xr::ControllerState st{};
        st.active = true;
        st.aim_poses[1].valid = true;
        st.aim_poses[1].position = {0.2f, 0.0f, -0.3f};
        check(gest.update(st, 1000, true, false, false).event == swbfvr::xr::GestureEvent::None,
              "gesture baseline frame emits None");

        // Fast aim flick (2.5 m/s over 3 frames) must NOT false-trigger melee
        st.aim_poses[1].position = {0.2f, 0.0f, -0.325f};
        gest.update(st, 1010, true, false, false);
        st.aim_poses[1].position = {0.2f, 0.0f, -0.350f};
        gest.update(st, 1020, true, false, false);
        st.aim_poses[1].position = {0.2f, 0.0f, -0.375f};
        check(gest.update(st, 1030, true, false, false).event == swbfvr::xr::GestureEvent::None,
              "gesture 2.5 m/s aim flick does not false-trigger melee");

        // Vigorous melee swing (5.0 m/s = 0.05m per 10ms over 3 consecutive frames = 0.15m travel)
        st.aim_poses[1].position = {0.2f, 0.0f, -0.425f};
        check(gest.update(st, 1040, true, false, false).event == swbfvr::xr::GestureEvent::None,
              "gesture vigorous swing frame 1 waits");
        st.aim_poses[1].position = {0.2f, 0.0f, -0.475f};
        check(gest.update(st, 1050, true, false, false).event == swbfvr::xr::GestureEvent::None,
              "gesture vigorous swing frame 2 waits");
        st.aim_poses[1].position = {0.2f, 0.0f, -0.525f};
        const auto m1 = gest.update(st, 1060, true, false, false);
        check(m1.event == swbfvr::xr::GestureEvent::MeleeSwing && (m1.hand_mask & 2) != 0,
              "gesture 3-frame vigorous melee swing triggers MeleeSwing on right hand");

        // Cooldown suppresses immediate re-trigger
        st.aim_poses[1].position = {0.2f, 0.0f, -0.575f};
        gest.update(st, 1070, true, false, false);
        st.aim_poses[1].position = {0.2f, 0.0f, -0.625f};
        gest.update(st, 1080, true, false, false);
        st.aim_poses[1].position = {0.2f, 0.0f, -0.675f};
        check(gest.update(st, 1090, true, false, false).event == swbfvr::xr::GestureEvent::None,
              "gesture melee cooldown blocks repeat");

        // Tracking teleport glitch (>12 m/s) does NOT trigger melee even after cooldown
        st.aim_poses[1].position = {0.2f, 0.0f, -2.00f};
        gest.update(st, 2000, true, false, false);
        st.aim_poses[1].position = {0.2f, 0.0f, -4.00f};
        gest.update(st, 2010, true, false, false);
        st.aim_poses[1].position = {0.2f, 0.0f, -6.00f};
        check(gest.update(st, 2020, true, false, false).event == swbfvr::xr::GestureEvent::None,
              "gesture rejects >12 m/s tracking glitch");

        // Optional cooling-flush tap (off-hand taps from 25cm to 10cm at ~1.5 m/s)
        gest.reset();
        st.aim_poses[0].valid = true;
        st.aim_poses[1].valid = true;
        st.aim_poses[1].position = {0.15f, -0.20f, -0.35f};
        st.aim_poses[0].position = {-0.10f, -0.20f, -0.35f};  // 25cm apart
        gest.update(st, 3000, false, true, false);
        st.aim_poses[0].position = {0.05f, -0.20f, -0.35f};   // 10cm apart, moved 15cm in 80ms (~1.87 m/s)
        const auto c1 = gest.update(st, 3080, false, true, false);
        check(c1.event == swbfvr::xr::GestureEvent::CoolingFlush,
              "gesture off-hand tap triggers CoolingFlush");
    }

    // 5. Left-handed XInput mapping + foregrip bumper suppression + Menu+R3 shortcut
    {
        swbfvr::xr::ControllerState st{};
        st.active = true;
        st.left_trigger = 1.0f;
        st.right_trigger = 0.25f;
        st.left_grip = 1.0f;
        st.right_grip = 1.0f;
        st.move_x = 0.5f;
        st.look_x = -0.8f;

        swbfvr::xr::XInputMappingOptions opts{};
        opts.left_handed_triggers = true;
        opts.left_handed_swap_sticks = true;
        opts.suppress_left_grip = true;
        const XINPUT_GAMEPAD gp = swbfvr::xr::map_to_xinput(st, opts);
        check(gp.bRightTrigger == 255 && gp.bLeftTrigger >= 63 && gp.bLeftTrigger <= 64,
              "left-handed mapping swaps LT/RT triggers");
        check(gp.sThumbLX < -20000 && gp.sThumbRX > 15000,
              "left-handed stick swap swaps LX/RX");
        check((gp.wButtons & XINPUT_GAMEPAD_LEFT_SHOULDER) == 0 &&
              (gp.wButtons & XINPUT_GAMEPAD_RIGHT_SHOULDER) != 0,
              "suppress_left_grip suppresses LB without blocking RB");

        swbfvr::xr::ControllerShortcutProcessor sc;
        swbfvr::xr::ControllerState mst{};
        mst.active = true;
        mst.menu = true;
        sc.process(mst, 4000, true);
        mst.menu = true;
        mst.right_stick_click = true;
        const auto sr = sc.process(mst, 4030, true);
        check(sr.action == swbfvr::xr::ShortcutAction::ToggleVrMenu && !mst.right_stick_click && !mst.menu,
              "shortcut Menu+R3 triggers ToggleVrMenu cleanly");
    }

    // 6. VrMenu navigation, adjustment, closing, and RGBA8 rasterization
    {
        swbfvr::xr::VrMenu menu;
        check(!menu.is_open(), "VrMenu starts closed");
        menu.set_open(true, 1000);
        check(menu.is_open(), "VrMenu opens");

        swbfvr::xr::VrMenuDisplayState disp{};
        disp.mode_label = "StereoSBS";
        disp.fps = 90.0f;
        disp.eye_w = 3688;
        disp.eye_h = 2960;
        check(menu.render_if_needed(disp, 1000) && menu.texture_version() == 1u,
              "VrMenu rasterizes initial frame and bumps version");
        check(!menu.render_if_needed(disp, 1100) && menu.texture_version() == 1u,
              "VrMenu skips redundant rasterization when unchanged");

        // Verify non-zero opaque pixels exist in rendered panel
        const uint8_t* px = menu.rgba_pixels();
        bool has_opaque = false;
        for (size_t i = 3; i < static_cast<size_t>(swbfvr::xr::VrMenu::kWidth) * swbfvr::xr::VrMenu::kHeight * 4u; i += 4) {
            if (px[i] > 200) { has_opaque = true; break; }
        }
        check(has_opaque, "VrMenu RGBA8 buffer contains rendered UI pixels");

        // Move down after 180ms open grace window
        swbfvr::xr::ControllerState c{};
        c.active = true;
        c.move_y = -0.9f;
        const auto a1 = menu.update_input(c, {}, 1250);
        check(a1.navigated && menu.selected_index() == 1, "VrMenu stick down advances selection to index 1");

        // Adjust right via stick X
        c.move_y = 0.0f;
        c.move_x = 0.9f;
        const auto a2 = menu.update_input(c, {}, 1300);
        check(a2.adjust && a2.item == swbfvr::xr::VrMenuItemId::AimMode && a2.delta == 1,
              "VrMenu stick right emits adjust +1 on AimMode");

        // Toast bumps version on render
        menu.set_toast("SAVED TO swbfvr.ini!", 1320, 2000);
        check(menu.render_if_needed(disp, 1320) && menu.texture_version() == 2u,
              "VrMenu toast triggers re-rasterization");

        // Release B then press B -> closes menu
        c.move_x = 0.0f;
        c.b = false;
        menu.update_input(c, {}, 1350);
        c.b = true;
        const auto a3 = menu.update_input(c, {}, 1400);
        check(a3.closed && !menu.is_open(), "VrMenu B button closes menu");
    }
}

void test_v120_pimax_locomotion_hud_steamframe() {
    // 1. Pimax Crystal Super proportional eye clamp (<= 4096, aspect preserved, 8-px aligned)
    {
        uint32_t w = 0, h = 0;
        const bool shrunk = swbfvr::math::fit_eye_size(6240, 6280, 0.85f, 4096, 4096, w, h);
        check(shrunk, "Pimax Crystal Super 6240x6280*0.85 triggers proportional shrink");
        check(w <= 4096 && h <= 4096 && (w % 8u) == 0u && (h % 8u) == 0u,
              "Clamped eye size is <=4096 and 8-px aligned");
        check(h == 4096 && w >= 4064 && w <= 4072,
              "Clamped Pimax aspect ratio preserved (~4072x4096)");

        uint32_t avp_w = 0, avp_h = 0;
        const bool avp_shrunk = swbfvr::math::fit_eye_size(4096, 3288, 0.90f, 4096, 4096, avp_w, avp_h);
        check(!avp_shrunk && avp_w == 3688 && avp_h == 2960,
              "Vision Pro 4096x3288*0.90 stays exact 3688x2960 without shrinking");

        uint32_t tiny_w = 0, tiny_h = 0;
        swbfvr::math::fit_eye_size(640, 480, 0.25f, 4096, 4096, tiny_w, tiny_h);
        check(tiny_w >= 256 && tiny_h >= 256, "Minimum 256-px eye dimension enforced");
    }

    // 2. Head-oriented locomotion rotation into aim frame
    {
        constexpr float kHalfPi = 1.5707963268f;
        // Looking straight (head=0), pointing blaster 90 deg right (aim=-pi/2):
        // pushing stick forward (0,+1) must strafe left (-1,0) in aim frame = world forward.
        float x = 0.0f, y = 1.0f;
        swbfvr::math::rotate_move_to_aim_frame(x, y, 0.0f, -kHalfPi);
        check(near_f(x, -1.0f, 1e-4f) && near_f(y, 0.0f, 1e-4f),
              "Head forward with right-aimed blaster -> strafe left in aim frame");

        // Looking 90 deg right (head=-pi/2), pointing blaster straight (aim=0):
        // pushing stick forward (0,+1) must strafe right (+1,0) in aim frame = head forward.
        x = 0.0f; y = 1.0f;
        swbfvr::math::rotate_move_to_aim_frame(x, y, -kHalfPi, 0.0f);
        check(near_f(x, 1.0f, 1e-4f) && near_f(y, 0.0f, 1e-4f),
              "Head right with forward-aimed blaster -> strafe right in aim frame");

        // Looking 90 deg left (head=+pi/2), pointing blaster straight (aim=0):
        x = 0.0f; y = 1.0f;
        swbfvr::math::rotate_move_to_aim_frame(x, y, kHalfPi, 0.0f);
        check(near_f(x, -1.0f, 1e-4f) && near_f(y, 0.0f, 1e-4f),
              "Head left with forward-aimed blaster -> strafe left in aim frame");

        // Identity when head == aim
        x = 0.35f; y = -0.75f;
        swbfvr::math::rotate_move_to_aim_frame(x, y, 0.42f, 0.42f);
        check(near_f(x, 0.35f, 1e-4f) && near_f(y, -0.75f, 1e-4f),
              "Identity move vector when head yaw == aim yaw");
    }

    // 3. Steam Frame dedicated shoulder bumpers + physical raw_dpad mapping
    {
        swbfvr::xr::ControllerState st{};
        st.active = true;
        st.left_bumper = true;
        st.right_bumper = true;
        st.raw_dpad = XINPUT_GAMEPAD_DPAD_UP;
        swbfvr::xr::XInputMappingOptions opts{};
        opts.suppress_left_grip = true;  // Two-handed grip suppresses squeeze, NOT physical bumper
        opts.suppress_right_grip = true;
        const XINPUT_GAMEPAD gp = swbfvr::xr::map_to_xinput(st, opts);
        check((gp.wButtons & XINPUT_GAMEPAD_LEFT_SHOULDER) != 0,
              "Physical left bumper maps to LB even when grip suppressed");
        check((gp.wButtons & XINPUT_GAMEPAD_RIGHT_SHOULDER) != 0,
              "Physical right bumper maps to RB even when grip suppressed");
        check((gp.wButtons & XINPUT_GAMEPAD_DPAD_UP) != 0,
              "Physical raw_dpad maps directly to XInput D-Pad");
    }

    // 4. Config round-trip for locomotion_mode + vr_hud_scale + VR Menu re-render on change
    {
        swbfvr::config::Config def{};
        check(def.locomotion_mode == "head", "Default locomotion_mode is head");
        def.locomotion_mode = "hand";
        def.vr_hud_scale = 1.40f;
        const std::string ini = swbfvr::config::format_default_ini(def);
        swbfvr::config::Config reloaded{};
        swbfvr::config::parse_ini(ini, reloaded);
        check(reloaded.locomotion_mode == "hand", "Round-trip locomotion_mode=hand");
        check(near_f(reloaded.vr_hud_scale, 1.40f, 1e-3f), "Round-trip vr_hud_scale=1.40");

        swbfvr::xr::VrMenu menu;
        menu.set_open(true, 1000);
        swbfvr::xr::VrMenuDisplayState disp{};
        check(menu.render_if_needed(disp, 1000), "Initial v1.2 menu render");
        disp.cfg.locomotion_mode = "hand";
        check(menu.render_if_needed(disp, 1050), "Menu re-renders when locomotion_mode changes");
        disp.cfg.vr_hud_scale = 1.50f;
        check(menu.render_if_needed(disp, 1100), "Menu re-renders when vr_hud_scale changes");

        // Physical D-pad navigates VR menu up/down cleanly
        swbfvr::xr::ControllerState dc{};
        dc.active = true;
        dc.raw_dpad = XINPUT_GAMEPAD_DPAD_DOWN;
        const auto da = menu.update_input(dc, {}, 1250);
        check(da.navigated && menu.selected_index() == 1, "Physical D-pad down navigates VR menu");
    }
}

void test_v131_hud_opacity_and_muzzle_reticle() {
    // 1. vr_hud_opacity config defaults, clamping, INI round-trip, and VrMenu re-render
    {
        swbfvr::config::Config def{};
        check(near_f(def.vr_hud_opacity, 1.0f, 1e-4f), "Default vr_hud_opacity is 1.0");
        def.vr_hud_opacity = 0.60f;
        const std::string ini = swbfvr::config::format_default_ini(def);
        swbfvr::config::Config reloaded{};
        swbfvr::config::parse_ini(ini, reloaded);
        check(near_f(reloaded.vr_hud_opacity, 0.60f, 1e-3f), "Round-trip vr_hud_opacity=0.60");

        swbfvr::config::Config clamped{};
        swbfvr::config::parse_ini("vr_hud_opacity = 0.05\n", clamped);
        check(near_f(clamped.vr_hud_opacity, 0.20f, 1e-4f), "vr_hud_opacity lower clamp to 0.20");
        swbfvr::config::parse_ini("vr_hud_opacity = 2.50\n", clamped);
        check(near_f(clamped.vr_hud_opacity, 1.00f, 1e-4f), "vr_hud_opacity upper clamp to 1.00");

        swbfvr::xr::VrMenu menu;
        menu.set_open(true, 1000);
        swbfvr::xr::VrMenuDisplayState disp{};
        check(menu.render_if_needed(disp, 1000), "Initial v1.3.1 menu render");
        disp.cfg.vr_hud_opacity = 0.50f;
        check(menu.render_if_needed(disp, 1050), "Menu re-renders when vr_hud_opacity changes");
    }

    // 2. Fire-From-Gun 3D reticle ray aligns with live 3D muzzle origin during roomscale + hip-fire
    {
        constexpr float kDegToRad = 0.017453292519943295f;
        const float sym_l = -60.0f * kDegToRad;
        const float sym_r = 60.0f * kDegToRad;
        const float sym_u = 50.0f * kDegToRad;
        const float sym_d = -50.0f * kDegToRad;

        // Player stepped 0.50 m right of anchor, holding blaster at hip (+0.20 m right, -0.25 m down, -0.80 m forward of eye)
        const swbfvr::math::Vec3 anchor{0.0f, 0.0f, 0.0f};
        const swbfvr::math::Vec3 eye{0.50f, 0.0f, 0.0f};
        const swbfvr::math::Vec3 muzzle_off{0.70f, -0.25f, -0.80f};
        const swbfvr::math::Vec3 gun_origin{anchor.x + muzzle_off.x, anchor.y + muzzle_off.y, anchor.z + muzzle_off.z};
        const swbfvr::math::Vec3 aim_dir{0.0f, 0.0f, -1.0f};
        const swbfvr::math::Quat eye_q{0.0f, 0.0f, 0.0f, 1.0f};

        const swbfvr::math::Vec3 pt_muzzle = swbfvr::math::compute_gun_reticle_world_point(
            gun_origin, eye, aim_dir, 12.0f, 1.0f);
        check(near_f(pt_muzzle.x, 0.70f, 1e-5f) && near_f(pt_muzzle.y, -0.25f, 1e-5f) &&
                  near_f(pt_muzzle.z, -12.0f, 1e-5f),
              "Fire-From-Gun reticle stays strictly on live 3D muzzle ray at 12m eye depth");

        float u_m = 0.0f, v_m = 0.0f;
        check(swbfvr::math::project_world_point_to_eye_uv(
                  pt_muzzle, eye, eye_q, sym_l, sym_r, sym_u, sym_d, u_m, v_m) &&
                  u_m > 0.504f && v_m > 0.508f,
              "Muzzle-origin reticle projects onto true barrel ray right/down of eye");

        // Control: anchor-origin reticle would falsely drift left of eye (u < 0.49) during roomscale step right
        const swbfvr::math::Vec3 pt_anchor = swbfvr::math::compute_gun_reticle_world_point(
            anchor, eye, aim_dir, 12.0f, 1.0f);
        float u_a = 0.0f, v_a = 0.0f;
        check(swbfvr::math::project_world_point_to_eye_uv(
                  pt_anchor, eye, eye_q, sym_l, sym_r, sym_u, sym_d, u_a, v_a) &&
                  u_a < 0.490f,
              "Control: anchor-origin reticle drifts left when stepping right in roomscale");

        // Scaled world_scale = 2.0 converts muzzle offset cleanly into tracking space
        const float ws = 2.0f;
        const swbfvr::math::Vec3 gun_origin_ws{
            anchor.x + muzzle_off.x / ws, anchor.y + muzzle_off.y / ws, anchor.z + muzzle_off.z / ws};
        const swbfvr::math::Vec3 pt_ws = swbfvr::math::compute_gun_reticle_world_point(
            gun_origin_ws, eye, aim_dir, 12.0f, ws);
        check(near_f(pt_ws.x, 0.35f, 1e-5f) && near_f(pt_ws.y, -0.125f, 1e-5f) &&
                  near_f(pt_ws.z, -6.0f, 1e-5f),
              "Fire-From-Gun reticle respects world_scale when converting muzzle offset");
    }
}

}  // namespace

int main() {
    test_config_parsing();
    test_aob_scanner();
    test_vr_math();
    test_controller_xinput_map();
    test_logger();
    test_orthonormal_matrix();
    test_stereo_math();
    test_engine_offsets();
    test_safe_resolution_scale();
    test_projective_sky_rays();
    test_camera_patch_ring_buffer();
    test_sbs_aim_cancellation_and_reticle();
    test_controller_shortcuts();
    test_stick_dpad();
    test_firing_data();
    test_weapon_offsets_and_turning();
    test_first_person_weapon_6dof_math();
    test_weapon_grip_and_sync();
    test_frostbite_quality_controls();
    test_v013_comfort_twohanded_gestures_and_menu();
    test_v120_pimax_locomotion_hud_steamframe();
    test_v131_hud_opacity_and_muzzle_reticle();

    if (g_failures != 0) {
        std::fprintf(stderr, "FAILED %d unit tests\n", g_failures);
        return 1;
    }
    std::printf("ALL SWBF2015-VR UNIT TESTS PASSED\n");
    return 0;
}
