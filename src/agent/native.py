"""Native PipeWire receivers and GTK-thread mixer controls."""

import ctypes as ct
import json
import math
import os
import subprocess
import threading
import time

from gi.repository import GLib
from scene import SOURCES

P, U, I, L = ct.c_void_p, ct.c_uint, ct.c_int, ct.c_int64
lib = ct.CDLL(None)


def bind(name, result, *args):
    fn = getattr(lib, "tdc_" + name)
    fn.restype, fn.argtypes = result, args
    return fn


rx_open = bind("rx_open", P, ct.c_bool, ct.c_char_p, P, P)
rx_arm = bind("rx_arm", None, P, ct.c_bool)
rx_node = bind("rx_node", U, P)
rx_read = bind("rx_read", I, P, P, P, ct.c_size_t)
rx_stop = bind("pw_receiver_stop", None, P)
mix_config = bind("mix_config", None, P, P)
mix_levels = bind("mix_levels", None, P, P)
input_levels = bind("input_levels", None, P, P)
unsaved = bind("agent_unsaved", None, I)
mix_input = bind("agent_input", P, U, ct.c_char_p)
state = bind("agent_state", None, P)
mute = bind("agent_mute", None, I)
tap = bind("agent_tap", None, U)
read_tap = bind("agent_read_tap", U, P)


read_drops = bind("agent_drops", None, P)


def drops():
    out = (L * 3)()
    read_drops(out)
    return tuple(out)


def snapshot():
    out = (L * 12)()
    state(out)
    return tuple(out)


PIANO = "usb-Roland_Roland_Digital_Piano-"


def is_source(key, props):
    name = props.get("node.name", "")
    if props.get("media.class") != "Audio/Source":
        return False
    if key == "roland":
        return name.startswith("alsa_input." + PIANO)
    return name.startswith("alsa_input.pci-") and "Digital Microphone" in props.get(
        "node.description", ""
    )


def input_profile(params):
    """Best profile that records, or None unless the whole card is switched off."""
    if [p.get("name") for p in params.get("Profile", [])] != ["off"]:
        return None
    options = []
    for profile in params.get("EnumProfile", []):
        kinds = {c[0] for c in profile.get("classes", []) if isinstance(c, list)}
        if "Audio/Source" in kinds and profile.get("available") != "no":
            # Prefer recording only, so that the system gains no extra speaker.
            options.append(("Audio/Sink" not in kinds, profile["priority"], profile["index"]))
    return max(options)[2] if options else None


def scan():
    dump = subprocess.run(["pw-dump"], capture_output=True, timeout=2, check=True)
    objects = json.loads(dump.stdout)
    nodes, links, cards = {}, {}, {}
    for obj in objects:
        p = obj.get("info", {}).get("props", {})
        if obj["type"].endswith(":Node"):
            nodes[obj["id"]] = p
        if obj["type"].endswith(":Link"):
            links.setdefault(p["link.input.node"], set()).add(p["link.output.node"])
        if obj["type"].endswith(":Device") and p.get("device.name", "").startswith(
            "alsa_card." + PIANO
        ):
            cards[obj["id"]] = input_profile(obj["info"].get("params", {}))
    clients = {
        obj["id"]: obj.get("info", {}).get("props", {})
        for obj in objects
        if obj["type"].endswith(":Client")
    }
    for props in nodes.values():
        props["owner.pid"] = clients.get(props.get("client.id"), {}).get("application.process.id")
    return nodes, links, cards


def graph():
    return scan()[:2]


def enable_card(card, profile):
    """Session-only. The system's stored choice for the device stays as it is."""
    value = json.dumps({"index": profile, "save": False})
    subprocess.run(
        ["pw-cli", "set-param", str(card), "Profile", value],
        capture_output=True,
        timeout=3,
        check=True,
    )


def decibels(peak):
    return round(20 * math.log10(max(1, peak) / 32768), 1)


def route_report(nodes, links, s):
    report = {}
    for node, props in nodes.items():
        name = props.get("node.name", "")
        if name in ("discord-capture", "discord-camera"):
            matches = links.get(node, set()) == {s[4 if name == "discord-capture" else 5]}
            report[name] = "TuxDroid PipeWire" if matches else "different route"
    return report


def serial_for(nodes, node, expected):
    props = nodes.get(node, {})
    if props.get("node.name") != expected or str(props.get("owner.pid")) != str(os.getpid()):
        raise ValueError(f"{expected} registration changed or not owned by TuxDroid")
    return str(props["object.serial"])


