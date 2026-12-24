#pragma once

#include <filesystem>

namespace entity {

/** Where the program is, with its shaders/ next to it. Not the working directory. */
std::filesystem::path executableDir();

} // namespace entity
