#!/usr/bin/env python3
"""Media files that change under an open project (#125, #126, #28).

Transcode, Restore Original and Find Missing Media replace a file while a clip
uses it. Each run opens the same project with an unsaved edit in it, swaps the
file, and checks that the clip plays the new file, that the edit is still there
and that the right files are on disk afterwards.
"""

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PART = sys.argv[2] if len(sys.argv) > 2 else "files"  # separate tests, run at the same time
WORK = ROOT / "build" / "test-tmp" / f"managed_media_{PART}"
SHOW = WORK / "show"
PROJECT = SHOW / "show.entity"
SOURCE = ROOT / "tests" / "fixtures" / "audio" / "tone_1khz.mov"
MEDIA = SHOW / "content" / "tone.mov"
ARCHIVE = SHOW / "content" / ".archive" / "tone.mov"
CACHE = SHOW / ".cache" / "hap"


def write_project() -> None:
    template = ROOT / "scripts" / "integration" / "undo_managed_media_fixture.entity"
    project = json.loads(template.read_text(encoding="utf-8"))
    project.pop("editorLayout", None)
    project["mediaLibrary"] = [
        {"originalPath": "content/tone.mov", "pathKind": "managed",
         "transcodedPath": "", "variant": ""},
        {"originalPath": "content/still.png", "pathKind": "managed",
         "transcodedPath": "", "variant": ""},
    ]
    clip = project["tracks"][0]["layers"][0]
    clip.update(filepath="content/tone.mov", mediaType="prores4444", width=320, height=240,
                totalMediaFrames=150, mediaOutFrame=149, duration=150,
                audio={"gain": 0.5, "mute": False, "solo": False})
    SHOW.joinpath("content").mkdir(parents=True)
    shutil.copy(SOURCE, MEDIA)
    shutil.copy(ROOT / "test_media" / "blend_bg" / "frame_000.png", SHOW / "content" / "still.png")
    PROJECT.write_text(json.dumps(project, indent=1), encoding="utf-8")


def run(editor: Path, name: str, commands: list, settings: dict | None = None) -> str:
    script = WORK / f"{name}.json"
    script.write_text(json.dumps({"version": 1, "description": name, "commands": [
        {"type": "LoadProject", "filepath": PROJECT.as_posix()},
        {"type": "WaitSeconds", "count": 0.5},
        *commands, {"type": "Exit"}]}), encoding="utf-8")
    appdata = WORK / "appdata"
    (appdata / "Entity").mkdir(parents=True, exist_ok=True)
    (appdata / "Entity" / "settings.json").write_text(json.dumps(settings or {}), encoding="utf-8")
    env = dict(os.environ, ENTITY_FORCE_WARP="1", APPDATA=str(appdata))
    proc = subprocess.run([str(editor), "--headless", "--script", str(script)], cwd=ROOT, env=env,
                          capture_output=True, text=True, encoding="utf-8", errors="replace",
                          timeout=60)
    if proc.returncode != 0:
        print("\n".join((proc.stdout + proc.stderr).splitlines()[-80:]))
        sys.exit(f"FAIL: {name}: the editor returned {proc.returncode}")
    print(f"ok: {name}")
    return proc.stdout


def check(condition: bool, what: str) -> None:
    if not condition:
        sys.exit(f"FAIL: {what}")
    print(f"ok: {what}")


def is_original(path: Path) -> bool:
    return path.exists() and path.read_bytes() == SOURCE.read_bytes()


def keep_playing(seconds: int) -> list:
    """Back to the start each second, so the timeline never reaches its end."""
    return [{"type": "SeekToFrame", "frame": 0}, {"type": "Play"},  # a seek pauses
            {"type": "WaitSeconds", "count": 1.0}] * seconds


def after_pause(log: str, what: str) -> bool:
    """`what` was logged after the second Pause; the first one belongs to PLAYS."""
    pauses = [m.start() for m in re.finditer(r"\[Command\] Executing: Pause", log)]
    return what in log and log.index(what) > pauses[1]


