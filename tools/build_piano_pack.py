#!/usr/bin/env python3
"""Build a DTPP piano pack from Salamander Grand Piano V3 (CC-BY, Alexander Holm).

Stdlib only. Downloads a 30-root by 4-layer subset, trims each sample with
ffmpeg, encodes Ogg Vorbis, and writes assets/piano.pack.
"""

from __future__ import annotations

import argparse
import array
import math
import shutil
import struct
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path
from typing import NamedTuple
from urllib.parse import quote

SAMPLE_RATE = 48000
ONSET_THRESHOLD = 33  # about -60 dBFS on 16-bit PCM
FADE_SECONDS = 0.8
WORKERS = 8
PACK_MAGIC = b"DTPP"
PACK_VERSION = 1
HEADER_STRUCT = struct.Struct("<4sII")
ENTRY_STRUCT = struct.Struct("<BBHIII")
SOURCE_BASE = (
    "https://raw.githubusercontent.com/sfzinstruments/"
    "SalamanderGrandPiano/master/Samples/"
)
SOURCE_LAYERS = (4, 8, 12, 16)  # pack layer index is the tuple index
ROOTS = (
    ("A0", 21),
    ("C1", 24),
    ("D#1", 27),
    ("F#1", 30),
    ("A1", 33),
    ("C2", 36),
    ("D#2", 39),
    ("F#2", 42),
    ("A2", 45),
    ("C3", 48),
    ("D#3", 51),
    ("F#3", 54),
    ("A3", 57),
    ("C4", 60),
    ("D#4", 63),
    ("F#4", 66),
    ("A4", 69),
    ("C5", 72),
    ("D#5", 75),
    ("F#5", 78),
    ("A5", 81),
    ("C6", 84),
    ("D#6", 87),
    ("F#6", 90),
    ("A6", 93),
    ("C7", 96),
    ("D#7", 99),
    ("F#7", 102),
    ("A7", 105),
    ("C8", 108),
)

_PRINT_LOCK = threading.Lock()


class Job(NamedTuple):
    note: str
    midi: int
    src_layer: int
    layer: int
    filename: str
    url: str
    flac: Path
    ogg: Path


class Sample(NamedTuple):
    midi: int
    layer: int
    ogg: Path
    num_frames: int
    onset_sec: float
    peak: int


def log(message: str) -> None:
    with _PRINT_LOCK:
        print(message, file=sys.stderr, flush=True)


def target_seconds(midi: int) -> float:
    """Linear duration from 13 s at MIDI 21 to 2.5 s at MIDI 108."""
    return 13.0 + (midi - 21) * (2.5 - 13.0) / (108 - 21)


def build_jobs(cache: Path) -> list[Job]:
    ogg_dir = cache / "ogg"
    jobs: list[Job] = []
    for note, midi in ROOTS:
        for layer, src_layer in enumerate(SOURCE_LAYERS):
            filename = f"{note}v{src_layer}.flac"
            jobs.append(
                Job(
                    note=note,
                    midi=midi,
                    src_layer=src_layer,
                    layer=layer,
                    filename=filename,
                    url=SOURCE_BASE + quote(filename),
                    flac=cache / filename,
                    ogg=ogg_dir / f"{note}v{src_layer}.ogg",
                )
            )
    return jobs


def download_one(job: Job) -> None:
    dest = job.flac
    if dest.is_file() and dest.stat().st_size > 0:
        log(f"download skip {job.filename}")
        return

    dest.parent.mkdir(parents=True, exist_ok=True)
    part = dest.with_name(dest.name + ".part")
    last_error: Exception | None = None
    for attempt in range(1, 4):
        try:
            if part.exists():
                part.unlink()
            request = urllib.request.Request(
                job.url,
                headers={"User-Agent": "DT-SimplePiano/build_piano_pack"},
            )
            written = 0
            with urllib.request.urlopen(request, timeout=300) as response:
                expected = response.headers.get("Content-Length")
                with part.open("wb") as handle:
                    while True:
                        chunk = response.read(1 << 20)
                        if not chunk:
                            break
                        handle.write(chunk)
                        written += len(chunk)
                    handle.flush()
            if written <= 0:
                raise RuntimeError("empty body")
            if expected is not None and written != int(expected):
                raise RuntimeError(
                    f"short body ({written} bytes, Content-Length {expected})"
                )
            with part.open("rb") as handle:
                magic = handle.read(4)
            if magic != b"fLaC":
                raise RuntimeError(f"not a FLAC file (magic {magic!r})")
            part.replace(dest)
            log(f"download ok {job.filename} ({written} bytes)")
            return
        except Exception as exc:
            last_error = exc
            if part.exists():
                try:
                    part.unlink()
                except OSError:
                    pass
            retry = attempt < 3 and _retryable(exc)
            if not retry:
                break
            log(f"download retry {attempt}/3 {job.filename}: {exc}")
            time.sleep(1.5 * attempt)

    detail = last_error if last_error is not None else "unknown error"
    raise RuntimeError(f"download failed: {job.url}: {detail}")