class Engine:
    def __init__(self, ptr):
        self.ptr = ptr
        self.revision = 0
        self.config = self.name = None
        self.attached = {}
        self.confirmed = set()
        self.blocked = set()
        self.pending = False
        self.next_scan = 0
        self.alive = True
        self.routes = {}
        # Mixed levels follow gain, mute and capture. Agents only ever see these.
        self.levels = {}
        # The page shows what arrives at each channel, including muted ones.
        self.meters = {}
        # missing, several, off, connecting, connected or lost, per local input.
        self.status = {}
        self.wake = False
        self.disconnect = lambda: None
        self.scan_error = ""

    def configure(self, name, mix):
        if (name, mix) == (self.name, self.config):
            return
        channels = []
        for key in SOURCES:
            strip = mix["inputs"].get(key)
            channels += (
                [int(not strip["muted"]), round(strip["gain_db"] * 1000), strip["delay_ms"]]
                if strip
                else [0, 0, 0]
            )
        channels += [
            round(mix["master_db"] * 1000),
            int(mix["limiter"]),
            int(mix["ducking"]),
            mix["av_sync_ms"],
        ]
        mix_config(self.ptr, (I * 13)(*channels))
        self.config, self.name = mix, name
        self.revision += 1
        self.next_scan = 0

    def detach(self, index):
        if index in self.attached:
            mix_input(index, None)
            self.attached.pop(index)
            self.confirmed.discard(index)

    def refresh(self):
        self.blocked.clear()
        self.wake = True
        self.next_scan = 0

    def audible(self, i, s):
        strip = self.config["inputs"].get(SOURCES[i + 1])
        return bool(s[0] and not s[1] and strip and not strip["muted"])

    def lose(self, i, s):
        """An audible channel never moves to a replacement without the user."""
        self.detach(i)
        if self.audible(i, s):
            self.blocked.add(i)
            self.disconnect()

    def poll(self, s):
        self.blocked = {i for i in self.blocked if self.audible(i, s)}
        arriving, mixed = (U * 6)(), (U * 8)()
        input_levels(self.ptr, arriving)
        mix_levels(self.ptr, mixed)
        for i, key in enumerate((*SOURCES, "mix")):
            pair = slice(i * 2, i * 2 + 2)
            self.levels[key] = [decibels(x) for x in mixed[pair]]
            if key == "mix":
                self.meters[key] = self.levels[key]
                continue
            gain = self.config["inputs"].get(key, {}).get("gain_db", 0)
            self.meters[key] = [
                round(decibels(x) + gain, 1) if x else decibels(0) for x in arriving[pair]
            ]
        local = [key for key in SOURCES[1:] if key in self.config["inputs"]]
        for i in list(self.attached):
            if SOURCES[i + 1] not in local:
                self.detach(i)
        if (s[0] or local) and not self.pending and time.monotonic() >= self.next_scan:
            self.pending = True
            self.next_scan = time.monotonic() + (1.5 if s[0] else 3)
            wake, self.wake = self.wake and "roland" in local, False

            def work():
                try:
                    result = scan()
                    if wake:
                        for card, profile in result[2].items():
                            if profile is not None:
                                enable_card(card, profile)
                                self.next_scan = 0
                except (ValueError, KeyError, OSError, subprocess.SubprocessError):
                    result = None
                GLib.idle_add(self.attach, result)

            threading.Thread(target=work, daemon=True).start()

    def attach(self, result):
        self.pending = False
        if not self.alive:
            return
        self.scan_error = "" if result else "PipeWire routing check failed."
        if not result:
            # Unknown is not the same as unplugged. Leave verified inputs alone.
            return
        s = snapshot()
        nodes, links, cards = result
        self.routes = route_report(nodes, links, s) if s[0] else {}
        for i, key in enumerate(SOURCES[1:]):
            if key not in self.config["inputs"]:
                self.status.pop(key, None)
                continue
            if i in self.blocked:
                continue
            candidates = [
                (n, str(p["object.serial"])) for n, p in nodes.items() if is_source(key, p)
            ]
            identity = candidates[0] if len(candidates) == 1 else None
            current = self.attached.get(i)
            if current and current[0] != identity:
                self.lose(i, s)
                self.status[key] = "lost" if i in self.blocked else "connecting"
                continue
            if not identity:
                off = key == "roland" and any(p is not None for p in cards.values())
                self.status[key] = "several" if candidates else "off" if off else "missing"
                continue
            self.status[key] = "connected" if i in self.confirmed else "connecting"
            if not current:
                rx = mix_input(i, identity[1].encode())
                if rx:
                    self.attached[i] = (identity, rx)
                    self.next_scan = time.monotonic() + 0.2
            else:
                valid = links.get(rx_node(current[1])) == {identity[0]}
                rx_arm(current[1], valid)
                if valid:
                    self.confirmed.add(i)
                    self.status[key] = "connected"
                elif i in self.confirmed:
                    self.lose(i, s)
                    self.status[key] = "lost" if i in self.blocked else "connecting"

    def close(self):
        self.alive = False
        for i in list(self.attached):
            self.detach(i)
