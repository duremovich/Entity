#!/usr/bin/env python3
"""Hold and Take (ADR-0031): the outputs play on while the show is changed.

What a screen shows is compared by hash. While the show plays, two pictures of a
moving clip differ and two of a still are the same.
"""

import json
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PART = sys.argv[2]
WORK = ROOT / "build" / "test-tmp" / f"program_hold_{PART}"
MOVING = "tests/fixtures/audio/tone_1khz.mov"
STILL = "test_media/blend_bg/frame_000.png"
OTHER_STILL = "test_media/blend_fg/frame_000.png"
QUADRANTS = "test_media/quadrants/frame_000.png"


def wait(seconds: float) -> dict:
    return {"type": "WaitSeconds", "count": seconds}


def picture(name: str, screen: str = "S") -> dict:
    return {"type": "CaptureHash", "hashFilepath": (WORK / f"{name}.hash").as_posix(),
            "screen": screen}


def preview(name: str) -> dict:
    return picture(name, "<preview>S")


def on(kind: str, track: int = 0, **more) -> dict:
    return {"type": kind, "trackIndex": track, "clipIndex": 0, **more}


def delete(track: int = 0) -> list:
    return [on("SelectClip", track), {"type": "DeleteClip"}]


HOLD = {"type": "HoldProgram"}
TAKE = [{"type": "TakeProgram"}, wait(0.7), {"type": "AssertProgramHeld", "held": False}]
PLAY = [{"type": "SeekToFrame", "frame": 0}, wait(0.5), {"type": "Play"}, wait(0.7)]
SOUND = [{"type": "ClearAudioCapture"}, wait(0.3), {"type": "AssertAudioCaptureRms", "minRms": 0.005}]


def run(commands: list) -> str:
    WORK.mkdir(parents=True, exist_ok=True)
    for old in WORK.glob("*.hash"):
        old.unlink()
    script = WORK / "script.json"
    script.write_text(json.dumps({"version": 1, "description": PART, "commands": [
        {"type": "AddScreen", "name": "S", "width": 64, "height": 64},
        *commands, wait(0.3), {"type": "Exit"}]}), encoding="utf-8")
    env = dict(os.environ, ENTITY_FORCE_WARP="1", APPDATA=str(WORK / "appdata"),
               ENTITY_DECODE_VERBOSE="1")
    proc = subprocess.run([sys.argv[1], "--headless", "--script", str(script)], cwd=ROOT, env=env,
                          capture_output=True, text=True, encoding="utf-8", errors="replace",
                          timeout=90)
    if proc.returncode != 0:
        print("\n".join((proc.stdout + proc.stderr).splitlines()[-80:]))
        sys.exit(f"FAIL: the editor returned {proc.returncode}")
    return proc.stdout + proc.stderr


def check(condition: bool, what: str) -> None:
    if not condition:
        sys.exit(f"FAIL: {what}")
    print(f"ok: {what}")


def shown(name: str) -> str:
    return (WORK / f"{name}.hash").read_text(encoding="utf-8").strip()


def looping(path: str, track: int = 0) -> list:
    return [{"type": "ImportVideo", "filepath": path, "trackIndex": track, "position": 0},
            wait(0.5), on("SetClipPlaybackMode", track, mode="Loop"),
            on("SetClipDuration", track, duration=1200)]


def part_delete() -> None:
    log = run([*looping(MOVING), *PLAY, HOLD, *delete(),
         {"type": "ImportVideo", "filepath": STILL, "trackIndex": 0, "position": 0},
         on("SetClipDuration", duration=1200), wait(0.5),
         picture("held_1"), wait(0.3), picture("held_2"), *SOUND,
         {"type": "StallEditor", "ms": 500}, picture("held_3"),
         *TAKE, picture("taken_1"), wait(0.3), picture("taken_2"),
         {"type": "ClearAudioCapture"}, wait(0.3),
         {"type": "AssertAudioCaptureRms", "minRms": -1, "maxRms": 0.0005},
         wait(2), {"type": "AssertVideoTextureSlotsAllocated", "count": 1}])
    check(shown("held_1") != shown("held_2"), "the deleted clip plays on while held")
    held = log[log.index("[Program] held"):log.index("[Command] Executing: Take")]
    taking = log[log.index("[Command] Executing: Take"):log.index("[Program] taken")]
    check("createWorker" not in held and "createWorker" in taking,
          "the new clip opens its file when it is taken, not before")
    check(shown("held_3") not in (shown("held_2"), shown("taken_1")), "also while the editor hangs")
    check(shown("taken_1") == shown("taken_2") != shown("held_2"), "the take shows the new clip")


