#pragma once

#include "entity/core/FileLock.hpp"
#include "entity/core/Types.hpp"

#include <memory>
#include <string>

namespace entity {

/**
 * On a clip of a held program (HeldProgram): what it plays. The document's clip may
 * have another file by now, or be gone, and its media bin entry may have changed.
 */
struct HeldMedia {
    std::string path;  // the file that is decoded
    MediaType   type{MediaType::Unknown};
    std::string inputColorSpace;  // the media bin's choice, "" = none
    std::shared_ptr<FileLockSet> locks;
};

} // namespace entity
