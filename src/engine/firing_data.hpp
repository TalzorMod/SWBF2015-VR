#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

// Finds the game's FiringFunctionData objects (one per weapon fire mode) through its own type tables.
// No fixed addresses: names, field offsets and vtables are all looked up while the game runs.
namespace swbfvr::engine::firing {

struct Span {
    uintptr_t base = 0;
    size_t size = 0;
};

struct Image {
    std::vector<Span> strings;  // Where type and field names live
    std::vector<Span> tables;   // Where type and field tables live
    std::vector<Span> code;
    std::vector<Span> vtables;
};

struct Layout {
    bool valid = false;
    uint32_t shot = 0;  // FiringFunctionData::Shot
    // Within ShotConfigData:
    uint32_t position = 0;
    uint32_t direction = 0;
    uint32_t speed = 0;
    uint32_t visual_at_bone = 0;
    uint32_t force_to_camera = 0;
    std::vector<uintptr_t> vtables;  // Hidden values (see hide), four equal groups, most likely first
};

struct Shot {
    float position[3]{};
    float direction[3]{};
    float speed[3]{};
    uint8_t visual_at_bone = 0;
    uint8_t force_to_camera = 0;
};

Image game_image();
Layout resolve(const Image& image, std::string& report);

// Values being searched for in the heap are kept in this form, so the search never finds its own notes.
inline constexpr uintptr_t kHide = 0x1357000000000000ull;
constexpr uintptr_t hide(uintptr_t v) { return v + kHide; }
constexpr uintptr_t show(uintptr_t v) { return v - kHide; }

// 8-byte aligned addresses in `spans` holding any of `values`. With `hidden`, values and both
// fields of the results use hide().
struct Hit {
    uintptr_t at = 0;
    uintptr_t value = 0;
};
std::vector<Hit> find_values(const std::vector<Span>& spans, const std::vector<uintptr_t>& values, size_t max_hits,
                             bool hidden = false);
std::vector<Span> heap_spans();

bool read_shot(uintptr_t object, const Layout& layout, Shot& out);
bool is_plausible(const Shot& shot);

struct Reached {
    uintptr_t target = 0;  // hidden
    int depth = 0;
};
// Follows pointers outwards from the seed ranges (hidden bases) and returns which `targets` (sorted, hidden) it reaches, nearest
// first. Stops after the level behind the first one with a hit.
std::vector<Reached> reach_targets(const std::vector<Span>& seeds, const std::vector<uintptr_t>& targets,
                                   int max_depth, size_t max_nodes);

// Game data objects near the player's weapon, with the type and asset name the game gives them.
struct Named {
    std::string type;
    std::string name;
    int depth = 0;
    uintptr_t distance = 0;  // From the weapon's link to the pointer that led here
};
class TypeNames {
public:
    explicit TypeNames(const Image& image) : image_(image) {}
    const std::string& of_vtable(uintptr_t vtable);  // Empty if it isn't a game data type

private:
    Image image_;
    std::unordered_map<uintptr_t, std::string> cache_;
};
// Every object whose type mentions "Weapon", nearest first. `links` are hidden addresses.
std::vector<Named> named_weapons(TypeNames& types, const std::vector<uintptr_t>& links, int max_depth, size_t max_nodes);
// The game keeps the soldier's aiming object and the weapon in hand side by side. Given a link to the first,
// returns the weapon object (both hidden), or 0 if this link isn't that pair.
uintptr_t weapon_beside(TypeNames& types, uintptr_t link);
// Asset name of a weapon object, or empty.
std::string weapon_name(TypeNames& types, uintptr_t weapon);
// The parts of `spans` within `reach` bytes of any of `around` (hidden).
std::vector<Span> spans_near(const std::vector<Span>& spans, const std::vector<uintptr_t>& around, uintptr_t reach);
std::string short_weapon_name(const std::string& asset_name);

}  // namespace swbfvr::engine::firing
