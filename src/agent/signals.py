"""Bounded signal analysis and MCP media encoding. No device access."""

import base64
import io
import itertools
import math
import statistics as stats
import struct
import wave
import zlib
from array import array


def png(rgb, width, height):
    def block(kind, body):
        return (
            struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))
        )

    stride = width * 3
    rows = b"".join(b"\0" + rgb[i : i + stride] for i in range(0, len(rgb), stride))
    return (
        b"\x89PNG\r\n\x1a\n"
        + block(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
        + block(b"IDAT", zlib.compress(rows, 2))
        + block(b"IEND", b"")
    )


def wav(pcm):
    buffer = io.BytesIO()
    with wave.open(buffer, "wb") as out:
        out.setparams((2, 2, 48000, 0, "NONE", ""))
        out.writeframes(pcm)
    return buffer.getvalue()


def media(kind, mime, data):
    return {"type": kind, "mimeType": mime, "data": base64.b64encode(data).decode("ascii")}


def peaks(values, threshold):
    """First rising edge per distinct transient, with a refractory interval."""
    out = []
    armed = True
    for ms, value in values:
        if value < threshold * 0.6:
            armed = True
        if armed and value >= threshold and (not out or ms - out[-1] > 180):
            out.append(ms)
            armed = False
    return out


def analyse_audio(pcm):
    data = array("h", pcm)
    windows = []
    sq = peak = clips = 0
    for start in range(0, len(data), 480):
        frame = data[start : start + 480]
        power = sum(v * v for v in frame)
        level = math.sqrt(power / len(frame))
        windows.append((start / 96, level))
        high, low = max(frame), min(frame)
        peak = max(peak, high, -low)
        if high >= 32767 or low <= -32768:
            clips += sum(v in (-32768, 32767) for v in frame)
        sq += power

    def db(v):
        return round(20 * math.log10(v / 32768), 2) if v else None

    baseline = stats.median(v for _, v in windows) if windows else 0
    events = peaks(windows, max(200, baseline * 4, peak * 0.12))
    return {
        "peak_dbfs": db(peak),
        "rms_dbfs": db(math.sqrt(sq / max(1, len(data)))),
        "clipped_samples": clips,
        "frames": len(data) // 2,
        "rate": 48000,
        "channels": 2,
    }, events


def analyse_video(frames):
    previous = None
    differences = []
    for ms, w, h, data in frames:
        # Green channel of a regular sample grid. Analyse every received frame.
        stride = max(1, w // 72) * 3
        grid = data[1::stride]
        if previous is not None and len(grid) == len(previous):
            delta = sum(abs(x - y) for x, y in zip(grid, previous)) / len(grid)
            differences.append((ms, delta))
        previous = grid
    if not differences:
        return []
    threshold = max(
        0.65, stats.median(y for _, y in differences) * 4, max(y for _, y in differences) * 0.32
    )
    return peaks(differences, threshold)


def alignment(audio, video, frame_ms, issues):
    result = {
        "state": "inconclusive",
        "audio_events": len(audio),
        "video_events": len(video),
        "frame_interval_ms": round(frame_ms, 2),
        "issues": sorted(issues),
    }
    if issues or min(len(audio), len(video)) < 3 or not 0 < frame_ms <= 100:
        return result
    # A transient may straddle either edge of the sample. Never force a
    # correspondence if two equally good time translations are possible.
    tolerance = max(20, frame_ms * 1.5)
    candidates = []
    for shift in (-1, 0, 1):
        pairs = list(zip(audio[max(0, shift) :], video[max(0, -shift) :]))
        errors = [a - v for a, v in pairs]
        if len(errors) < 3:
            continue
        median = stats.median(errors)
        if abs(median) > 350:
            continue
        if abs(errors[0] - median) > tolerance and min(pairs[0]) < 200:
            errors = errors[1:]
        if len(errors) >= 3 and max(errors) - min(errors) <= tolerance:
            candidates.append(errors)
    if not candidates:
        return result
    errors = max(candidates, key=len)
    if sum(len(seq) == len(errors) for seq in candidates) > 1:
        return result
    median = stats.median(errors)
    spread = max(errors) - min(errors)
    result.update(matches=len(errors), spread_ms=round(spread, 2))
    if spread > max(20, frame_ms * 1.5) or abs(median) > 350:
        return result
    uncertainty = math.ceil(frame_ms + 5 + spread / 2)
    return dict(
        result,
        state="estimate",
        error_ms=round(median, 1),
        uncertainty_ms=uncertainty,
        drift_ms=round(errors[-1] - errors[0], 1),
        suggested_nudge_ms=-round(median) if abs(median) > uncertainty else 0,
    )


def process(audio, video, mode, duration, issues, deliver=True, frame_count=5):
    """Packets are (first sample/frame monotonic ns, width, height, bytes)."""
    want_audio, want_video = mode != "video", mode != "audio"
    if (want_audio and not audio) or (want_video and not video):
        raise ValueError("Requested output not streaming")
    origin = max(seq[0][0] for seq in (audio, video) if seq)
    end = origin + duration * 1000000
    report = {"origin_ns": origin, "mode": mode}
    blocks = []
    if want_audio:
        pcm = b"".join(p[3] for p in audio)
        skip = max(0, round((origin - audio[0][0]) * 48000 / 1e9))
        pcm = pcm[4 * skip : 4 * (skip + 48 * duration)]
        if len(pcm) < duration * 192 - 960:
            issues.add("short audio")
        report["audio"], onsets = analyse_audio(pcm)
        if deliver and pcm:
            blocks.append(media("audio", "audio/wav", wav(pcm)))
    if want_video:
        frames = [((t - origin) / 1e6, w, h, d) for t, w, h, d in video if origin <= t <= end]
        if not frames:
            raise ValueError("No common observation interval")
        steps = [b[0] - a[0] for a, b in itertools.pairwise(frames)]
        interval = stats.median(steps) if steps else 0
        if steps and (min(steps) <= 0 or max(steps) > max(1, 1.8 * interval)):
            issues.add("video discontinuity")
        if frame_count > 1 and frames[-1][0] < duration - max(100, interval * 2):
            issues.add("short video")
        indices = sorted(
            {round(i * (len(frames) - 1) / max(1, frame_count - 1)) for i in range(frame_count)}
        )
        report["video"] = {
            "frames": len(frames),
            "offsets_ms": [round(frames[i][0], 2) for i in indices],
        }
        if deliver:
            for i in indices:
                _, w, h, rgb = frames[i]
                blocks.append(media("image", "image/png", png(rgb, w, h)))
        if want_audio:
            report["sync"] = alignment(onsets, analyse_video(frames), interval, issues)
    report["issues"] = sorted(issues)
    return report, blocks
