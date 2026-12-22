"""Main-context authorization, revocation, D-Bus control and sealed media handoff."""

import fcntl
import json
import math
import os
import secrets
import tempfile
import threading
import time
from pathlib import Path

import native
from capture import collect
from gi.repository import Gio, GLib, Gtk
from scene import BUS, OBJECT, SOURCES, check

ADAPTER = Path(__file__).with_name("adapter.py").resolve()

INTERFACE = f"""<node><interface name="{BUS}">
 <method name="Scene"><arg type="s" direction="in"/><arg type="s" direction="out"/></method>
 <method name="Observe"><arg type="s" direction="in"/><arg type="s" direction="out"/></method>
 <method name="Take"><arg type="s" direction="in"/><arg type="h" direction="out"/></method>
</interface></node>"""


def failure(reply, reason):
    reply.return_dbus_error(BUS + ".Unavailable", str(reason)[:300])


def caption(text):
    return Gtk.Label(label=text, xalign=0, wrap=True, max_width_chars=36)


class Monitor:
    def __init__(self, engine, menu, band, execute, scenes, notify):
        self.engine, self.scenes, self.execute, self.notify = engine, scenes, execute, notify
        self.applied = self.sender = self.job = self.ready = self.last = None
        self.watch_id = 0
        self.expire = None
        self.preferences = scenes.path.with_name("agent-access.json")
        self.revoking = False
        self.name = scenes.active
        self.previous = native.snapshot()
        self.stopped = False
        self.switches = {}
        self.client = caption("No monitoring client connected")
        menu.append(self.client)
        menu.append(caption("Permissions are remembered. Shared media may reach a hosted model."))

        def switch(key, title, box):
            b = Gtk.CheckButton(label=title)
            box.append(b)
            self.switches[key] = b

        switch("control", "Allow local mixer commands", menu)
        switch("audio", "Listen to mixed output", menu)
        switch("video", "View camera output", menu)
        choices = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=5)
        for k, title in zip(SOURCES, ("Phone microphone", "Roland", "Laptop microphone")):
            switch(k, title, choices)
        expander = Gtk.Expander(label="Isolated inputs", child=choices)
        menu.append(expander)
        switch("adjust", "Allow verified sync corrections", menu)
        row = Gtk.Box(spacing=8)
        self.limit = Gtk.CheckButton(label="Session limit", hexpand=True)
        self.limit.set_tooltip_text("Leave unchecked for access without a time limit.")
        row.append(self.limit)
        self.minutes = Gtk.SpinButton.new_with_range(1, 60, 1)
        self.minutes.set_value(10)
        self.minutes.set_numeric(True)
        self.minutes.set_tooltip_text("Changing the duration restarts the countdown.")
        row.append(self.minutes)
        row.append(Gtk.Label(label="min"))
        menu.append(row)
        self.restore_preferences()
        self.minutes.set_sensitive(self.limit.get_active())
        self.limit.connect("toggled", self.limit_changed)
        self.minutes.connect("value-changed", self.limit_changed)
        for switch in self.switches.values():
            switch.connect("toggled", self.permission)
        self.remaining = caption("No permissions granted")
        menu.append(self.remaining)
        for parent, text in [(menu, "Revoke all"), (band, "Stop monitoring")]:
            b = Gtk.Button(label=text, valign=Gtk.Align.CENTER)
            b.connect("clicked", lambda _: self.revoke())
            if parent == band:
                self.indicator = b
                b.hide()
                band.insert_child_after(b, band.get_first_child())
            else:
                parent.append(b)
        self.bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
        info = Gio.DBusNodeInfo.new_for_xml(INTERFACE)
        self.reg = self.bus.register_object(OBJECT, info.interfaces[0], self.call, None, None)
        self.owner = Gio.bus_own_name_on_connection(
            self.bus, BUS, Gio.BusNameOwnerFlags.DO_NOT_QUEUE, None, None
        )
        self.poll(self.previous)

    def clear(self):
        if self.ready is not None:
            os.close(self.ready["fd"])
            self.ready = None
        if self.job:
            self.job["cancel"].set()
            native.tap(0)
        if self.applied:
            self.rollback(native.snapshot())
        self.last = None
        self.indicator.hide()

    def restore_preferences(self):
        try:
            prefs = json.loads(self.preferences.read_text())
            check(isinstance(prefs, dict), "Invalid settings")
            limited, minutes = prefs["limited"], prefs["minutes"]
            check(
                type(limited) is bool and type(minutes) is int and 1 <= minutes <= 60,
                "Invalid duration",
            )
            self.limit.set_active(limited)
            self.minutes.set_value(minutes)
            if prefs.get("adapter") != str(ADAPTER):
                return
            grants = prefs["grants"]
            check(
                isinstance(grants, list) and all(k in self.switches for k in grants),
                "Unknown permission",
            )
            grants = [k for k in grants if k not in SOURCES or prefs.get("scene") == self.name]
            if limited and grants:
                deadline = prefs["expires_at"]
                check(
                    type(deadline) in (int, float) and math.isfinite(deadline), "Invalid deadline"
                )
                remaining = deadline - time.time()
                if remaining <= 0:
                    self.save_preferences()
                    return
                self.expire = time.monotonic() + min(remaining, minutes * 60)
            for key in grants:
                self.switches[key].set_active(True)
        except FileNotFoundError:
            pass
        except (KeyError, TypeError, ValueError, OSError, OverflowError):
            self.notify("Could not load Agent access settings. Access is off.", True)

    def save_preferences(self):
        # Persist choices, never the bus connection or a pending media handle.
        grants = [k for k, b in self.switches.items() if b.get_active()]
        deadline = None
        if self.expire is not None:
            deadline = time.time() + (self.expire - time.monotonic())
        prefs = {
            "adapter": str(ADAPTER),
            "grants": grants,
            "scene": self.name if any(k in SOURCES for k in grants) else None,
            "limited": self.limit.get_active(),
            "minutes": self.minutes.get_value_as_int(),
            "expires_at": deadline,
        }
        tmp = None
        try:
            self.preferences.parent.mkdir(parents=True, exist_ok=True)
            with tempfile.NamedTemporaryFile(
                mode="w", dir=self.preferences.parent, delete=False
            ) as f:
                tmp = Path(f.name)
                json.dump(prefs, f, indent=2)
                f.write("\n")
            tmp.replace(self.preferences)
        except OSError:
            self.notify("Could not save Agent access. Check permissions after restarting.", True)
            if tmp is not None:
                tmp.unlink(missing_ok=True)

    def update_timer(self, restart=False):
        limited = self.limit.get_active()
        self.minutes.set_sensitive(limited)
        if not limited or not any(b.get_active() for b in self.switches.values()):
            self.expire = None
        elif restart or self.expire is None:
            self.expire = time.monotonic() + 60 * self.minutes.get_value_as_int()
        self.save_preferences()

    def limit_changed(self, _widget):
        self.update_timer(restart=True)

    def permission(self, _toggle):
        if self.revoking:
            return
        self.clear()
        self.update_timer()

    def revoke(self):
        self.clear()
        self.revoking = True
        try:
            for b in self.switches.values():
                b.set_active(False)
        finally:
            self.revoking = False
        self.expire = None
        self.save_preferences()

    def lost(self, *_):
        self.clear()
        self.sender = None
        self.client.set_text("No monitoring client connected")
        if self.watch_id:
            Gio.bus_unwatch_name(self.watch_id)
            self.watch_id = 0

    def close(self):
        self.stopped = True
        self.lost()
        self.bus.unregister_object(self.reg)
        Gio.bus_unown_name(self.owner)
        if self.job:
            self.job["thread"].join(timeout=3)

    def enabled(self, key):
        if not self.switches[key].get_active():
            return False
        if self.limit.get_active() and (self.expire is None or time.monotonic() >= self.expire):
            return False
        if key == "control":
            return True
        return bool(
            self.sender
            and self.previous[0]
            and (key not in SOURCES or key in self.engine.config["inputs"])
        )

    def token(self, s):
        return (*s[:8], self.engine.revision)

    def poll(self, s):
        previous = self.previous
        self.previous = s
        if self.expire is not None and time.monotonic() >= self.expire:
            self.revoke()
        elif (previous[0] and not s[0]) or previous[2:6] != s[2:6]:
            self.clear()
        if self.name != self.scenes.active:
            self.name = self.scenes.active
            self.clear()
            for k in SOURCES:
                self.switches[k].set_active(False)
        for k, b in self.switches.items():
            if k == "control":
                continue
            available = k not in SOURCES or k in self.engine.config["inputs"]
            if not available:
                b.set_active(False)
            # A saved grant can always be withdrawn, even while disconnected.
            b.set_sensitive(b.get_active() or bool(self.sender and s[0] and available))
        if self.applied and time.monotonic() > self.applied["until"] and not self.job:
            self.rollback(s)
        if self.ready and time.monotonic() >= self.ready["until"]:
            self.clear()
        for obj in [self.job, self.ready, self.last, self.applied]:
            if obj and obj["token"] != self.token(s):
                self.clear()
                break
        text = "No permissions granted"
        if self.expire is not None:
            minutes, seconds = divmod(max(0, math.ceil(self.expire - time.monotonic())), 60)
            text = f"Access expires in {minutes}:{seconds:02d}"
        elif any(b.get_active() for b in self.switches.values()):
            text = "No time limit"
        if text != self.remaining.get_text():
            self.remaining.set_text(text)

    def connect_client(self, sender):
        if sender == self.sender:
            return
        check(not self.sender, "Another adapter is connected")
        pid = self.bus.call_sync(
            "org.freedesktop.DBus",
            "/org/freedesktop/DBus",
            "org.freedesktop.DBus",
            "GetConnectionUnixProcessID",
            GLib.Variant("(s)", (sender,)),
            None,
            Gio.DBusCallFlags.NONE,
            1000,
            None,
        ).unpack()[0]
        argv = Path(f"/proc/{pid}/cmdline").read_bytes().split(b"\0")
        exe = Path(f"/proc/{pid}/exe").resolve()
        check(
            exe == Path("/usr/bin/python3").resolve()
            and argv[1:] == [b"-I", os.fsencode(ADAPTER), b""],
            "Start this installation's adapter with /usr/bin/python3 -I and its absolute path",
        )
        self.sender = sender
        self.client.set_text(f"Agent adapter · PID {pid} · {sender}")
        self.watch_id = Gio.bus_watch_name_on_connection(
            self.bus, sender, Gio.BusNameWatcherFlags.NONE, None, self.lost
        )

    def call(self, conn, sender, path, iface, method, params, reply):
        try:
            s = native.snapshot()
            self.poll(s)
            raw = params.unpack()[0]
            check(len(raw) < 65536, "Request too large")
            if method == "Take":
                check(
                    sender == self.sender and self.ready and self.ready["id"] == raw,
                    "Expired observation",
                )
                item, self.ready = self.ready, None
                try:
                    fds = Gio.UnixFDList.new()
                    index = fds.append(item["fd"])
                    reply.return_value_with_unix_fd_list(GLib.Variant("(h)", (index,)), fds)
                finally:
                    os.close(item["fd"])
                    self.indicator.hide()
                return
            req = json.loads(raw)
            check(isinstance(req, dict), "Expected an object")
            op = req.get("op")
            if method == "Scene":
                check(self.enabled("control"), "Enable local mixer commands in Agent access")
                if op == "panic":
                    native.mute(True)
                    self.clear()
                    result = {"muted": True}
                elif op == "status":
                    result = {
                        "active": self.scenes.active,
                        "revision": self.engine.revision,
                        "levels": self.engine.levels,
                        "routes": self.engine.routes,
                        "live": bool(s[0]),
                        "muted": bool(s[1]),
                    }
                else:
                    result = self.execute(req, True)
            elif op == "connect":
                self.connect_client(sender)
                result = {
                    "connected": True,
                    "pid": os.getpid(),
                    "grants": [k for k in self.switches if self.enabled(k)],
                }
            else:
                check(sender == self.sender, "Connect the agent first")
                if op == "stop":
                    self.clear()
                    result = {"stopped": True}
                elif op == "correct":
                    result = self.correct(req, s)
                else:
                    check(op in ("observe", "watch", "verify"), "Unsupported request")
                    check(not self.applied or op == "verify", "Verify the pending correction first")
                    if op == "verify":
                        check(
                            self.applied
                            and req.get("id") == self.applied["id"]
                            and self.applied["token"] == self.token(s)
                            and self.enabled("adjust")
                            and self.enabled("control"),
                            "Stale correction",
                        )
                        req = {"op": "verify", "mode": "av", "duration_ms": 4000}
                    self.observe(req, s, reply)
                    return
            reply.return_value(GLib.Variant("(s)", (json.dumps(result),)))
        except Exception as exc:  # noqa: BLE001 - terminate this RPC without dropping the connection
            failure(reply, exc)

    def observe(self, req, s, reply):
        check(not self.job and not self.ready, "Another observation is pending")
        check(s[0], "Capture is not live")
        mode = req.get("mode", "av")
        watch = req["op"] in ("watch", "verify")
        duration = req.get("duration_ms", 4000 if mode == "av" else 2000)
        frames = req.get("frames", 1 if mode == "video" else 5)
        seconds = req.get("seconds", 10) if req["op"] == "watch" else 0
        check(type(seconds) is int and 0 <= seconds <= 60, "Invalid watch interval")
        if seconds:
            duration = min(4000, seconds * 1000)
            frames = 5
        source = req.get("source", "mix")
        check(
            mode in ("audio", "video", "av") and source in ("mix", *SOURCES),
            "Invalid mode or source",
        )
        check(type(duration) is int and 250 <= duration <= 5000, "Duration must be 250–5000 ms")
        check(type(frames) is int and 1 <= frames <= 10, "Expected 1–10 frames")
        check(source == "mix" or mode == "audio", "Isolation is audio-only")
        if mode != "video":
            check(
                self.enabled("audio" if source == "mix" else source),
                "Listening permission required",
            )
            check(not s[1], "Output muted")
        if mode != "audio":
            check(self.enabled("video"), "Viewing permission required")
        if source != "mix":
            check(
                source in self.engine.config["inputs"]
                and not self.engine.config["inputs"][source]["muted"],
                "Input absent or muted",
            )
            native.tap(SOURCES.index(source) + 1)
        self.last = None
        job = self.job = {
            "id": secrets.token_hex(16),
            "cancel": threading.Event(),
            "token": self.token(s),
            "reply": reply,
            "mode": mode,
            "source": source,
            "watch": watch,
            "initial": s,
            "verify": req["op"] == "verify",
            "audio_delivery": req.get("audio_delivery", True),
        }
        self.indicator.set_label(
            {"av": "Listening + viewing", "video": "Viewing", "audio": "Listening"}[mode]
            + " · Stop"
        )
        self.indicator.show()

        def worker():
            try:
                result = collect(
                    s, mode, source, duration, frames, job["cancel"], not watch, seconds
                )
            except Exception as exc:  # noqa: BLE001 - terminate this RPC without dropping the connection
                result = exc
            if not self.stopped:
                GLib.idle_add(self.finish, job, result)

        job["thread"] = threading.Thread(target=worker, daemon=True)
        job["thread"].start()

    def finish(self, job, result):
        if self.stopped:
            return
        s = native.snapshot()
        self.poll(s)
        self.job = None
        native.tap(0)
        reply = job["reply"]
        try:
            check(
                not job["cancel"].is_set() and self.token(s) == job["token"], "Observation canceled"
            )
            if isinstance(result, Exception):
                raise result
            report, blocks = result
            report.update(id=job["id"], scene=self.name, revision=self.engine.revision)
            report["events"] = []
            drops = report.pop("drops")
            if job["mode"] != "video":
                if report["audio"]["clipped_samples"]:
                    report["events"].append("clip")
                underruns = [
                    key
                    for i, key in enumerate(SOURCES)
                    if key in self.engine.config["inputs"]
                    and not self.engine.config["inputs"][key]["muted"]
                    and drops[i] > 0
                ]
                if underruns:
                    report["underruns"] = underruns
                    report["issues"].append("audio underrun")
            if report["issues"]:
                report["events"].append("dropout")
            sync = report.get("sync", {})
            if sync.get("state") == "estimate":
                if report["issues"]:
                    sync["state"] = "inconclusive"
                    sync.pop("suggested_nudge_ms", None)
                elif (
                    abs(sync["drift_ms"]) > sync["frame_interval_ms"] or sync["suggested_nudge_ms"]
                ):
                    report["events"].append("sync_drift")
            if (
                sync.get("state") == "estimate"
                and "different route" not in report["routes"].values()
            ):
                self.last = {
                    "token": job["token"],
                    "id": job["id"],
                    "sync": sync,
                    "until": time.monotonic() + 15,
                }
            if job["verify"]:
                applied = self.applied
                self.applied = None
                check(applied and applied["token"] == self.token(s), "Correction no longer current")
                if (
                    sync.get("state") != "estimate"
                    or "different route" in report["routes"].values()
                    or abs(sync["error_ms"]) >= abs(applied["error"])
                ):
                    self.execute({"op": "sync", "nudge": -applied["delta"]}, True)
                    report["correction"] = "reverted"
                else:
                    report["correction"] = "improved (unsaved)"
                self.last = None
            if not job["audio_delivery"]:
                blocks = [b for b in blocks if b["type"] != "audio"]
            if blocks:
                fd = os.memfd_create("tdc-observation", os.MFD_ALLOW_SEALING | os.MFD_CLOEXEC)
                try:
                    with os.fdopen(os.dup(fd), "wb") as stream:
                        stream.write(json.dumps(blocks).encode())
                    os.lseek(fd, 0, 0)
                    fcntl.fcntl(
                        fd,
                        fcntl.F_ADD_SEALS,
                        fcntl.F_SEAL_WRITE
                        | fcntl.F_SEAL_GROW
                        | fcntl.F_SEAL_SHRINK
                        | fcntl.F_SEAL_SEAL,
                    )
                    self.ready = {
                        "id": job["id"],
                        "token": job["token"],
                        "fd": fd,
                        "until": time.monotonic() + 3,
                    }
                except Exception:
                    os.close(fd)
                    raise
                report["handle"] = job["id"]
            else:
                self.indicator.hide()
            reply.return_value(GLib.Variant("(s)", (json.dumps(report),)))
        except Exception as exc:  # noqa: BLE001 - terminate this RPC without dropping the connection
            self.clear()
            failure(reply, exc)

    def rollback(self, s):
        item, self.applied = self.applied, None
        if item and item["token"] == self.token(s):
            self.execute({"op": "sync", "nudge": -item["delta"]}, True)
            self.last = None

    def correct(self, req, s):
        check(
            not self.job and not self.ready and self.enabled("adjust") and self.enabled("control"),
            "Sync correction is disabled",
        )
        last = self.last
        check(
            last
            and last["id"] == req.get("id")
            and last["token"] == self.token(s)
            and time.monotonic() < last["until"],
            "No recent verified measurement",
        )
        correction = last["sync"]["suggested_nudge_ms"]
        check(0 < abs(correction) <= 120, "Below uncertainty or outside correction limit")
        self.last = None
        result = self.execute({"op": "sync", "nudge": correction}, True)
        self.applied = {
            "until": time.monotonic() + 12,
            "token": self.token(s),
            "id": req["id"],
            "error": last["sync"]["error_ms"],
            "delta": correction,
        }
        return dict(result, applied_ms=correction, revision=self.engine.revision)
