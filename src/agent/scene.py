#!/usr/bin/env python3
"""Control the live TuxDroid mixer, via the user's session bus.

./scene.py list
./scene.py get Default
./scene.py create "Live set" --mix '{"inputs":{"roland":{"gain_db":-4}}}' --recall
./scene.py update "Live set" --mix '{"inputs":{"phone":{"muted":true}}}'
./scene.py duplicate "Live set" "Sound check"
./scene.py recall Default
./scene.py sync --audio 80
./scene.py sync --nudge -5 --save
./scene.py sync --video 30 --scene "Live set"
./scene.py sync --input roland --audio 15 --scene "Live set"
./scene.py rename "Sound check" "Rehearsal"
./scene.py delete Rehearsal

Create copies the current mix unless --empty is used. Input patches merge by
source key (phone, laptop, roland). null removes an input. Control is opt-in.
"""

import argparse
import json
import sys
from copy import deepcopy

from gi.repository import Gio, GLib

BUS = "io.github.wellivea1.TuxDroidCapture.Mixer"
OBJECT = "/io/github/wellivea1/TuxDroidCapture/Mixer"
SOURCES = ("phone", "roland", "laptop")
STRIP = {"gain_db": 0, "muted": False, "delay_ms": 0}
MAX_SYNC_MS = 2000
EMPTY = {"inputs": {}, "master_db": 0, "limiter": True, "ducking": False, "av_sync_ms": 0}
DEFAULT = dict(EMPTY, inputs={"phone": STRIP})


def check(condition, message):
    if not condition:
        raise ValueError(message)


def gain(value):
    check(type(value) in (int, float) and -36 <= value <= 12, "Gain must be −36 to +12 dB.")


def patch(base, changes):
    mix = deepcopy(base)
    check(isinstance(changes, dict) and changes.keys() <= EMPTY.keys(), "Unknown mix setting.")
    for k, v in changes.items():
        if k == "inputs":
            check(isinstance(v, dict) and v.keys() <= set(SOURCES), "Unknown input.")
            for source, fields in v.items():
                if fields is None:
                    mix[k].pop(source, None)
                    continue
                check(
                    isinstance(fields, dict) and fields.keys() <= STRIP.keys(),
                    "Unknown input setting.",
                )
                strip = dict(mix[k].get(source, STRIP), **fields)
                gain(strip["gain_db"])
                check(type(strip["muted"]) is bool, "Mute must be true or false.")
                ms = strip["delay_ms"]
                check(type(ms) is int and 0 <= ms <= 500, "Delay must be 0–500 ms.")
                mix[k][source] = strip
        else:
            if k == "master_db":
                gain(v)
            elif k == "av_sync_ms":
                check(
                    type(v) is int and abs(v) <= MAX_SYNC_MS,
                    f"Audio or video delay must be 0–{MAX_SYNC_MS} ms.",
                )
            else:
                check(type(v) is bool, "Switches must be true or false.")
            mix[k] = v
    return mix


def timing(mix):
    """Configured delays only, independent of any device or transport latency."""
    offset = mix["av_sync_ms"]
    audio, video = max(offset, 0), max(-offset, 0)
    return {
        "av_sync_ms": offset,
        "audio_delay_ms": audio,
        "video_delay_ms": video,
        "inputs": {
            key: {
                "delay_ms": strip["delay_ms"],
                "total_audio_delay_ms": audio + strip["delay_ms"],
                "relative_to_video_ms": offset + strip["delay_ms"],
            }
            for key, strip in mix["inputs"].items()
        },
    }


