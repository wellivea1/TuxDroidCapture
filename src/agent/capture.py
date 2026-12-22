"""One bounded, cancellable observation of verified local PipeWire outputs."""

import ctypes as ct
import time
from contextlib import ExitStack

import native as n
from scene import check
from signals import process


def collect(s, mode, source, duration, count, cancel, deliver=True, watch_seconds=0):
    """Runs outside GTK. Never inspect an unverified route or fall back to a default."""
    nodes, _ = n.graph()
    receivers, targets, ids = {}, {}, {}
    video, audio, issues = [], [], set()
    scratch = ct.create_string_buffer(384 * 216 * 3)
    hdr = (ct.c_int64 * 10)()
    isolated = source != "mix"
    graph_delays = {}
    clocks = {}
    quantum_ms = 0
    seen = {}
    stamps = {}
    with ExitStack() as cleanup:
        for k, need, node, expected in (
            ("audio", mode != "video", s[4], "tuxdroid.microphone"),
            ("video", mode != "audio", s[5], "tuxdroid.camera"),
        ):
            if not need:
                continue
            serial = n.serial_for(nodes, node, expected)
            rx = n.rx_open(k == "video", serial.encode(), None, None)
            check(rx, f"Could not open {expected}")
            cleanup.callback(n.rx_stop, rx)
            receivers[k] = rx
            targets[k] = node
            ids[k] = {"serial": serial, "node": node, "name": expected}

        def verify():
            nodes, links = n.graph()
            for k, rx in receivers.items():
                obj = targets[k]
                check(
                    n.serial_for(nodes, obj, ids[k]["name"]) == ids[k]["serial"],
                    "Source replaced during observation",
                )
                if links.get(n.rx_node(rx)) != {obj}:
                    return None
            return n.route_report(nodes, links, s)

        deadline = time.monotonic() + 2.5
        while not cancel.wait(0.06):
            if verify() is not None:
                break
            check(time.monotonic() < deadline, "Could not verify target links")
        check(not cancel.is_set(), "Canceled")
        if "audio" in receivers:
            # Let the input rings fill before attributing underruns to a sample.
            check(not cancel.wait(0.22), "Canceled")
        # Discard negotiation buffers and any partial quantum before the common arm point.
        for rx in receivers.values():
            for _ in range(64):
                if n.rx_read(rx, hdr, scratch, len(scratch)) <= 0:
                    break
        if isolated:
            temp = (ct.c_int16 * 16384)()
            n.read_tap(temp)
        initial_drops = n.drops()
        arm = time.monotonic_ns()
        end_watch = time.monotonic() + watch_seconds
        deadline = time.monotonic() + duration / 1000 + 1.5
        windows = 0
        sequence = {}

        def window():
            report, blocks = process(audio, video, mode, duration, issues, deliver, count)
            if (
                "sync" in report
                and report["sync"]["state"] == "estimate"
                and clocks.get("audio") == "graph"
            ):
                sync = report["sync"]
                sync["uncertainty_ms"] += round(quantum_ms)
                if abs(sync["error_ms"]) <= sync["uncertainty_ms"]:
                    sync["suggested_nudge_ms"] = 0
            return report, blocks

        while not cancel.wait(0.004):
            for k, rx in receivers.items():
                for _ in range(32):
                    status = n.rx_read(rx, hdr, scratch, len(scratch))
                    check(status >= 0, "Receiver buffer size mismatch")
                    if not status:
                        break
                    pts, arr, seq, w, h, size, dropped, delay, flags, rate = hdr
                    if arr < arm:
                        continue
                    if dropped > stamps.setdefault(k, dropped) or (flags & 1 and k in seen):
                        issues.add(k + " discontinuity")
                    if seq >= 0:
                        if k in sequence and seq != sequence[k]:
                            issues.add(k + " sequence gap")
                        sequence[k] = seq + (size // 4 if k == "audio" else 1)
                    clocks[k] = "graph" if flags & 65536 else "header"
                    graph_delays[k] = round(delay / 1e6, 3)
                    # SPA headers may be stripped or rebased by adapters. The receive
                    # clock still gives paired local delivery, but not a trustworthy
                    # source-level PTS for automatic correction.
                    valid = pts > 0 and abs(arr - pts) < 500_000_000
                    if valid and pts < arm:
                        continue
                    if not valid:
                        issues.add(k + " timestamp unavailable")
                    stamp = pts if valid else arr
                    if k == "audio":
                        check(rate == 48000, "Unexpected audio rate")
                        quantum_ms = max(quantum_ms, size / 192)
                        if isolated:
                            continue
                        if audio:
                            expected = audio[0][0] + round(seen[k] * 1e9 / 48000)
                            if abs(stamp - expected) > 50_000_000:
                                issues.add("audio discontinuity")
                        seen[k] = seen.get(k, 0) + size // 4
                        audio.append((stamp, 0, 0, scratch[:size]))
                    else:
                        if k in seen and stamp == seen[k]:
                            continue
                        seen[k] = stamp
                        video.append((stamp, w, h, scratch[:size]))
            if isolated:
                ns = n.read_tap(temp)
                if ns:
                    audio.append(
                        (
                            time.monotonic_ns() - round(ns * 1e9 / 96000),
                            0,
                            0,
                            ct.string_at(temp, ns * 2),
                        )
                    )
            check(len(video) <= 390 and len(audio) <= 5000, "Receiver rate exceeded limits")
            if mode == "video" and count == 1 and video:
                break
            if (mode != "video" and not audio) or (mode != "audio" and not video):
                check(time.monotonic() < deadline, "No fresh buffers on requested route")
                continue
            origin = max(stream[0][0] for stream in (audio, video) if stream)
            audio_done = (
                not audio
                or audio[-1][0] + len(audio[-1][3]) * 1e9 / 192000 >= origin + duration * 1e6
            )
            video_done = not video or video[-1][0] >= origin + duration * 1e6
            if (audio_done and video_done) or time.monotonic() > deadline:
                if not watch_seconds or time.monotonic() + 0.25 >= end_watch:
                    break
                # Process completed windows while the bounded receiver queues
                # collect the next samples, without tearing down the links.
                prior, _ = window()
                estimate = prior.get("sync", {})
                if (
                    issues
                    or prior.get("audio", {}).get("clipped_samples")
                    or estimate.get("suggested_nudge_ms")
                    or abs(estimate.get("drift_ms", 0)) > estimate.get("frame_interval_ms", 0)
                ):
                    break
                windows += 1
                audio.clear()
                video.clear()
                seen.clear()
                duration = max(250, min(4000, round(1000 * (end_watch - time.monotonic()))))
                deadline = time.monotonic() + duration / 1000 + 1.5
        check(not cancel.is_set(), "Canceled")
        final_drops = n.drops()
        routes = verify()
        check(routes is not None, "Output link changed")
    report, blocks = window()
    report["windows"] = windows + 1
    report["drops"] = [b - a for a, b in zip(initial_drops, final_drops)]
    report.update(
        outputs=ids,
        clocks=clocks,
        routes=routes,
        source=source if audio else None,
        graph_delay_ms=graph_delays,
        evidence="local PipeWire receiver",
        origin_clock="CLOCK_MONOTONIC",
        session=s[2],
        video_epoch=s[3],
    )
    return report, blocks
