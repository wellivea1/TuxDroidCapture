"""Known-offset fixtures use only synthetic audio samples and video pixels."""

import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "src/agent"))
from scene import Scenes
from signals import alignment, process

for offset in (-140, -65, 0, 85, 165):
    pcm = bytearray(3500 * 192)
    frames = []
    for ms in (500, 1210, 2050, 2890):
        start = (ms + offset) * 192
        pcm[start : start + 1920] = bytes([0, 64]) * 960
    for ms in range(0, 3501, 10):
        color = 225 if ms in (500, 1210, 2050, 2890) else 25
        frames.append((ms * 1000000, 48, 24, bytes([color]) * 48 * 24 * 3))
    output, _ = process([(0, 0, 0, pcm)], frames, "av", 3500, set(), False)
    assert output["sync"]["error_ms"] == offset, output
    assert output["sync"]["suggested_nudge_ms"] == -offset
    del frames[100]
    output, _ = process([(0, 0, 0, pcm)], frames, "av", 3500, set(), False)
    assert output["sync"]["state"] == "inconclusive"
assert alignment([], [], 30, set())["state"] == "inconclusive"
assert alignment([0, 400, 1000], [0, 600, 1000], 30, set())["state"] == "inconclusive"

with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / "scenes.json"
    library = Scenes(path)
    assert list(library.saved) == ["Default"] and list(library.live["Default"]["inputs"]) == [
        "phone"
    ]
    library.request("create", "Live", mix={"inputs": {"roland": {"delay_ms": 23}}}, recall=True)
    library.live["Live"]["master_db"] = -4
    library.sync(video=50, save=True)
    assert library.sync()["inputs"]["roland"]["relative_to_video_ms"] == -27
    assert Scenes(path).saved["Live"]["master_db"] == 0
    # The scene in use comes back, and a damaged note about it is harmless.
    assert library.unsaved() == ["Live"] and Scenes(path).active == "Live"
    path.with_name("mixer.json").write_text('{"active":"Gone"}')
    assert Scenes(path).active == "Default"
    path.with_name("mixer.json").write_text("[")
    assert Scenes(path).active == "Default"
    assert library.dirty("Live")
    for bad in (2001, True, -4):
        try:
            library.sync(video=bad)
        except ValueError:
            pass
        else:
            raise AssertionError(bad)
