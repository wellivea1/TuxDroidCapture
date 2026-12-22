"""Run only in a separate PipeWire daemon, D-Bus session and temporary config."""

import base64
import ctypes as ct
import json
import os
import select
import subprocess
import tempfile
import time
from pathlib import Path

import mixer
import native
from gi.repository import GLib

ctx = GLib.MainContext.default()
mon = mixer.monitor
adapter = Path(mixer.__file__).with_name("adapter.py")
proc = subprocess.Popen(
    ["/usr/bin/python3", "-I", str(adapter)], stdin=subprocess.PIPE, stdout=subprocess.PIPE
)
seq = 0


def pump():
    while ctx.pending():
        ctx.iteration(False)
    time.sleep(0.002)


def call(tool, fail=False, revoke=False, **args):
    global seq
    seq += 1
    msg = {
        "id": seq,
        "jsonrpc": "2.0",
        "method": "tools/call",
        "params": {"name": tool, "arguments": args},
    }
    proc.stdin.write(json.dumps(msg).encode() + b"\n")
    proc.stdin.flush()
    deadline = time.monotonic() + 12
    while not select.select([proc.stdout], [], [], 0.001)[0]:
        pump()
        if revoke and mon.job:
            mon.revoke()
            revoke = False
        assert time.monotonic() < deadline, tool
    result = json.loads(proc.stdout.readline())["result"]
    header = json.loads(result["content"][0]["text"])
    print(tool, header, flush=True)
    assert bool(result.get("isError")) == fail, header
    return header, result["content"][1:]


test_live = native.bind("test_live", None, ct.c_int)
test_unsaved = native.bind("test_unsaved", ct.c_int)


def until(condition, seconds=6):
    deadline = time.monotonic() + seconds
    while not condition():
        assert time.monotonic() < deadline, (mixer.engine.status, mixer.engine.meters)
        pump()


def check_profiles():
    """Only a card that is entirely off is offered, recording-only if possible."""

    def entry(index, name, priority, *kinds, available="yes"):
        classes = [len(kinds), *([k, 1, "card.profile.devices", [0]] for k in kinds)]
        return dict(
            index=index, name=name, priority=priority, available=available, classes=classes
        )

    off = entry(0, "off", 0)
    pro = entry(1, "pro-audio", 1, "Audio/Source", "Audio/Sink")
    both = entry(2, "output+input", 90, "Audio/Sink", "Audio/Source")
    mic = entry(3, "input", 65, "Audio/Source")
    out = entry(4, "output", 99, "Audio/Sink")
    pick = lambda active, *others: native.input_profile(
        {"Profile": [active], "EnumProfile": [off, *others]}
    )
    assert pick(off, pro) == 1
    assert pick(off, pro, both, mic, out) == 3
    assert pick(off, pro, both, dict(mic, available="no")) == 2
    assert pick(off, out) is None and pick(off) is None
    assert pick(out, both, mic) is None  # In use. Leave the user's choice alone.
    assert native.input_profile({}) is None


def check_meters():
    """No application records here. A connected source shows its level regardless."""
    engine = mixer.engine
    # A −12 dBFS tone through −6 dB of gain.
    arriving = lambda: abs(max(engine.meters["roland"]) + 18) < 1
    until(lambda: arriving() and abs(max(engine.levels["mix"]) + 18) < 1)
    assert engine.status == {"roland": "connected"}
    route = engine.attached[0]

    call("mixer", op="update", name="Sound check", mix={"inputs": {"roland": {"muted": True}}})
    until(lambda: max(engine.levels["mix"]) < -80)
    until(arriving)
    assert max(engine.levels["roland"]) < -80  # Agents never see a muted input.

    test_live(0)
    until(lambda: not native.snapshot()[0])
    until(arriving)
    assert engine.attached[0] == route  # Neither mute nor stop drops the device.
    test_live(1)
    call("mixer", op="update", name="Sound check", mix={"inputs": {"roland": {"muted": False}}})
    until(lambda: abs(max(engine.levels["mix"]) + 18) < 1)

    # Unsaved scenes reach the window's save prompt, and its Save clears them.
    call("mixer", op="sync", nudge=5)
    assert test_unsaved()
    mixer.save()
    assert not test_unsaved()
    call("mixer", op="sync", reset=True, save=True)
    assert not test_unsaved()


