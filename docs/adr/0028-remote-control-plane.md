# 0028 — Live remote control of layers: a value store beside the timeline

- **Status:** Accepted
- **Date:** 2026-07 (feature); written down 2026-12-23 from the code
- **Implemented by:** `RemoteControlStore`, `RemotePatch`, project schema v27,
  plugin API v2. Issue #96.

## Context

An operator wants a fader on a lighting desk or a tablet to take over a layer's
opacity, position or text during the show. The ways in that already existed don't
fit:

- **Commands** (ADR-0013) run on the editor thread, a few per tick. A fader sends
  hundreds of values a second, and the picture must follow while the editor
  stalls. Nor should a fader move land on the undo stack or in the project file.
- **Keyframes** are the authored show. Writing live values into them would
  destroy what was programmed.

## Decision

### 1. Patching is authored, values are live

`RemotePatch` on a clip or generative layer says "this layer can be controlled"
and holds the address, `patchId` (`[a-z0-9_]`, unique in the project), and whether
control is on when the project opens (`armedByDefault`). It is edited with undoable
commands (`PatchLayerRemote`, `UnpatchLayerRemote`, `RenameRemotePatch`,
`SetRemotePatchArmed`) and saved.

The values live in `RemoteControlStore`: 64 slots, each with the six numeric
parameters, a mask of which ones have been sent, an engaged flag and a text. They
are never saved and never undone.

### 2. The show thread reads without a lock

| Who | What | How |
|---|---|---|
| Editor thread | allocate, free, rename slots; reset | id map, under a mutex |
| Any thread (plugins) | set a value by `patchId` | same mutex for lookup *and* store, so a value can't land in a slot that has just been freed or reused |
| Show thread | `sample(slot)` every render frame | atomic loads by index: no lock, no string, no allocation |

The show thread gets the slot number in the scene snapshot (`remoteSlot` on
`ClipCatalogEntry`, `GenerativeLayerSnapshot` and `ContentLayerSnapshot`; -1 means
not patched) and the values straight from the store. Values therefore don't wait
for the editor. The fields of one sample may come from two different messages; for
faders nobody can tell.

### 3. An engaged remote value beats keyframes, per parameter

`evaluateBakedTransform` evaluates the keyframes first and then puts every
parameter that has been sent on top. Parameters that were never sent stay with the
timeline, so a desk that only drives opacity leaves an animated position alone.

Values that arrive while disengaged are kept, not applied. Engaging then picks up
where the faders are, without a re-send.

What a layer looks like must be decided from the evaluated values, never from the
stored ones. The compositor skipped generative layers whose *stored* opacity was 0,
so one that was parked at 0 and faded up from a desk never showed
(`remote_fades_in.json`).

### 4. Text takes the editor's path

Text needs rasterizing, which is editor work. `TextSystem` picks up a new text by
its generation counter and writes it into `TextLayerState`. Two consequences: text
does wait for a stalled editor, and it replaces the authored text, so saving the
project saves the last text received.

### 5. Slots are bound at run time

The slot number isn't saved. `Engine::bindRemotePatchesAfterLoad` resets the store
and gives every patch a slot; a duplicate id gets a suffix, and with all 64 taken
the layer isn't patched (both are logged). Closing a project resets the store. A
layer that undo or a copy brings back is bound again when it is created, and
starts disengaged unless it is armed by default.

### 6. The plugin API

`PLUGIN_API_VERSION` went from 1 to 2 for two methods at the end of
`IPluginContext`:

- `setRemoteParam(patchId, param, value)` with `opacity`, `pos/x`, `pos/y`,
  `scale/x`, `scale/y`, `rotation`, and `remote` (anything but 0 engages);
- `setRemoteParamString(patchId, param, text)` with `text`.

Both can be called from any thread and return false for an unknown id or
parameter. Older plugins keep working, as the vtable only grew at the end.
(0 → 1 was `drainSignalEmits`, ADR-0027.)

### 7. OSC addresses are fixed

The OSC receiver handles `/entity/layer/{id}/{param}` itself, before its mapping
table. Nothing under `/entity/layer/` ever reaches the table, not even when the id
is wrong, so a mapping can't shadow a layer. What can't be delivered is logged once
a second at most.

What enters is cleaned at the door: NaN and infinity are refused, since one of them
makes every frame message fail to parse (#118), and text is repaired to valid
UTF-8, since one bad byte would make every save fail.

## Consequences

- Scripts have `SetRemoteParam` for tests without a network.
- A new live parameter needs: an entry in `RemoteParam`, its name in
  `RemoteControlStore::setByName`, its use in `evaluateBakedTransform`, and an
  address in the OSC receiver.
- A new input (DMX, MIDI) needs only the plugin API.
- Two controllers on one parameter: the last message wins. There is no priority.
- Letting go is a jump: `remote 0` goes back to the timeline at once, without a
  fade.
- Effect parameters and object animation layers can't be patched.

## Alternatives considered

- **A command per message.** Editor rate, on the undo stack, and stuck when the
  editor is.
- **Through the bus as a message.** The values would share a queue with the scene
  snapshots; the store always has the latest one and nothing to drain.
- **Remote values as another keyframe source.** Mixes what was authored with what
  is happening tonight.