def saved_clip() -> dict:
    return json.loads(PROJECT.read_text(encoding="utf-8"))["tracks"][0]["layers"][0]


def saved_opacity() -> float:
    return saved_clip()["layer"]["opacity"]


EDIT = {"type": "SetClipOpacity", "trackIndex": 0, "clipIndex": 0, "opacity": 0.5}
UNSAVED = {"type": "AssertUnsavedChanges", "expected": True}
SAVED = {"type": "AssertUnsavedChanges", "expected": False}
# The picture and the sound both come from the file that is there now.
PLAYS = [
    {"type": "SeekToFrame", "frame": 40},
    {"type": "WaitUntilClipPresentedFrame", "trackIndex": 0, "clipIndex": 0, "expected": 40,
     "tolerance": 1, "timeoutSeconds": 15},
    {"type": "ClearAudioCapture"},
    {"type": "Play"},
    {"type": "WaitSeconds", "count": 1.0},
    {"type": "Pause"},
    {"type": "AssertAudioCaptureGoertzel", "targetHz": 1000.0, "referenceHz": 500.0,
     "minRatio": 3.0},
]


def main() -> None:
    sys.stdout.reconfigure(errors="replace")  # the editor prints more than cp1252 has
    parser = argparse.ArgumentParser()
    parser.add_argument("editor", type=Path)
    parser.add_argument("part", choices=["files", "versions", "import", "locks"])
    editor = parser.parse_args().editor.resolve()
    if not SOURCE.exists():
        sys.exit(f"FAIL: {SOURCE} is missing; run scripts/perf/setup-audio-fixtures.ps1")
    shutil.rmtree(WORK, ignore_errors=True)
    write_project()
    if PART == "versions":
        versions(editor)
        return
    if PART == "import":
        imports(editor)
        return
    if PART == "locks":
        locks(editor)
        return
    before = PROJECT.read_bytes()

    run(editor, "cancelled transcode", [
        *PLAYS, SAVED, {"type": "CancelTranscodeMedia", "path": "content/tone.mov"}, *PLAYS, SAVED])
    check(is_original(MEDIA), "a cancelled transcode leaves the original in place")
    check(not ARCHIVE.exists() and not any(CACHE.glob("*")), "and no files behind")

    log = run(editor, "transcode", [
        *PLAYS, EDIT, UNSAVED, {"type": "Play"},
        {"type": "TranscodeMedia", "path": "content/tone.mov", "wait": False}, *keep_playing(6),
        {"type": "Pause"}, {"type": "WaitSeconds", "count": 4.0},
        *PLAYS, UNSAVED, {"type": "Undo"}])
    check("HapTranscoder: wrote" in log and not after_pause(log, "HapTranscoder: wrote"), "the transcode was ready during playback")
    check(after_pause(log, "Transcode done"), "the transcode waited until playback stopped")
    check(b"Hap" in MEDIA.read_bytes(), "the transcode is in place")
    check(is_original(ARCHIVE), "the original is in the archive")
    check(not any(CACHE.glob("*")), "nothing is left in the cache")
    check(PROJECT.read_bytes() == before, "the project file was not touched")

    # The run above ended without saving, so the file doesn't mention the archive.
    run(editor, "restore original", [
        *PLAYS, SAVED, EDIT, {"type": "RestoreOriginalMedia", "path": "content/tone.mov"},
        *PLAYS, UNSAVED, {"type": "SaveProject"}, SAVED])
    check(is_original(MEDIA) and not ARCHIVE.exists(), "the original is back")
    check(saved_opacity() == 0.5, "the unsaved edit survived the restore")

    elsewhere = WORK / "elsewhere"
    elsewhere.mkdir()
    MEDIA.rename(elsewhere / "tone.mov")
    run(editor, "find missing media", [
        SAVED, {**EDIT, "opacity": 0.25},
        {"type": "FindMissingMedia", "path": elsewhere.as_posix()},
        *PLAYS, UNSAVED, {"type": "SaveProject"}])
    check(is_original(MEDIA), "the missing file was copied in")
    check(saved_opacity() == 0.25, "the unsaved edit survived the search")
    check(saved_clip()["audio"]["gain"] == 0.5, "the clip's audio gain is still saved")

    # Copied back by hand while the project is open (#28).
    MEDIA.rename(elsewhere / "tone2.mov")
    back = threading.Timer(4.0, lambda: (elsewhere / "tone2.mov").rename(MEDIA))
    back.start()
    run(editor, "file comes back by itself", [
        {"type": "SeekToFrame", "frame": 40},
        {"type": "WaitUntilClipPresentedFrame", "trackIndex": 0, "clipIndex": 0, "expected": 40,
         "tolerance": 1, "timeoutSeconds": 20},
        *PLAYS])
    back.join()

    # Always Transcode on load: the video is done, the still is left alone.
    project = json.loads(PROJECT.read_text(encoding="utf-8"))
    project["nonHapImportPolicy"] = 1
    PROJECT.write_text(json.dumps(project), encoding="utf-8")
    run(editor, "always transcode", [{"type": "WaitSeconds", "count": 5.0}, *PLAYS])
    check(b"Hap" in MEDIA.read_bytes() and is_original(ARCHIVE), "the video was transcoded")
    still = (ROOT / "test_media" / "blend_bg" / "frame_000.png").read_bytes()
    check((SHOW / "content" / "still.png").read_bytes() == still, "the still is untouched")
    check(not (ARCHIVE.parent / "still.png").exists(), "and was not archived")