def part_breaks() -> None:
    """The held show stops at its own break, whatever is done to it, and goes on from there."""
    log = run([*looping(MOVING), {"type": "AddSectionBreak", "breakFrame": 60, "name": "B"},
               *PLAY, HOLD, {"type": "RemoveSectionBreak", "breakFrame": 60}, *delete(),
               {"type": "WaitUntilPlaybackState", "state": "Paused", "timeoutSeconds": 10},
               {"type": "AssertPlayheadAtFrame", "frame": 60, "tolerance": 0}, wait(0.3),
               picture("parked_1"), wait(0.3), picture("parked_2"), *SOUND,
               {"type": "SectionGo"}, wait(0.4),
               {"type": "AssertPlaybackState", "state": "Playing"},
               picture("after_1"), wait(0.3), picture("after_2"),
               # Undo brings the clip back; the take must not make it start again.
               {"type": "Undo"}, *TAKE,
               on("AssertClipMediaFrame", mode="notNatural"),
               picture("taken_1"), wait(0.3), picture("taken_2"), *SOUND])
    check(shown("parked_1") != shown("parked_2"), "the loop goes on at the held break")
    check(shown("after_1") != shown("after_2"), "GO goes on with the held show")
    check(shown("taken_1") != shown("taken_2"), "and it plays on after the take")
    check(0 < log.rfind("TextureUploader: created slot") < log.index("[Program] taken") and
          "before all its clips had a picture" not in log, "the take waited for the clip")


def part_media() -> None:
    """Other media, text and faders of a playing layer wait too."""
    log = run([{"type": "ImportVideo", "filepath": STILL, "trackIndex": 1, "position": 0},
         on("SetClipDuration", 1, duration=1200), wait(0.5), *PLAY, picture("before"),
         HOLD, on("SetClipOpacity", 1, opacity=0.5), wait(0.3), picture("faded"),
         on("SetClipMedia", 1, filepath=OTHER_STILL), wait(0.5), picture("swapped"),
         on("SetClipOpacity", 1, opacity=1.0), *TAKE, picture("taken"),
         {"type": "CreateTextLayer", "trackIndex": 0, "startFrame": 0, "duration": 1200},
         wait(0.5), picture("text"), HOLD, on("SetTextLayerProperties", 0, text="NEW"), wait(0.5),
         picture("text_held"), *TAKE, picture("text_taken"),
         wait(2), {"type": "AssertVideoTextureSlotsAllocated", "count": 2},
         # Another project ends the hold.
         {"type": "SaveProject", "filepath": (WORK / "show.entity").as_posix()}, HOLD,
         {"type": "LoadProject", "filepath": (WORK / "show.entity").as_posix()}, wait(0.5),
         {"type": "AssertProgramHeld", "held": False}, picture("loaded"), HOLD, *TAKE,
         wait(2), {"type": "AssertVideoTextureSlotsAllocated", "count": 2}])
    check(shown("faded") == shown("before"), "a fader waits")
    check("component not covered" not in log, "nothing is left out of the copy")
    check(shown("swapped") == shown("before"), "other media waits")
    check(shown("taken") != shown("before"), "the take shows it")
    first_hold = log[log.index("[Program] held"):log.index("[Command] Executing: Take")]
    check("createWorker" not in first_hold, "the clip that plays keeps its decoder")
    check(shown("text_held") == shown("text"), "a text edit waits")
    check(shown("text_taken") != shown("text"), "and is shown by the take")


def part_later() -> None:
    """A clip that comes up later, deleted with its cue before anything opened it. And one
    that nobody touches: the hold and the take must not make it seek."""
    run([*looping(STILL, 1),
         {"type": "ImportVideo", "filepath": MOVING, "trackIndex": 0,
          "position": 200_000_000},
         wait(0.5), {"type": "AddCueAt", "number": 7.0, "frame": 6000, "label": "later"},
         *PLAY, HOLD, *delete(), {"type": "RemoveCue", "number": 7.0}, wait(0.5),
         {"type": "FireCue", "number": 7.0}, wait(1.0),
         picture("later_1"), wait(0.3), picture("later_2"), *SOUND,
         {"type": "Undo"}, {"type": "Undo"}, wait(0.3), *TAKE,
         {"type": "AssertPlaybackState", "state": "Playing"},
         {"type": "AssertAudioWorkerSeekCountAtMost", "trackIndex": 0, "clipIndex": 0,
          "maxCount": 2}, *SOUND, picture("taken_1"), wait(0.3), picture("taken_2")])
    check(shown("later_1") != shown("later_2"), "the held show can still open a deleted clip")
    check(shown("taken_1") != shown("taken_2"), "and it plays on through the take")


