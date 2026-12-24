#pragma once

/**
 * ClipDecodeState - per-clip-entity decoder. Mirrors the "component = per-entity data" contract used by
 * the rest of the ECS (previously this lived as an std::unordered_map in
 * Engine, which was the wrong home — systems had to reach into Engine for
 * per-entity state instead of iterating components directly).
 *
 * RAII exception (same as Clip): owns a std::unique_ptr and is therefore
 * move-only. Copies are deleted. Components destroyed when the entity is
 * destroyed, releasing the decoder.
 *
 * Access pattern: DecodeSystem + Engine query via
 *   registry.view<Clip, ClipDecodeState>()
 *   registry.try_get<ClipDecodeState>(entity)
 *   registry.emplace<ClipDecodeState>(entity)
 */

#include "entity/core/FileLock.hpp"
#include <memory>

namespace entity {

// Forward declarations — keep this header lean
class Decoder;

struct ClipDecodeState {
    // Opened when the clip gets its file; says which file and type that was.
    // Frames are decoded by DecodeSystem's workers, which open their own.
    std::unique_ptr<Decoder> decoder;
    // Nobody may overwrite the media while a clip has it open.
    std::shared_ptr<FileLockSet> locks;  // a held program keeps them too

    void open(std::unique_ptr<Decoder> opened);

    ClipDecodeState() = default;
    ~ClipDecodeState() = default;

    // Move-only — copies would double-free the owned decoder.
    ClipDecodeState(const ClipDecodeState&) = delete;
    ClipDecodeState& operator=(const ClipDecodeState&) = delete;
    ClipDecodeState(ClipDecodeState&&) noexcept = default;
    ClipDecodeState& operator=(ClipDecodeState&&) noexcept = default;
};

} // namespace entity