def locks(editor: Path) -> None:
    """Files of the open project can't be overwritten; new models wait (#143)."""
    def model(size: int) -> str:
        return f"v 0 0 0\nv {size} 0 0\nv 0 1 0\nf 1 2 3\n"

    objects = SHOW / "objects"
    objects.mkdir()
    (objects / "stand_v1.obj").write_text(model(1), encoding="utf-8")
    # A long sequence, which is locked in the background.
    pictures = [WORK / "sequence" / f"f_{i:03}.png" for i in range(100)]
    pictures[0].parent.mkdir()
    for p in pictures:
        shutil.copy(ROOT / "test_media" / "blend_bg" / "frame_000.png", p)
    flag = WORK / "playing.hash"
    results = {}

    def overwrite() -> None:
        while not flag.exists():
            time.sleep(0.05)
        for path in (MEDIA, objects / "stand_v1.obj", pictures[0], pictures[-1]):
            for what, act in (("overwritten", lambda: path.write_bytes(b"other")),
                              ("deleted", path.unlink)):
                try:
                    act()
                    results[path.name, what] = True
                except PermissionError:
                    results[path.name, what] = False
            results[path.name, "readable"] = len(path.read_bytes()) > 5
        (objects / "stand_v2.obj").write_text(model(200), encoding="utf-8")

    thread = threading.Thread(target=overwrite, daemon=True)
    thread.start()
    log = run(editor, "files of the open project", [
        {"type": "ImportVideo", "filepath": pictures[0].as_posix(), "trackIndex": 1, "position": 0},
        {"type": "WaitSeconds", "count": 1.5}, *PLAYS, {"type": "Play"},
        {"type": "CaptureHash", "hashFilepath": flag.as_posix()}, *keep_playing(6),
        {"type": "Pause"}, {"type": "WaitSeconds", "count": 3.0}, *PLAYS])
    thread.join(5)
    for name in ("tone.mov", "stand_v1.obj", pictures[0].name, pictures[-1].name):
        for what in ("overwritten", "deleted"):
            check(results.get((name, what)) is False, f"{name} can't be {what}")
        check(results.get((name, "readable")) is True, f"{name} can be read")
    check(after_pause(log, "Reloaded Model"), "the new model waited until playback stopped")
    with MEDIA.open("ab"):
        pass
    print("ok: nothing is locked once the editor is closed")


