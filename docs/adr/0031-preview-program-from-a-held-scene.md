# ADR-0031: Preview / Program: the program is a held copy of the show

- **Status:** Accepted. Step 1 (Hold and Cut) is built, see the amendment at the end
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

## Decided (Dylan, 2026-12-24)

1. This is for changing a running show ("fix it live"), not for mixing between two
   looks. That would be better served by two clip decks and needs no hold.
2. Audio edits (gain, mute) wait for the take like everything else.
3. Remote control (OSC, DMX) acts on the program while held.

## Amendment made while building step 1 (2026-12-24)

Where this differs from the text above, this holds.

- **What is held is a second registry, not a snapshot** (`HeldProgram`). Hold copies
  everything that plays into a registry of its own, *under the same entity ids*, and
  the systems that play the show run on it: `SectionScheduler`, `DecodeSystem`,
  `AudioSystem`, `AnimationSystem`, `GenerativeSystem`, `TextSystem` and the snapshot
  bake. The editor, the commands and undo stay on the document. "Two registries" was
  turned down above because entities would have to be matched; with equal ids there is
  nothing to match. Workers, cached frames and render targets go by id, so a clip that
  nobody touched plays through hold and take without a seek.
- A frozen snapshot would not have been enough. It has no file names, so a clip that
  was deleted before its decoder opened could not play; and break state, signals that
  are more than a minute away and the audio faders are not in it.
- **The show thread is unchanged.** It gets one scene, as always, with the layers of the
  held copy and the stage of the document. So the stall fallback works during a hold.
- **Lifetime (1).** Texture slots and remote control slots that are freed during a hold
  are kept until a few show frames after the take. A text layer that is edited gets a new
  texture. File locks are shared with the held copy.
- **Breaks (4), cues and the length** are copied inside `Timeline`
  (`holdForPlayback()`); playback reads those.
- **Media doesn't change** during a hold: transcodes and new versions wait, as they do
  during playback (ADR-0010).
- **Take waits, 2 s at most,** until clips that only the document has have a picture, so
  they don't come up black. Their decoders open at the take and not before, and get
  what the show leaves of the worker cap: an edit must not cost the show a decoder or
  room in the frame cache. While the Preview window is open the nearest 4 do get one.
- **Side channels** are the price of the second registry: whatever is keyed by the
  document (slot replies from the show thread, remote ids, cues) has to be followed by
  hand. `HeldProgram::forgottenComponents()` reports a component that is neither copied
  nor known to be left out.

- **The preview picture (3)** is a second `RenderFrame`, baked from the document and
  drawn by the show thread after the outputs, into targets of its own: 960 pixels on the
  long side at most, every other frame, only while the window is open. A show frame that
  is late or had much to do stops it for half a second. It uploads frames only for clips
  the held show doesn't have; the other textures are the show's. The scene goes through
  a shared pointer instead of the bus, which the show thread unpacks several times over.
  It gets the render targets the show leaves, less 12, and the window says when that is
  not enough. A layer that is being resized keeps its old size there until the new one has
  stood still for 30 show frames. Two costs it can't avoid: effects run at the size of their source, so the
  GPU does them again at half rate, and an effect used for the first time builds its
  pipeline while the held show plays, not at the take.
  The Stage window still shows the program.
- **Doubles.** A trimmed, moved or replaced clip needs two pictures at once, and its
  decoder and texture belong to the outputs. In the preview a hidden copy plays for it
  (`PreviewDoubles`): on no track, silent, never saved, gone with the hold. At most 4,
  which count among the 4 decoders of the preview, after the show's own. For another file
  a new one is made: a texture that changes its size makes the show thread wait for the
  GPU, and never gets there at half rate. Slots that the held show doesn't use are free
  again at once. They share the frame cache with the show, which has no part of its own in
  it: 8 frames each, about 0.3 GB at 4K RGBA. With a cache that is too small for the show
  anyway, that can cost it frames.

- **A take is clean.** A clip that was changed gets a double at the take as well, preview
  or not (at most 8), with its sound. When all have picture and sound, clip and double
  *exchange* decoder, cached frames and texture; the double leaves with the old ones. So
  after the take nothing seeks, opens a file or changes the size of a texture. The show
  thread may draw the old scene once more after the exchange, so until it gets the new one it
  uploads nothing for that clip. Sound of what a take waits for runs along muted, in time.
  The price: a take of a changed clip waits for its decoder and its sound (0.1 to 0.3 s,
  measured with four clips of 1080p), where it used to come at once with the old picture. Clips beyond the 8 and those that take longer than 2 s do as before.
- **Drop** ends a hold without its changes. The dispatcher remembers what is done and undone
  during a hold and takes it back as one step; older steps that were undone meanwhile are done
  again. The outputs must not notice, so what is live during a hold (stage, outputs, master
  audio, input mappings) stays. Undoing a drop holds the program first: otherwise Ctrl+Z would
  put everything that was dropped on the outputs. A few script commands that can't be undone
  (`SetTextLayerProperties`, `AddKeyframe`, `ClearKeyframes`, the signal ones) and the colour
  space of a media bin entry are not taken back.

- A clip in a precomp has a double as well, on the clock of the same instance.
- A layer that gets another custom routing during a hold gets a new asset. Otherwise the one
  it has is changed in place, and assets are live. Undo and Drop take the new one away again.

Not there yet:

- Restore Original is refused for a file the held show plays. An import that should
  replace such a file is linked from where it lies instead.
- Content routings are not held, like the rest of the stage.