def _retryable(exc: Exception) -> bool:
    if isinstance(exc, urllib.error.HTTPError):
        return exc.code in {429, 500, 502, 503, 504}
    if isinstance(exc, urllib.error.URLError):
        return True
    if isinstance(exc, TimeoutError):
        return True
    if isinstance(exc, RuntimeError):
        text = str(exc)
        return text.startswith("short body") or text.startswith("empty body")
    return False


DTMPEG = Path("D:/Dreamatron/Tools/DTmpeg/bin/ffmpeg.exe")
FFMPEG = str(DTMPEG) if DTMPEG.is_absolute() and DTMPEG.is_file() else "ffmpeg"


def run_ffmpeg(args: list[str], timeout: int) -> subprocess.CompletedProcess[bytes]:
    try:
        proc = subprocess.run(
            args,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=timeout,
            check=False,
        )
    except subprocess.TimeoutExpired as exc:
        raise RuntimeError(
            f"ffmpeg timed out after {timeout}s: {' '.join(args[:6])}"
        ) from exc
    if proc.returncode != 0:
        err = proc.stderr.decode("utf-8", "replace").strip()
        if len(err) > 2000:
            err = err[-2000:]
        raise RuntimeError(
            f"ffmpeg exited {proc.returncode}: {err or '(no stderr)'}"
        )
    return proc


def pcm_samples(raw: bytes) -> array.array:
    usable = len(raw) - (len(raw) % 4)
    if usable <= 0:
        raise RuntimeError("ffmpeg produced no PCM")
    samples = array.array("h")
    samples.frombytes(raw[:usable])
    return samples


def find_onset_seconds(samples: array.array) -> tuple[float, int]:
    nframes = len(samples) // 2
    onset_frame: int | None = None
    for index in range(nframes):
        left = samples[index * 2]
        right = samples[index * 2 + 1]
        if abs(left) >= ONSET_THRESHOLD or abs(right) >= ONSET_THRESHOLD:
            onset_frame = index
            break
    if onset_frame is None:
        return 0.0, nframes
    return max(0.0, onset_frame / SAMPLE_RATE - 0.001), nframes


def peak_in_region(samples: array.array, onset_sec: float, num_frames: int, nframes: int) -> int:
    start = int(math.floor(onset_sec * SAMPLE_RATE + 1e-9))
    if start < 0:
        start = 0
    end = start + num_frames
    if end > nframes:
        end = nframes
    peak = 0
    # Interleaved stereo over the trimmed window (at most 13 s).
    for value in samples[start * 2 : end * 2]:
        magnitude = abs(value)
        if magnitude > peak:
            peak = magnitude
    return peak


def process_one(job: Job, quality: int) -> Sample:
    decode = run_ffmpeg(
        [
            FFMPEG,
            "-hide_banner",
            "-loglevel",
            "error",
            "-nostdin",
            "-threads",
            "1",
            "-i",
            str(job.flac),
            "-f",
            "s16le",
            "-c:a",
            "pcm_s16le",
            "-ac",
            "2",
            "-ar",
            str(SAMPLE_RATE),
            "-",
        ],
        timeout=180,
    )
    samples = pcm_samples(decode.stdout)
    onset_sec, nframes = find_onset_seconds(samples)
    total_sec = nframes / SAMPLE_RATE
    remaining = max(0.0, total_sec - onset_sec)
    length = min(target_seconds(job.midi), remaining)
    if onset_sec + length > total_sec:
        length = max(0.0, total_sec - onset_sec)
    if length <= 0.0:
        raise RuntimeError(
            f"{job.filename}: no audio left after onset "
            f"(onset {onset_sec:.6f}s, decoded {total_sec:.6f}s)"
        )
    num_frames = int(round(length * SAMPLE_RATE))
    if num_frames <= 0:
        raise RuntimeError(f"{job.filename}: rounded length is 0 frames")

    fade = FADE_SECONDS if length >= FADE_SECONDS else length
    fade_start = length - fade
    audio_filter = (
        f"atrim=start={onset_sec:.8f}:duration={length:.8f},"
        f"asetpts=PTS-STARTPTS,"
        f"afade=t=out:st={fade_start:.8f}:d={fade:.8f}"
    )
    job.ogg.parent.mkdir(parents=True, exist_ok=True)
    run_ffmpeg(
        [
            FFMPEG,
            "-hide_banner",
            "-loglevel",
            "error",
            "-nostdin",
            "-threads",
            "1",
            "-y",
            "-i",
            str(job.flac),
            "-af",
            audio_filter,
            "-ar",
            str(SAMPLE_RATE),
            "-ac",
            "2",
            "-c:a",
            "libvorbis",
            "-q:a",
            str(quality),
            "-f",
            "ogg",
            str(job.ogg),
        ],
        timeout=180,
    )
    if not job.ogg.is_file() or job.ogg.stat().st_size <= 0:
        raise RuntimeError(f"encode produced an empty file: {job.ogg}")

    peak = peak_in_region(samples, onset_sec, num_frames, nframes)
    log(
        f"encode ok {job.filename} onset={onset_sec * 1000:.2f}ms "
        f"len={length:.3f}s frames={num_frames} peak={peak}"
    )
    return Sample(
        midi=job.midi,
        layer=job.layer,
        ogg=job.ogg,
        num_frames=num_frames,
        onset_sec=onset_sec,
        peak=peak,
    )


