#pragma once

#include <string>

namespace swbfvr::hooks {

bool install_sky_hook();
void remove_sky_hook();
void set_sky_projective_fix_active(bool active);
std::string format_sky_status();

}  // namespace swbfvr::hooks