def imports(editor: Path) -> None:
    """New versions imported by hand, and files found after Save As."""
    content = SHOW / "content"
    # v1 has no sound, v2 is the tone.
    subprocess.run(["ffmpeg", "-y", "-v", "error", "-i", str(SOURCE), "-an", "-c", "copy",
                    str(content / "tone_v1.mov")], check=True)
    MEDIA.unlink()
    version = WORK / "tone_v2.mov"
    shutil.copy(SOURCE, version)
    project = json.loads(PROJECT.read_text(encoding="utf-8"))
    project["mediaLibrary"][0]["originalPath"] = "content/tone_v1.mov"
    project["nonHapImportPolicy"] = 2  # never transcode
    PROJECT.write_text(json.dumps(project), encoding="utf-8")
    copies = {"importStoragePolicy": 1}
    quiet = {"type": "AssertAudioCaptureRms", "minRms": -1, "maxRms": 0.0001}
    silent = [*PLAYS[:-1], quiet]
    imported = {"type": "ImportFiles", "files": [version.as_posix()]}

    log = run(editor, "a new version is imported", [
        *silent, {"type": "WaitSeconds", "count": 2.0}, imported, *PLAYS], copies)
    check((content / "tone_v2.mov").exists(), "it was copied in")
    check("now plays" in log, "the clip plays it, not only its sound")
    (content / "tone_v2.mov").unlink()

    log = run(editor, "a new version is imported during playback", [
        *silent, {"type": "Play"}, imported, *keep_playing(2), {"type": "ClearAudioCapture"},
        {"type": "WaitSeconds", "count": 1.0}, quiet,
        {"type": "Pause"}, {"type": "WaitSeconds", "count": 2.0}, *PLAYS], copies)
    check(after_pause(log, "now plays"), "it waited until playback stopped")

    # The folder that is watched is the project's, also after it moved.
    moved = WORK / "moved"
    (moved / "content").mkdir(parents=True)
    flag = WORK / "moved.hash"

    def copy() -> None:
        while not flag.exists():
            time.sleep(0.05)
        shutil.copy(ROOT / "test_media" / "blend_bg" / "frame_000.png",
                    moved / "content" / "later.png")

    threading.Thread(target=copy, daemon=True).start()
    log = run(editor, "a file lands after Save As", [
        {"type": "SaveProject", "filepath": (moved / "show.entity").as_posix()},
        {"type": "CaptureHash", "hashFilepath": flag.as_posix()},
        {"type": "WaitSeconds", "count": 8.0}])
    check("discovered content/later.png" in log, "it is in the library")