def part_preview() -> None:
    """The Preview window shows what the take will bring, and the outputs don't notice."""
    run([*looping(STILL, 1), on("SetClipOpacity", 1, opacity=0.5), wait(0.3),
         picture("before"),
         HOLD, {"type": "ShowPreview"}, wait(1.2), preview("same"),
         on("SetClipOpacity", 1, opacity=1.0), wait(1.2), preview("faded"),
         {"type": "CreateTextLayer", "trackIndex": 0, "startFrame": 0, "duration": 1200},
         wait(1.2), preview("text"), picture("held"), *TAKE, picture("taken")])
    check(shown("same") == shown("before"), "nothing changed: the preview is the program")
    check(shown("held") == shown("before"), "the outputs don't show the changes")
    check(shown("faded") != shown("before"), "the preview does")
    check(shown("faded") != shown("text") == shown("taken"), "and it is what the take brings")
    # A new clip has a file to open, and the show goes on beneath it.
    run([*looping(MOVING), *PLAY, HOLD, *delete(),
         {"type": "ImportVideo", "filepath": STILL, "trackIndex": 0, "position": 0},
         on("SetClipDuration", duration=1200), {"type": "ShowPreview"}, wait(1.5),
         preview("clip"), picture("moves_1"), wait(0.3), picture("moves_2"), *SOUND,
         *TAKE, picture("clip_taken")])
    check(shown("clip") == shown("clip_taken"), "also for a new clip")
    check(shown("moves_1") != shown("moves_2") and shown("clip") != shown("moves_1"),
          "while the held one plays on")
    # More screens than there are targets for twice: those that have one go on.
    run([*({"type": "AddScreen", "name": f"X{i}", "width": 16, "height": 16} for i in range(30)),
         *looping(STILL, 1), wait(0.3), HOLD, {"type": "ShowPreview"}, wait(3.0), preview("many"),
         on("SetClipOpacity", 1, opacity=0.5), wait(1.2), preview("many_faded"),
         *TAKE, picture("many_taken")])
    check(shown("many") != shown("many_faded") == shown("many_taken"),
          "the preview goes on when the targets run short")


def part_resize() -> None:
    """Dragging the size of a layer with an effect: not a target for each size on the way."""
    # The preview takes the new size after 30 show frames. How long that is
    # depends on the machine: 1 s when it is idle, 10 s with a dozen of these at once.
    looks = [2, 5, 10, 15, 25]
    # Ten layers that were shown once: their targets are out of use, but still there.
    idle = [step for i in range(10) for step in (
        {"type": "CreateTextLayer", "trackIndex": 1, "startFrame": 2000 + 100 * i, "duration": 100},
        on("SetGenerativeRenderSize", 1, clipIndex=i, width=100 + 16 * i, height=100),
        {"type": "SeekToFrame", "frame": 2050 + 100 * i}, wait(0.3))]
    log = run([{"type": "CreateTextLayer", "trackIndex": 0, "startFrame": 0, "duration": 1200},
               on("AddEffect", kindStableId="core.brightness_contrast"), *idle,
               {"type": "SeekToFrame", "frame": 0}, wait(1.5),
               HOLD, {"type": "ShowPreview"}, wait(1.2), picture("before"),
               *(step for i in range(1, 21) for step in (
                   on("SetGenerativeRenderSize", width=320 + 16 * i, height=180), wait(0.1))),
               *(step for before, at in zip([0] + looks, looks) for step in (
                   wait(at - before), preview(f"after_{at}"))),
               *TAKE, wait(1), picture("taken")])
    drag = log[log.index("[Program] held"):log.index("[Program] taken")]
    made = drag.count("created successfully (triple-buffered)")
    check(1 <= made <= 6, f"a drag makes few render targets ({made})")
    print("right after:", [at for at in looks if shown(f"after_{at}") == shown("taken")])
    # A resize waits, and the outputs would show the old size meanwhile.
    check("Resizing compose target" not in log[log.index("[Program] taken"):],
          "the take has a target of the new size at once")
    check(shown("before") != shown("taken"), "the size shows in the picture")
    check(shown("after_25") == shown("taken"), "and ends at the right size")


