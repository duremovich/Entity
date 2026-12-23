#pragma once

namespace entity {

/**
 * ParkedEntity - the only component on an entity that an undoable delete took
 * off the timeline.
 *
 * Undo commands identify layers, tracks and effects by entity id. Destroying
 * the entity would let EnTT hand its id to something else and leave every
 * older command in the undo stack pointing at nothing, so a delete that can be
 * undone strips the entity instead and keeps the id reserved. Undo puts the
 * components back on the same id.
 *
 * Parked entities are destroyed when the undo history is cleared (project load
 * and close). See LayerSnapshot.hpp.
 */
struct ParkedEntity {
    bool reserved{true};  // non-empty so views over it hand back a reference
};

} // namespace entity
