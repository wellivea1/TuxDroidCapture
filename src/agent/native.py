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


def graph():
    dump = subprocess.run(["pw-dump"], capture_output=True, timeout=2, check=True)
    objects = json.loads(dump.stdout)
    nodes, links = {}, {}
    for obj in objects:
        p = obj.get("info", {}).get("props", {})
        if obj["type"].endswith(":Node"):
            nodes[obj["id"]] = p
        if obj["type"].endswith(":Link"):
            links.setdefault(p["link.input.node"], set()).add(p["link.output.node"])
    clients = {
        obj["id"]: obj.get("info", {}).get("props", {})
        for obj in objects
        if obj["type"].endswith(":Client")
    }
    for props in nodes.values():
        props["owner.pid"] = clients.get(props.get("client.id"), {}).get("application.process.id")
    return nodes, links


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
        self.levels = {}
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
        self.next_scan = 0

    def poll(self, s):
        if not s[0]:
            self.blocked.clear()
        levels = (U * 8)()
        mix_levels(self.ptr, levels)
        for i, key in enumerate((*SOURCES, "mix")):
            self.levels[key] = [
                round(20 * math.log10(max(1, x) / 32768), 1) for x in levels[i * 2 : i * 2 + 2]
            ]
        for i in list(self.attached):
            strip = self.config["inputs"].get(SOURCES[i + 1])
            if not s[0] or s[1] or not strip or strip["muted"]:
                self.detach(i)
        if s[0] and not self.pending and time.monotonic() >= self.next_scan:
            self.pending = True
            self.next_scan = time.monotonic() + 1.5

            def scan():
                try:
                    result = graph()
                except (ValueError, KeyError, OSError, subprocess.SubprocessError):
                    result = None
                GLib.idle_add(self.attach, result)

            threading.Thread(target=scan, daemon=True).start()

    def attach(self, result):
        self.pending = False
        if not self.alive:
            return
        s = snapshot()
        if not s[0]:
            return
        nodes, links = result or ({}, {})
        self.scan_error = "" if result else "PipeWire routing check failed."
        self.routes = route_report(nodes, links, s)
        for i, key in enumerate(SOURCES[1:]):
            if i in self.blocked:
                continue
            strip = self.config["inputs"].get(key)
            candidates = []
            if strip and not strip["muted"] and not s[1]:
                for n, p in nodes.items():
                    name = p.get("node.name", "")
                    if p.get("media.class") != "Audio/Source" or not name.startswith("alsa_input."):
                        continue
                    if (
                        i == 0 and name.startswith("alsa_input.usb-Roland_Roland_Digital_Piano-")
                    ) or (
                        i == 1
                        and name.startswith("alsa_input.pci-")
                        and "Digital Microphone" in p.get("node.description", "")
                    ):
                        candidates.append((n, str(p["object.serial"])))
            identity = candidates[0] if len(candidates) == 1 else None
            current = self.attached.get(i)
            if current and current[0] != identity:
                self.detach(i)
                self.blocked.add(i)
                self.disconnect()
                # Never silently rebind a running channel to a replacement.
                continue
            if not identity:
                continue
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
                elif i in self.confirmed:
                    self.detach(i)
                    self.blocked.add(i)
                    self.disconnect()

    def close(self):
        self.alive = False
        for i in list(self.attached):
            self.detach(i)