def run_pool(label: str, jobs: list[Job], function, *extra):
    results = []
    errors: list[BaseException] = []
    with ThreadPoolExecutor(max_workers=WORKERS) as pool:
        futures = [pool.submit(function, job, *extra) for job in jobs]
        for future in as_completed(futures):
            if future.cancelled():
                continue
            try:
                results.append(future.result())
            except Exception as exc:
                errors.append(exc)
                for pending in futures:
                    pending.cancel()
    if errors:
        lines = "\n".join(f"  {error}" for error in errors[:8])
        more = ""
        if len(errors) > 8:
            more = f"\n  ... {len(errors) - 8} more"
        raise RuntimeError(f"{label} failed ({len(errors)}):\n{lines}{more}")
    return results


def write_pack(path: Path, samples: list[Sample]) -> None:
    ordered = sorted(samples, key=lambda sample: (sample.midi, sample.layer))
    if len(ordered) != len(ROOTS) * len(SOURCE_LAYERS):
        raise RuntimeError(
            f"expected {len(ROOTS) * len(SOURCE_LAYERS)} samples, got {len(ordered)}"
        )
    blobs: list[bytes] = []
    for sample in ordered:
        data = sample.ogg.read_bytes()
        if len(data) < 4 or data[:4] != b"OggS":
            raise RuntimeError(f"encoded file is not Ogg: {sample.ogg}")
        blobs.append(data)

    data_offset = HEADER_STRUCT.size + ENTRY_STRUCT.size * len(ordered)
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("wb") as handle:
        handle.write(HEADER_STRUCT.pack(PACK_MAGIC, PACK_VERSION, len(ordered)))
        cursor = data_offset
        for sample, blob in zip(ordered, blobs):
            handle.write(
                ENTRY_STRUCT.pack(
                    sample.midi,
                    sample.layer,
                    0,
                    cursor,
                    len(blob),
                    sample.num_frames,
                )
            )
            cursor += len(blob)
        for blob in blobs:
            handle.write(blob)


def dbfs(peak: int) -> str:
    if peak <= 0:
        return "-inf"
    return f"{20.0 * math.log10(peak / 32768.0):.2f}"


def median(values: list[float]) -> float:
    ordered = sorted(values)
    count = len(ordered)
    mid = count // 2
    if count % 2:
        return ordered[mid]
    return (ordered[mid - 1] + ordered[mid]) / 2.0