def versions(editor: Path) -> None:
    """A clip follows the latest version of its file, unless it is pinned (#29)."""
    shutil.rmtree(SHOW)
    write_project()
    content = SHOW / "content"
    # v1 has no sound, v2 is the tone: what plays can be heard.
    subprocess.run(["ffmpeg", "-y", "-v", "error", "-i", str(SOURCE), "-an", "-c", "copy",
                    str(content / "tone_v1.mov")], check=True)
    MEDIA.rename(WORK / "tone_v2.mov")
    project = json.loads(PROJECT.read_text(encoding="utf-8"))
    project["mediaLibrary"][0]["originalPath"] = "content/tone_v1.mov"
    clip = project["tracks"][0]["layers"][0]
    clip.update(mediaStartFrame=20, mediaOutFrame=140)
    PROJECT.write_text(json.dumps(project), encoding="utf-8")
    # The clip starts 20 frames into its file.
    plays = [PLAYS[0], {**PLAYS[1], "expected": 60}, *PLAYS[2:]]
    silent = [*plays[:-1], {"type": "AssertAudioCaptureRms", "minRms": -1, "maxRms": 0.0001}]

    def pin(path: str) -> dict:
        return {"type": "SetClipsMedia", "clips": [[0, 0]], "filepath": path}

    def lands(source: Path, signal: str) -> tuple[threading.Thread, list]:
        """Copies v2 in when the script gets to the returned commands."""
        flag = WORK / f"{signal}.hash"

        def copy() -> None:
            while not flag.exists() and not stop.wait(0.05):
                pass
            if flag.exists():
                shutil.copy(source, content / "tone_v2.mov")

        thread = threading.Thread(target=copy, daemon=True)
        thread.start()
        return thread, [{"type": "CaptureHash", "hashFilepath": flag.as_posix()},
                        {"type": "WaitSeconds", "count": 9.0}]

    stop = threading.Event()
    copied, new_version = lands(WORK / "tone_v2.mov", "lands")
    run(editor, "a new version lands", [
        *silent, *new_version, *plays, SAVED,
        pin("content/tone_v1.mov"), *silent, UNSAVED, {"type": "SaveProject"},
        {"type": "Undo"}, *plays, {"type": "Redo"}, *silent])
    copied.join(5)
    check(saved_clip()["filepath"] == "content/tone_v1.mov", "the pin is saved")
    check((saved_clip()["mediaStartFrame"], saved_clip()["mediaOutFrame"]) == (20, 140),
          "another version keeps the in and out points")
    run(editor, "pinned after loading", [*silent, pin("content/tone.mov"), *plays])

    # It lands while the show plays: v1, which has no sound, goes on until Pause.
    PROJECT.write_text(json.dumps(project), encoding="utf-8")
    quiet = {"type": "AssertAudioCaptureRms", "minRms": -1, "maxRms": 0.0001}
    tone = PLAYS[-1]
    for allowed in (False, True):
        (content / "tone_v2.mov").unlink()
        copied, signal = lands(WORK / "tone_v2.mov", f"playing_{allowed}")
        log = run(editor, f"a new version lands during playback, allowed: {allowed}", [
            *silent, {"type": "Play"}, signal[0], *keep_playing(8), {"type": "ClearAudioCapture"},
            {"type": "WaitSeconds", "count": 1.0}, tone if allowed else quiet,
            {"type": "Pause"}, {"type": "WaitSeconds", "count": 2.0}, *plays],
            {"swapMediaWhilePlaying": allowed})
        copied.join(5)
        check(after_pause(log, "now plays") != allowed, "it was used at the right time")

    # Another project is opened while a version waits: it stays out of that one.
    other = WORK / "other" / "other.entity"
    (other.parent / "content").mkdir(parents=True)
    other.write_text(json.dumps({**project, "mediaLibrary": [], "tracks": []}), encoding="utf-8")
    (content / "tone_v2.mov").unlink()
    copied, signal = lands(WORK / "tone_v2.mov", "other_project")
    log = run(editor, "another project is opened while a version waits", [
        {"type": "Play"}, signal[0], *keep_playing(8),
        {"type": "LoadProject", "filepath": other.as_posix()},
        {"type": "WaitSeconds", "count": 3.0}, {"type": "SaveProject"}])
    copied.join(5)
    check("waits until playback stops" in log, "the version was waiting")
    check("tone" not in json.dumps(json.loads(other.read_text(encoding="utf-8"))["mediaLibrary"]),
          "and is not in the other project")

    # Back to "latest" when that has become a shorter file.
    unpinned = json.dumps(project)
    PROJECT.write_text(unpinned, encoding="utf-8")
    (content / "tone_v2.mov").unlink()
    subprocess.run(["ffmpeg", "-y", "-v", "error", "-i", str(SOURCE), "-t", "2", "-c", "copy",
                    str(WORK / "short_v2.mov")], check=True)
    copied, new_version = lands(WORK / "short_v2.mov", "short")
    # Inside the two seconds: after them there is nothing to hear.
    early = [{**PLAYS[0], "frame": 5}, {**PLAYS[1], "expected": 25}, *PLAYS[2:]]
    run(editor, "undo of a pin after a shorter version came", [
        pin("content/tone_v1.mov"), *new_version, {"type": "Undo"}, *early,
        {"type": "SaveProject"}])
    copied.join(5)
    check(saved_clip()["mediaOutFrame"] < 70, "the out point is in the new file")

    # The clip's own file is gone, and a new version comes.
    PROJECT.write_text(unpinned, encoding="utf-8")
    (content / "tone_v1.mov").unlink()
    (content / "tone_v2.mov").unlink()
    copied, new_version = lands(WORK / "tone_v2.mov", "missing")
    run(editor, "a new version of a missing file", [*new_version, *plays])
    copied.join(5)
    stop.set()


if __name__ == "__main__":
    main()