def part_changed() -> None:
    """The preview of clips that play and were changed, and of new ones."""
    # A clip that plays and was changed needs two pictures at once.
    run([*looping(MOVING), {"type": "SeekToFrame", "frame": 10}, wait(1.0), picture("plain"),
               on("AddEffect", kindStableId="core.gaussian_blur"),
               on("SetEffectFloatParam", effectIndex=0, paramName="radius", value=8.0),
               wait(1.0), picture("whole"),
               HOLD, {"type": "ShowPreview"}, wait(0.5),
               on("SetClipMediaStartFrame", mediaStartFrame=25), wait(2.0),
               preview("trimmed"), picture("still_whole"),
               on("SetClipMedia", filepath=STILL), wait(2.0),
               preview("other"), picture("still_whole_2"),
               *TAKE, wait(0.5), picture("other_taken"),
               wait(2), {"type": "AssertVideoTextureSlotsAllocated", "count": 1},
               {"type": "Undo"}, wait(1.5), picture("trimmed_taken")])
    check(shown("plain") != shown("whole"), "the clip has an effect")
    check(shown("whole") == shown("still_whole") == shown("still_whole_2"),
          "the outputs keep the clip as it was")
    check(shown("trimmed") != shown("whole"), "the preview shows it trimmed")
    check(shown("trimmed") == shown("trimmed_taken"), "with the right frame")
    check(shown("other") == shown("other_taken") != shown("trimmed"), "and with another file")
    # The same for a clip that is new, and gets a file of another size.
    run([*looping(STILL, 1), HOLD, {"type": "ShowPreview"},
         {"type": "ImportVideo", "filepath": MOVING, "trackIndex": 0, "position": 0}, wait(1.5),
         preview("new"), on("SetClipMedia", filepath=OTHER_STILL), wait(1.5), preview("new_other"),
         {"type": "Undo"}, wait(1.5), preview("new_again"), {"type": "Redo"}, wait(1.5),
         {"type": "AssertVideoTextureSlotsAllocated", "count": 2},
         # Nor may the show thread have waited for a texture that changed its size.
         {"type": "AssertVideoTextureRebuilds", "count": 0}, *TAKE, picture("new_taken")])
    check(shown("new") != shown("new_other") == shown("new_taken"), "also in a new clip")
    check(shown("new_again") == shown("new"), "and back")
    # A break that the held show passed is no change.
    log = run([*looping(MOVING), {"type": "AddSectionBreak", "breakFrame": 60, "name": "B"},
               *PLAY, HOLD, {"type": "ShowPreview"},
               {"type": "WaitUntilPlaybackState", "state": "Paused", "timeoutSeconds": 10},
               wait(1.0), {"type": "SectionGo"}, wait(1.0), *TAKE])
    held = log.index("[Program] held")
    check("createWorker" in log[:held] and
          "createWorker" not in log[held:log.index("[Program] taken")],
          "a clip that only passed a break has no double")