def run():
    phase = os.environ.get("TDC_ACCESS_TEST")
    assert mon.sender is None and not mon.enabled("audio")
    info, _ = call("connect")
    if phase == "unlimited":
        assert not info["grants"]
        assert not mon.limit.get_active() and not mon.minutes.get_sensitive()
        for key in ("control", "audio", "video"):
            mon.switches[key].set_active(True)
        assert mon.expire is None and mon.enabled("audio")
        return
    if phase == "timed":
        assert set(info["grants"]) == {"control", "audio", "video"}
        assert mon.expire is None and not mon.minutes.get_sensitive()
        mon.limit.set_active(True)
        assert mon.minutes.get_sensitive() and mon.expire is not None
        mon.minutes.set_value(7)
        assert 419 <= mon.expire - time.monotonic() <= 420
        end = mon.expire
        mon.switches["adjust"].set_active(True)
        assert mon.expire == end
        mon.limit.set_active(False)
        assert mon.expire is None and mon.enabled("audio") and not mon.minutes.get_sensitive()
        mon.limit.set_active(True)
        return
    if phase == "verify":
        assert set(info["grants"]) == {"control", "audio", "video", "adjust"}
        assert mon.limit.get_active() and mon.minutes.get_value_as_int() == 7
        assert 0 < mon.expire - time.monotonic() < 420
        mon.expire = time.monotonic() - 1
        assert not mon.enabled("audio")
        call("mixer", op="status", fail=True)
        assert not json.loads(mon.preferences.read_text())["grants"]
        mon.limit.set_active(False)
    call("observe", mode="audio", fail=True)
    for key in ("control", "audio", "video", "phone", "adjust"):
        mon.switches[key].set_active(True)
    call("mixer", op="sync", audio=75)
    call("mixer", op="status")
    for mode in ("audio", "video", "av"):
        hdr, blocks = call("observe", mode=mode, duration_ms=4000 if mode == "av" else 500)
        if mode != "video":
            assert base64.b64decode(blocks[0]["data"])[:4] == b"RIFF"
            assert hdr["audio"]["peak_dbfs"] is not None
        if mode != "audio":
            assert base64.b64decode(blocks[-1]["data"])[:4] == b"\x89PNG"
    if (
        hdr.get("sync", {}).get("suggested_nudge_ms")
        and abs(hdr["sync"]["suggested_nudge_ms"]) <= 120
    ):
        response, _ = call("correct_sync", id=hdr["id"])
        assert response["verification"]["correction"] in ("improved (unsaved)", "reverted")
    call("observe", mode="audio", source="phone", duration_ms=500)
    _, items = call("watch", mode="audio", seconds=5)
    assert not items
    # Use a 44.1 kHz packed 24-bit stereo source, with the piano's node name.
    # The synthetic graph is created in scripts/test-agent-monitor.sh.
    with tempfile.TemporaryFile() as source:
        source.write((b"\x00\x00\x20" * 2 * 50 + b"\x00\x00\xe0" * 2 * 50) * 441 * 15)
        source.seek(0)
        stim = subprocess.Popen(
            [
                "pw-cat",
                "-p",
                "--raw",
                "--target",
                "0",
                "--rate",
                "44100",
                "--format",
                "s24",
                "--channels",
                "2",
                "-P",
                "media.class=Audio/Source node.name=alsa_input.usb-Roland_Roland_Digital_Piano-test node.virtual=true",
                "-",
            ],
            stdin=source,
        )
        try:
            call(
                "mixer",
                op="create",
                name="Sound check",
                empty=True,
                recall=True,
                mix={"inputs": {"roland": {"gain_db": -6}}},
            )
            timeout = time.monotonic() + 5
            while not mixer.engine.confirmed and time.monotonic() < timeout:
                pump()
            assert mixer.engine.confirmed, mixer.engine.attached
            assert not mon.enabled("phone")
            check_profiles()
            check_meters()
            mon.switches["roland"].set_active(True)
            report, _ = call("observe", mode="audio", source="roland", duration_ms=600)
            assert -24 < report["audio"]["peak_dbfs"] < -12, report
            call("mixer", op="recall", name="Default")
            call("observe", mode="audio", source="roland", fail=True)
        finally:
            stim.terminate()
            stim.wait(timeout=3)
        until(lambda: mixer.engine.status.get("roland") is None)
    call("observe", mode="audio", source="laptop", fail=True)
    call("observe", mode="av", duration_ms=1000, fail=True, revoke=True)
    call("observe", mode="video", fail=True)
    call("mixer", op="list", fail=True)
    assert not json.loads(mon.preferences.read_text())["grants"]


try:
    run()
finally:
    proc.stdin.close()
    proc.wait(timeout=4)
