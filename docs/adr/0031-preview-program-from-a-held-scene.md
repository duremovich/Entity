# ADR-0031: Preview / Program: the program is a held SceneSnapshot

- **Status:** Proposed (needs a decision, see "Open questions"; nothing is built)
- **Date:** 2026-12-24
- **Issue:** #5
- **Builds on:** ADR-0003 (Director/Renderer), ADR-0014 (editor/show threads)

## Context

An operator wants to change a running show without the audience seeing the change
until it is finished: prepare on *preview*, then *take* it to *program*.

The issue sketches this as two compose targets per screen, with clip edits
targeting one or the other. That puts the split in the wrong place. A compose
target is only the result. What has to exist twice is the *document*: clips,
layers, effects, mappings, cues. With two targets and one registry, every edit and
every system would have to know which of the two it is for.

Two registries would do it, but everything that names an entity (undo, selection,
decode workers, texture slots, plugins) would need to know which one it means.

There is already a second copy of the document. Since ADR-0014 the show thread
renders from a `SceneSnapshot` the editor publishes every frame, and reads nothing
else. When the editor hangs, the show runs on from the last snapshot: playhead,
video and audio steering, animation, breaks and GO included. That is a held
program. It only happens by accident today.

## Decision (proposed)

**Hold** freezes the program's document, not its playback:

- Without a hold nothing changes: program follows the document, as now.
- While held, the show thread keeps its snapshot and goes on steering workers and
  evaluating animation from it, through the paths the stall fallback uses. The
  newest snapshot goes to preview instead.
- Preview is an extra set of compose targets, drawn from the newest snapshot and
  shown in the editor's preview window and the stage. Outputs always show program.
- **Take** makes the newest snapshot the program's. *Cut* swaps it at a frame
  boundary. *Auto* renders both for its duration and mixes the finished screen
  pictures; the T-bar sets that mix by hand. Mixing finished pictures works for any
  difference between the two, also when layers were added or removed.
- **Drop** throws the changes away by undoing to the undo position of the hold.

GO, pause and seek always act on the program. In the first version preview uses the
same playhead, so it answers "what would the audience see now with my changes?".

## What it takes

1. **Lifetime.** Anything the held snapshot names must outlive its deletion in the
   document: decode workers, texture and mesh slots, effect revisions. Workers and
   slots are now retired when the editor sees the entity gone. They need one more
   owner, "named by the held snapshot". This is the bulk of the work and the risk.
2. **One clip, two states.** A clip that is trimmed or re-timed in the document
   needs different frames for preview and program, but there is one worker and one
   texture slot per entity. Options: a second worker and slot for clips whose
   timing differs (correct, costs decoding), or preview shows such a clip at the
   program's frame (cheap, wrong exactly where the operator is looking).
   The first is proposed, within the decode worker budget.
3. **Render cost.** Preview doubles the compose passes while held. It may drop to
   half resolution and half rate; program may never wait for it.
4. **GO at a break while held** is applied to the registry by the editor
   (`SectionGoApplied`), from the document's sections, not the program's. While
   held, breaks must come from the snapshot only.
5. **Outputs and calibration.** Dragging a projector's points is an edit too. If it
   is held, the operator sees nothing on the wall. Proposed: outputs, projectors
   and mappings are never held.

## Order of work

1. Hold and Cut, same playhead, with item 1 and "outputs are never held". Test: hold,
   delete the playing clip, assert that the output still moves; take, assert that
   it is gone.
2. Item 2, so trims preview correctly.
3. Auto and the T-bar.
4. A preview playhead of its own ("blind"), if it is still wanted by then.

## Alternatives considered

- **Two compose targets, edits aimed at one of them** (the issue's sketch): see
  Context. Every command and system would have to be told which.
- **Two registries / two projects open:** the cleanest separation, and a possible
  later step for "load the next show while this one runs". Take would have to match
  entities between the two to keep running clips running.
- **Per-property staging** (edits are kept aside as overrides): works for faders and
  transforms, not for structure (adding, splitting, re-timing).

## Open questions

1. Is this for changing a running cue list ("fix it live"), or for a VJ who mixes
   between two looks? The first is what this describes. The second is better served
   by two clip decks and needs no hold.
2. Does an audio edit (gain, mute) wait for the take as well? Proposed: yes.
3. Should remote control (OSC, DMX) act on program while held? Proposed: yes; it is
   an overlay on the show thread already.
