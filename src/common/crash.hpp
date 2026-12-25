#pragma once

#include <cstdint>
#include <filesystem>

// Records serious faults to swbfvr_crash.log. It only observes: the fault is always passed on.
namespace swbfvr::crash {

enum class Step : uint32_t {
    BuildViews = 1, BuildViewsPatched, SetupFirstPerson, RvUpdateMain, SkyQuad, AerialPersp, SetComputeShader,
    EyeVec, DrawQuad, AimUpdate, Present, VtableHook, CreateEyeTargets,
};

void install(const std::filesystem::path& path);
void mark(Step step, bool enter);

struct Scope {
    explicit Scope(Step s) : step(s) { mark(step, true); }
    ~Scope() { mark(step, false); }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
    Step step;
};

}  // namespace swbfvr::crash