def part_clean() -> None:
    """The take has nothing left to do for a clip that was changed: no seek, no file to open."""
    log = run([*looping(MOVING), *looping(STILL, 1), *PLAY, HOLD,
               on("SetClipMediaStartFrame", mediaStartFrame=25),
               on("SetClipMedia", 1, filepath=MOVING),
               {"type": "ImportVideo", "filepath": MOVING, "trackIndex": 2, "position": 0}, *TAKE,
               {"type": "AssertVideoTextureRebuilds", "count": 0},
               *({"type": "AssertAudioWorkerSeekCountAtMost", "trackIndex": t, "clipIndex": 0,
                  "maxCount": 1} for t in (0, 1, 2)), *SOUND,
               picture("taken_1"), wait(0.3), picture("taken_2"),
               wait(2), {"type": "AssertVideoTextureSlotsAllocated", "count": 3}])
    taken = log[log.index("[Program] taken"):log.index("Executing: Assert")]
    check("createWorker" not in taken and "Seek: jump" not in taken, "nothing opens or seeks")
    check("before all its clips had a picture" not in log, "the take waited for them")
    check(shown("taken_1") != shown("taken_2"), "and they play on")
    # The same with a preview: the picture is there before the take, the sound isn't yet.
    log = run([*looping(MOVING), *PLAY, HOLD, {"type": "ShowPreview"},
               on("SetClipMediaStartFrame", mediaStartFrame=12), wait(1.5), *TAKE,
               on("AssertAudioWorkerSeekCountAtMost", maxCount=1), *SOUND])
    ready = log[log.index("[Command] Executing: Take"):log.index("[Program] taken")]
    # MOVING has 150 frames; when it starts over, it seeks.
    taken = log[log.index("[Program] taken"):log.index("Executing: Assert program held")]
    check("[Audio] worker started" in ready and "[Audio] worker started" not in taken,
          "the sound is opened before the take, not after it")
    check("createWorker" not in taken and "Seek: jump" not in taken, "nor the picture")
    # Paused, with a preview: the frame it shows is the one the take brings.
    log = run([*looping(MOVING), {"type": "SeekToFrame", "frame": 10}, wait(1.0), picture("old"),
               HOLD, {"type": "ShowPreview"}, on("SetClipMedia", filepath=STILL), wait(1.5),
               preview("new"), *TAKE, picture("taken"),
               {"type": "AssertVideoTextureRebuilds", "count": 0},
               {"type": "Undo"}, wait(1.5), picture("undone")])
    taken = log[log.index("[Program] taken"):log.index("Executing: Assert")]
    check("createWorker" not in taken, "nothing opens after a take without playback either")
    check(shown("old") != shown("new") == shown("taken"), "the clip has the other file")
    check(shown("undone") == shown("old"), "and gets its own back by undo")


def part_precomp() -> None:
    """A clip inside a precomp, trimmed: in the preview, and cleanly at the take."""
    inside = lambda kind, **more: on(kind, precomp="P", **more)
    log = run([{"type": "CreatePrecompDefinition", "name": "P", "width": 64, "height": 64,
                "frameRate": 30, "durationFrames": 1200},
               {"type": "ImportVideo", "precomp": "P", "filepath": MOVING, "trackIndex": 0,
                "position": 0}, wait(0.5), inside("SetClipPlaybackMode", mode="Loop"),
               inside("SetClipDuration", duration=1200),
               {"type": "CreatePrecompInstance", "definition": "P", "trackIndex": 0,
                "startFrame": 0, "duration": 1200},
               {"type": "SeekToFrame", "frame": 10}, wait(1.5), picture("before"),
               HOLD, {"type": "ShowPreview"}, inside("SetClipMediaStartFrame", mediaStartFrame=25),
               wait(2.5), preview("trimmed"), picture("held"), *TAKE, picture("taken"),
               {"type": "AssertVideoTextureRebuilds", "count": 0},
               wait(2), {"type": "AssertVideoTextureSlotsAllocated", "count": 1}])
    taken = log[log.index("[Program] taken"):log.index("Executing: Assert video texture rebuilds")]
    check(shown("held") == shown("before"), "the outputs keep it as it was")
    check(shown("trimmed") == shown("taken") != shown("before"), "the preview has it trimmed")
    check("createWorker" not in taken and "Seek: jump" not in taken, "nothing opens or seeks")


