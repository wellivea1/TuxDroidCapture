"""Run only in a separate PipeWire daemon, D-Bus session and temporary config."""

import base64
import json
import os
import select
import subprocess
import tempfile
import time
from pathlib import Path

import mixer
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
            mon.switches["roland"].set_active(True)
            report, _ = call("observe", mode="audio", source="roland", duration_ms=600)
            assert -24 < report["audio"]["peak_dbfs"] < -12, report
            call("mixer", op="recall", name="Default")
            call("observe", mode="audio", source="roland", fail=True)
        finally:
            stim.terminate()
            stim.wait(timeout=3)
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