class Scenes:
    def __init__(self, path=None):
        self.path = path
        self.saved = {"Default": deepcopy(DEFAULT)}
        if path and path.exists():
            raw = json.loads(path.read_text())
            check(raw and isinstance(raw, dict), "Invalid scene file.")
            self.saved = {k: patch(EMPTY, v) for k, v in raw.items()}
        self.live = deepcopy(self.saved)
        self.active = next(iter(self.saved))
        # The last scene in use. Separate, so scenes.json stays a plain name-to-mix map.
        self.recent = path.with_name("mixer.json") if path else None
        try:
            active = json.loads(self.recent.read_text())["active"] if self.recent else None
            if active in self.saved:
                self.active = active
        except (OSError, ValueError, KeyError, TypeError):
            pass

    def unsaved(self):
        return [name for name in self.saved if self.dirty(name)]

    def activate(self, name):
        if name == self.active:
            return
        self.active = name
        if self.recent:
            try:
                self.recent.parent.mkdir(parents=True, exist_ok=True)
                self.recent.write_text(json.dumps({"active": name}, ensure_ascii=False) + "\n")
            except OSError:
                pass  # Recalling a scene must not depend on remembering it.

    def dirty(self, name):
        return self.saved[name] != self.live[name]

    def persist(self, saved):
        if self.path and saved != self.saved:
            self.path.parent.mkdir(parents=True, exist_ok=True)
            tmp = self.path.with_suffix(".tmp")
            tmp.write_text(json.dumps(saved, ensure_ascii=False, indent=2) + "\n")
            tmp.replace(self.path)
        self.saved = saved

    def sync(
        self, name="", source=None, audio=None, video=None, nudge=None, reset=False, save=False
    ):
        """Set or trim just the selected delay, without saving other edits."""
        name = name or self.active
        check(name in self.live, "Scene not found.")
        live = self.live[name]
        check(type(save) is bool and type(reset) is bool, "Invalid switch.")
        fields = [v for v in (audio, video, nudge) if v is not None]
        check(len(fields) + reset <= 1, "Choose one sync adjustment.")
        check(all(type(v) is int for v in fields), "Use whole milliseconds.")
        check(all(v is None or v >= 0 for v in (audio, video)), "Delay cannot be negative.")
        if source is not None:
            check(source in live["inputs"], "Input is not in this scene.")
            check(video is None, "Video delay applies to the whole scene.")
            value = live["inputs"][source]["delay_ms"]
        else:
            value = live["av_sync_ms"]
        if reset:
            value = 0
        if nudge is not None:
            value += nudge
        if audio is not None:
            value = audio
        if video is not None:
            value = -video
        if fields or reset or save:
            delta = (
                {"av_sync_ms": value}
                if source is None
                else {"inputs": {source: {"delay_ms": value}}}
            )
            adjusted = patch(live, delta)
            if save:
                check(
                    source is None or source in self.saved[name]["inputs"],
                    "Save the new input in the scene first.",
                )
                self.persist({**self.saved, name: patch(self.saved[name], delta)})
            self.live[name] = adjusted
        return dict(
            name=name,
            active=self.active == name,
            modified=self.dirty(name),
            **timing(self.live[name]),
        )

    def request(self, op, name="", target="", mix=None, recall=False, empty=False, **args):
        if op == "sync":
            return self.sync(name, **args)
        check(not args, "Unexpected arguments.")
        if op == "list":
            return {
                "active": self.active,
                "scenes": [
                    {
                        "name": n,
                        "modified": self.dirty(n),
                        "shortcut": f"Alt+{i}" if i <= 9 else None,
                    }
                    for i, n in enumerate(self.saved, 1)
                ],
            }
        if name == "" and op in ("save", "get", "revert"):
            name = self.active
        if op != "create":
            check(name in self.saved, "Scene not found.")
        if op == "get":
            return {
                "name": name,
                "active": self.active == name,
                "modified": self.dirty(name),
                "mix": self.live[name],
                "saved": self.saved[name],
            }
        if op in ("create", "rename", "duplicate"):
            new = name if op == "create" else target
            check(
                isinstance(new, str)
                and new.strip() == new
                and new.isprintable()
                and 1 <= len(new) <= 48,
                "Enter a scene name (1–48 characters).",
            )
            check(new.casefold() not in {n.casefold() for n in self.saved}, "Name already in use.")
        check(mix is None or op in ("update", "create", "duplicate"), "Unexpected mix.")
        check(not recall or op in ("update", "create", "duplicate"), "Unexpected recall.")
        check(not empty or op == "create", "Unexpected empty scene.")
        saved, live, active = self.saved.copy(), self.live.copy(), self.active
        if op in ("create", "duplicate", "update"):
            if op == "update":
                check(not self.dirty(name), "Scene has edits. Save, duplicate or revert first.")
            base = (EMPTY if empty else live[active]) if op == "create" else live[name]
            if op == "duplicate":
                name = target
            saved[name] = patch(base, {} if mix is None else mix)
            live[name] = deepcopy(saved[name])
            if recall:
                active = name
        elif op == "recall":
            active = name
        elif op == "save":
            saved[name] = deepcopy(live[name])
        elif op == "revert":
            live[name] = deepcopy(saved[name])
        elif op == "rename":
            saved = {target if k == name else k: v for k, v in saved.items()}
            live = {target if k == name else k: v for k, v in live.items()}
            if active == name:
                active = target
        elif op == "delete":
            check(len(saved) > 1, "Keep at least one scene.")
            check(name != active, "Switch scenes before deleting the active scene.")
            del saved[name], live[name]
        else:
            raise ValueError("Unknown command.")
        self.persist(saved)
        self.live = live
        self.activate(active)
        return {"ok": True, "active": active, "modified": self.dirty(active)}


def client():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    sub = parser.add_subparsers(dest="op", required=True)
    sync = sub.add_parser("sync", help="Inspect or adjust the scene's A/V timing.")
    sync.add_argument("--scene", dest="name", default="", help="Defaults to the current scene.")
    sync.add_argument(
        "--input", dest="source", choices=SOURCES, help="Only adjust this input (0–500 ms)."
    )
    mode = sync.add_mutually_exclusive_group()
    mode.add_argument("--audio", type=int, metavar="MS", help="Delay audio (0–2000 ms).")
    mode.add_argument("--video", type=int, metavar="MS", help="Delay video (0–2000 ms).")
    mode.add_argument(
        "--nudge", type=int, metavar="MS", help="Positive shifts audio later, negative earlier."
    )
    mode.add_argument("--reset", action="store_true", help="Clear the selected delay.")
    sync.add_argument(
        "--save", action="store_true", help="Persist only the selected timing adjustment."
    )
    for op in (
        "panic",
        "status",
        "list",
        "get",
        "recall",
        "create",
        "duplicate",
        "update",
        "save",
        "revert",
        "rename",
        "delete",
    ):
        p = sub.add_parser(op)
        if op not in ("list", "status", "panic"):
            p.add_argument(
                "name", nargs="?" if op in ("save", "get", "revert") else None, default=""
            )
        if op in ("duplicate", "rename"):
            p.add_argument("target")
        if op in ("create", "duplicate", "update"):
            p.add_argument("--mix", type=json.loads, required=op == "update")
            p.add_argument("--recall", action="store_true")
        if op == "create":
            p.add_argument("--empty", action="store_true")
    req = vars(parser.parse_args())
    try:
        bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
        result = bus.call_sync(
            BUS,
            OBJECT,
            BUS,
            "Scene",
            GLib.Variant("(s)", (json.dumps(req),)),
            None,
            Gio.DBusCallFlags.NO_AUTO_START,
            2000,
            None,
        )
        print(result.unpack()[0])
    except GLib.Error as exc:
        sys.exit(exc.message)


if __name__ == "__main__":
    client()