def part_drop() -> None:
    """Drop: the document is as it was at the hold, the outputs never notice, undo holds again."""
    opacity = lambda value: on("SetClipOpacity", 0, opacity=value)
    run([*looping(STILL), opacity(0.9), opacity(0.7), wait(0.4), picture("before"),
         HOLD, {"type": "ShowPreview"},
         # Older steps undone, others done, the clip deleted, and something live.
         {"type": "Undo"}, {"type": "Undo"}, opacity(0.2), {"type": "SetMasterGain", "gain": 0.5},
         {"type": "CreateTextLayer", "trackIndex": 1, "startFrame": 0, "duration": 1200},
         *delete(), wait(2.5), preview("changed"), picture("held"),
         {"type": "DropProgram"}, wait(0.7), {"type": "AssertProgramHeld", "held": False},
         picture("dropped"),
         {"type": "Undo"}, wait(1.2), {"type": "AssertProgramHeld", "held": True},
         picture("held_again"), {"type": "ShowPreview"}, wait(2.5), preview("changed_again"),
         {"type": "Redo"}, wait(0.7), {"type": "AssertProgramHeld", "held": False},
         picture("dropped_again"),
         {"type": "Undo"}, wait(0.5), {"type": "DropProgram"}, wait(0.7), picture("dropped_3"),
         {"type": "Undo"}, wait(0.5), *TAKE, picture("taken"),
         # Undone step by step after that take; each is still there.
         *[{"type": "Undo"}] * 4, wait(0.5), picture("undone")])
    same = {shown(n) for n in ("before", "held", "dropped", "held_again", "dropped_again",
                               "dropped_3")}
    check(len(same) == 1, "the outputs never notice")
    check(shown("changed") == shown("changed_again") == shown("taken") != shown("before"),
          "undo brings the changes back, held")
    check(shown("undone") not in (shown("taken"), shown("before")), "with their undo steps")
    # A clip that moves, trimmed and dropped: its double must leave without a trace.
    log = run([*looping(MOVING), *PLAY, HOLD, {"type": "ShowPreview"},
               on("SetClipMediaStartFrame", mediaStartFrame=12), wait(1.5),
               {"type": "DropProgram"}, wait(0.7), {"type": "AssertProgramHeld", "held": False},
               *SOUND, picture("moves_1"), wait(0.3), picture("moves_2")])
    dropped = log[log.index("[Program] taken"):log.index("Executing: Assert program held")]
    check(not any(s in dropped for s in ("createWorker", "Seek: jump", "[Audio] worker started")),
          "the clip plays on with its own decoder")
    check(shown("moves_1") != shown("moves_2"), "and moves")
    # Routing: the layer's own is an asset, and those are live.
    half = lambda x: on("SetContentRouting", mode="Direct", targets=[
        {"screenName": "S", "uvRect": [0, 0, x, 1]}])
    run([*looping(QUADRANTS), half(0.5), wait(0.4), picture("half"), HOLD, half(0.25), wait(0.5),
         picture("half_held"), {"type": "DropProgram"}, wait(0.7), picture("half_dropped"),
         {"type": "SaveProject", "filepath": (WORK / "dropped.entity").as_posix()},
         {"type": "Undo"}, wait(0.3), *TAKE, picture("quarter_taken"),
         {"type": "Undo"}, wait(0.4), picture("half_undone"),
         half(0.25), wait(0.4), picture("quarter"),
         # Not to a custom one but to a screen: nothing to tidy up, and none may be made.
         HOLD, half(1), {"type": "DropProgram"}, wait(0.7), picture("quarter_dropped"),
         {"type": "SaveProject", "filepath": (WORK / "screen.entity").as_posix()}])
    check(shown("half") == shown("half_held") == shown("half_dropped") != shown("quarter"),
          "nor do they notice another routing")
    check(shown("quarter_taken") == shown("quarter") and shown("half_undone") == shown("half"),
          "undo and take bring it, undo takes it away")
    check(shown("quarter_dropped") == shown("quarter"), "nor a routing to a screen")
    for name in ("dropped", "screen"):
        project = json.loads((WORK / f"{name}.entity").read_text(encoding="utf-8"))
        left = [a["name"] for a in project["contentRoutingAssets"] if "Custom" in a["name"]]
        check(left == ["Custom Routing 1"], f"a dropped routing isn't left in the project ({left})")
    # The steps from before the hold, and one done live during it, can still be undone.
    run([*looping(STILL), opacity(0.7), wait(0.4), picture("p7"), opacity(0.4), wait(0.4),
         picture("p4"), HOLD, {"type": "Undo"}, opacity(0.1),
         {"type": "SetMasterGain", "gain": 0.5}, {"type": "DropProgram"}, wait(0.7),
         picture("dropped"), {"type": "Undo"}, {"type": "AssertProgramHeld", "held": True},
         {"type": "DropProgram"}, wait(0.7), HOLD, {"type": "DropProgram"}, wait(0.5),
         {"type": "AssertProgramHeld", "held": False}, picture("nothing"),
         opacity(0.5), {"type": "Undo"}, {"type": "Undo"},  # holds again
         {"type": "AssertProgramHeld", "held": True}, {"type": "Redo"}, wait(0.7),
         picture("redone")])
    check(shown("dropped") == shown("nothing") == shown("redone") == shown("p4") != shown("p7"),
          "drop after an undo brings the older step back")


globals()[f"part_{PART}"]()
