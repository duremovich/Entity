#pragma once

#include "Command.hpp"

#include <entt/entity/entity.hpp>

namespace entity {

// Command that can be reverted. CommandDispatcher transfers ownership of
// undoable commands onto an undo stack after successful execute(); undo() is
// expected to restore the state that existed before execute() ran.
//
// Undoable property commands capture their "previous" value on the first
// execute(). UI sites that pre-mutate the live state for responsive dragging
// must call the command's setPrevious*() before enqueueing — otherwise the
// auto-capture sees the post-drag value and undo becomes a no-op.
class UndoableCommand : public Command {
public:
    virtual bool undo(Engine& engine) = 0;

    // Default redo just re-runs execute(). Override if execute() captures
    // state that must be preserved on subsequent runs (most commands don't).
    virtual bool redo(Engine& engine) { return execute(engine); }

    // True if what this changed no longer exists and can't come back by undoing
    // something else. The step is then skipped, so that Ctrl+Z still does something.
    virtual bool targetGone(Engine&) const { return false; }

    // final: undoable commands MUST run on the editor thread. On success,
    // CommandDispatcher::processQueue pushes them onto the undo/redo deques,
    // which are unguarded and editor-thread-only (see CommandDispatcher.hpp
    // thread-safety notes). A Show/Either undoable would mutate those deques
    // from the show thread — the race this override makes unrepresentable.
    Affinity getAffinity() const final { return Affinity::Editor; }

protected:
    // What a (trackIndex, layerIndex) address pointed at when the command first
    // ran. Indices shift as tracks and layers come and go, so undo and redo go
    // by these; the indices are only for scripts and descriptions. Entity ids
    // are stable across an undone delete (see ParkedEntity.hpp).
    entt::entity m_layerPin{entt::null};
    entt::entity m_trackPin{entt::null};
};

} // namespace entity
