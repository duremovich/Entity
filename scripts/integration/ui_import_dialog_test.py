#!/usr/bin/env python3
"""Several files dropped at once: "Don't ask again" also covers the ones waiting.

They go to the subfolder that was chosen, also when one of them has to ask
another question first.

And what deleting a model leaves for the next import of its file, and for undo.
"""

import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WORK = ROOT / "build" / "test-tmp" / "ui_import_dialog"
MOVIE = ROOT / "tests" / "fixtures" / "audio" / "tone_1khz.mov"
TRIANGLE = "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n"


def run(editor: Path, name: str, files: list, commands: list, expected: list) -> None:
    work = WORK / name
    for d in ("content", "objects"):  # as the launcher does for a new project
        (work / "show" / d).mkdir(parents=True)
    script = work / "script.json"
    script.write_text(json.dumps({"version": 1, "description": name, "commands": [
        {"type": "SaveProject", "filepath": (work / "show" / "show.entity").as_posix()},
        {"type": "WaitSeconds", "count": 0.5},
        {"type": "ImportFiles", "files": [f.as_posix() for f in files]},
        {"type": "WaitSeconds", "count": 0.3},
        *commands, {"type": "WaitSeconds", "count": 0.5}, {"type": "Exit"}]}), encoding="utf-8")
    env = dict(os.environ, ENTITY_FORCE_WARP="1", APPDATA=str(work / "appdata"))
    proc = subprocess.run([str(editor), "--headless", "--script", str(script)], cwd=ROOT, env=env,
                          capture_output=True, text=True, encoding="utf-8", errors="replace",
                          timeout=50)
    found = sorted(p.relative_to(work / "show").as_posix() for d in ("content", "objects")
                   for p in (work / "show" / d).rglob("*") if p.is_file())
    if proc.returncode != 0 or found != expected:
        print("\n".join((proc.stdout + proc.stderr).splitlines()[-60:]))
        sys.exit(f"FAIL: {name}: exit code {proc.returncode}, files {found}, expected {expected}")
    print(f"ok: {name}")


def main() -> None:
    editor = Path(sys.argv[1]).resolve()
    shutil.rmtree(WORK, ignore_errors=True)
    source = WORK / "source"
    source.mkdir(parents=True)
    movies = [source / f"{n}.mov" for n in "abc"]
    models = [source / f"{n}.obj" for n in "de"]
    for m in movies:
        shutil.copy(MOVIE, m)
    for m in models:
        m.write_text(TRIANGLE, encoding="utf-8")

    media = "//Import Media/"
    run(editor, "media", movies, [
        {"type": "UiInputValue", "ref": media + "##subfolder", "value": "shots"},
        {"type": "UiCheck", "ref": media + "Don't ask Storage again##store"},
        {"type": "UiClick", "ref": media + "Use source as-is (slow path)##tx"},
        {"type": "UiClick", "ref": media + "Import"},
        # b still has to ask about the transcode; c is covered by its answer.
        {"type": "WaitSeconds", "count": 0.3},
        {"type": "UiClick", "ref": media + "Use source as-is (slow path)##tx"},
        {"type": "UiCheck", "ref": media + "Don't ask Transcode again##tx"},
        {"type": "UiClick", "ref": media + "Import"},
    ], ["content/shots/a.mov", "content/shots/b.mov", "content/shots/c.mov"])

    model = "//Import Object/"
    run(editor, "models", models, [
        {"type": "UiInputValue", "ref": model + "##obj_subfolder", "value": "parts"},
        {"type": "UiCheck", "ref": model + "Don't ask Storage again##obj_store"},
        {"type": "UiClick", "ref": model + "Import"},
    ], ["objects/parts/d.obj", "objects/parts/e.obj"])

    project = (WORK / "again" / "show" / "show.entity")
    save = {"type": "SaveProject", "filepath": project.as_posix()}
    d = models[0].as_posix()
    run(editor, "again", models, [
        {"type": "UiClick", "ref": model + "Link to original location##obj_store"},
        {"type": "UiCheck", "ref": model + "Don't ask Storage again##obj_store"},
        {"type": "UiClick", "ref": model + "Import"},
        {"type": "WaitSeconds", "count": 0.3},
        save,
        {"type": "DeleteModel", "modelName": "d"},
        {"type": "AssertUnsavedChanges", "expected": True},
        {"type": "Undo"},
        {"type": "AssertUnsavedChanges", "expected": False},
        # Its file is back as a new model: undo skips the delete.
        {"type": "CreateSolidLayer", "trackIndex": 0, "startFrame": 0, "duration": 90},
        {"type": "DeleteModel", "modelName": "d"},
        {"type": "ImportFiles", "files": [d]},
        {"type": "WaitSeconds", "count": 0.3},
        {"type": "Undo"},
        {"type": "AssertTrackLayerCount", "trackIndex": 0, "count": 0},
        save,
    ], [])
    names = sorted(m["name"] for m in json.loads(project.read_text(encoding="utf-8"))["models"])
    if [n for n in names if n in "de"] != ["d", "e"]:
        sys.exit(f"FAIL: again: models in the project: {names}")
    print("ok: each file has one model")


if __name__ == "__main__":
    main()