def validate_and_summarize(path: Path, samples: list[Sample]) -> str:
    file_size = path.stat().st_size
    with path.open("rb") as handle:
        header = handle.read(HEADER_STRUCT.size)
        if len(header) != HEADER_STRUCT.size:
            raise RuntimeError("pack header is truncated")
        magic, version, count = HEADER_STRUCT.unpack(header)
        if magic != PACK_MAGIC:
            raise RuntimeError(f"bad magic {magic!r}, expected {PACK_MAGIC!r}")
        if version != PACK_VERSION:
            raise RuntimeError(f"bad version {version}, expected {PACK_VERSION}")
        if count != 120:
            raise RuntimeError(f"bad count {count}, expected 120")
        table = handle.read(ENTRY_STRUCT.size * count)
        if len(table) != ENTRY_STRUCT.size * count:
            raise RuntimeError("pack entry table is truncated")
        expected_data = HEADER_STRUCT.size + ENTRY_STRUCT.size * count
        cursor = expected_data
        prev_key = (-1, -1)
        for index in range(count):
            midi, layer, reserved, offset, size, _num_frames = ENTRY_STRUCT.unpack_from(
                table, index * ENTRY_STRUCT.size
            )
            key = (midi, layer)
            if key <= prev_key:
                raise RuntimeError(f"entries are not sorted at index {index}")
            prev_key = key
            if reserved != 0:
                raise RuntimeError(f"entry {index} reserved is {reserved}, expected 0")
            if offset != cursor:
                raise RuntimeError(
                    f"entry {index} offset {offset} is not contiguous (expected {cursor})"
                )
            if size < 4 or offset < 0 or offset + size > file_size:
                raise RuntimeError(
                    f"entry {index} span {offset}+{size} is outside the {file_size}-byte file"
                )
            handle.seek(offset)
            blob_magic = handle.read(4)
            if blob_magic != b"OggS":
                raise RuntimeError(
                    f"entry {index} (midi {midi} layer {layer}) does not start with OggS"
                )
            cursor += size
        if cursor != file_size:
            raise RuntimeError(
                f"pack tail mismatch: entries end at {cursor}, file size is {file_size}"
            )

    ordered = sorted(samples, key=lambda sample: (sample.midi, sample.layer))
    total_frames = sum(sample.num_frames for sample in ordered)
    total_seconds = total_frames / SAMPLE_RATE
    # 16-bit stereo: 4 bytes per frame.
    ram_bytes = total_frames * 4
    onsets_ms = [sample.onset_sec * 1000.0 for sample in ordered]
    layer_peak = [0, 0, 0, 0]
    for sample in ordered:
        if sample.peak > layer_peak[sample.layer]:
            layer_peak[sample.layer] = sample.peak

    size_mb = file_size / (1024 * 1024)
    ram_mb = ram_bytes / (1024 * 1024)
    lines = [
        f"file size: {size_mb:.2f} MB ({file_size} bytes)",
        f"total audio: {total_seconds:.3f} s",
        f"decoded RAM (16-bit stereo): {ram_mb:.2f} MB",
        (
            "onset ms: min "
            f"{min(onsets_ms):.2f}, median {median(onsets_ms):.2f}, "
            f"max {max(onsets_ms):.2f}"
        ),
        f"peak dBFS layer 0: {dbfs(layer_peak[0])}",
        f"peak dBFS layer 1: {dbfs(layer_peak[1])}",
        f"peak dBFS layer 2: {dbfs(layer_peak[2])}",
        f"peak dBFS layer 3: {dbfs(layer_peak[3])}",
        "validation: OK",
    ]
    return "\n".join(lines)


def parse_args(argv: list[str]) -> argparse.Namespace:
    repo_root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(
        description="Build a Salamander Grand Piano V3 sample pack (DTPP)."
    )
    parser.add_argument("--cache", required=True, type=Path, help="FLAC and Ogg cache directory")
    parser.add_argument(
        "--out",
        type=Path,
        default=repo_root / "assets" / "piano.pack",
        help="output pack path (default: <repo>/assets/piano.pack)",
    )
    parser.add_argument("--quality", type=int, default=5, help="libvorbis -q:a (default 5)")
    args = parser.parse_args(argv)
    if not 0 <= args.quality <= 10:
        parser.error("--quality must be from 0 to 10")
    return args


def main(argv: list[str] | None = None) -> int:
    args = parse_args(sys.argv[1:] if argv is None else argv)
    if shutil.which(FFMPEG) is None:
        print("error: ffmpeg not found on PATH", file=sys.stderr)
        return 1

    cache = args.cache
    cache.mkdir(parents=True, exist_ok=True)
    (cache / "ogg").mkdir(parents=True, exist_ok=True)
    jobs = build_jobs(cache)
    if len(jobs) != 120:
        print(f"error: expected 120 jobs, built {len(jobs)}", file=sys.stderr)
        return 1

    log(f"cache: {cache}")
    log(f"out: {args.out}")
    log(f"jobs: {len(jobs)} quality: {args.quality}")

    try:
        run_pool("download", jobs, download_one)
        processed = run_pool("encode", jobs, process_one, args.quality)
        samples = [item for item in processed if isinstance(item, Sample)]
        if len(samples) != 120:
            raise RuntimeError(f"expected 120 encoded samples, got {len(samples)}")
        write_pack(args.out, samples)
        summary = validate_and_summarize(args.out, samples)
    except Exception as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1

    print(summary, flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
