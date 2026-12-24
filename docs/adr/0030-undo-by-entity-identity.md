# ADR-0030: Undo identifies layers by entity id; removed layers are parked

- **Status:** Accepted
- **Date:** 2026-12-23
- **Implemented by:** Issues #122, #123, #124.

## Context

Commands addressed layers as (track index, layer index), and undo resolved the
same indices again. Any edit in between that wasn't on the undo stack, or that
shifted a track, made undo change some other layer. Bringing a deleted layer
back created a new entity, so older commands in the stack lost their target.

Split, duplicate, paste, ripple delete and delete-undo each had their own list
of components to copy, and each list had forgotten different ones.

## Decision

1. **The entity id is a layer's identity for undo.** Indices are how scripts and
   recordings address a layer. An undoable command resolves them the first time
   it runs and keeps the entity (`m_layerPin`, `m_trackPin` on
   `UndoableCommand`). If that entity is gone, undo fails; it never falls back
   to the index.
2. **Removal parks, it doesn't destroy.** `Timeline::parkLayer` strips the
   components and leaves the bare entity tagged `ParkedEntity`, so EnTT can't
   reuse the id. `restoreLayer` puts the components back on the same id. The
   same goes for effect nodes and tracks. Parked ids are released when the undo
   history is cleared (project load and close).
3. **One snapshot type.** `LayerSnapshot` is a copy of the authored components
   listed in `LayerComponents`. Everything that copies or restores a layer uses
   it. Runtime state (decoder, texture slot, remote-patch slot) is reset in the
   copy and provisioned again by the layer-created callback.
4. **A gesture is one command.** Drags and trims write live and commit one
   `MoveLayers` command on release, with the placements before and after.

## Consequences

- A component that can sit on a layer must be added to `LayerComponents`, or to
  `isRuntimeOnlyLayerComponent()`. Forgetting it logs an error the first time
  such a layer is captured.
- `registry.valid(e)` does not mean "still on the timeline". Check for the
  component you need.
- Anything keyed by entity outside the registry has to notice that a layer went
  away and came back. The presenter does it by texture slot and generation.
- Parked ids add up until the project is closed. They are empty entities, one
  per removed layer or effect.
- Creating a layer is undone by parking it, too (#139): `CreateLayersCommand` for
  every command that puts layers on the timeline. Undoing an import also takes the
  track and the timeline length it added.
- Widgets that write straight into a component become `EditPropertiesCommand`: one
  step per drag, holding only the fields that changed. A new field that the
  Properties window edits belongs in `EntityEdit.hpp`.
- Not on the undo stack: calibration (screens, props and projectors: see the addendum).

## Addendum: stage objects (#141)

Screens, props, projectors, outputs, surfaces and routings are parked too when
their windows delete them. Those windows still write to the registry directly;
`WindowManager` compares the stage before and after each of them and makes one
`EditStageCommand` per click, drag or typed text. Undo and redo each record what
they changed, so that a screen's automatic routing goes and comes back with it.

A parked object is `valid()`. Code that holds the id of a stage object has to ask
for the component.

Ctrl+Z must not light or darken a projector or move its picture to another display.
So these are not undoable: the Enabled tick of an output or projector, and an
output's display, resolution and window. An output that comes back is switched off.
Undoing the creation of an output does remove it, also when it is lit by then.
Deleting a model parks it the same way. Not undoable: calibration.
