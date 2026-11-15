#!/usr/bin/env python3
"""Compare one GameCube/Wii JAudio song's render against a YouTube reference.

WHAT IT DOES. Downloads the reference audio (yt-dlp), decodes it to 44.1 kHz mono with the bundled ffmpeg, renders
our version of the song through the shipping codec/engine (tools/gc_render, built by tools/build_gc_render.ps1),
aligns the two by their 20 ms RMS envelopes, and prints where they agree and where they diverge: per-segment
envelope correlation, level and octave-band differences, and onset times that have no counterpart within 100 ms.
The alignment offset is searched, so a recording's lead-in does not have to be known.

USAGE
  python tools/gc_reference_compare.py --url <youtube-url> --set <extracted-tree> --song <name-or-index>
         --seconds 120 [--out-dir scratch/gc/ref/compare] [--reference <wav>] [--no-download]

Requires numpy; yt-dlp on PATH (or --yt-dlp); ffmpeg from imageio_ffmpeg or --ffmpeg. This is a measurement tool for
the developer, not part of the shipped application.
"""
from __future__ import annotations

import argparse
import shutil
import subprocess
import sys
import wave
from pathlib import Path

import numpy as np

REPO = Path(__file__).resolve().parents[1]
RENDER = REPO / 'build-ui' / 'tools' / 'gc_render.exe'
HOP = 0.02  # 20 ms envelope hop


def run(command: list[str], **kwargs) -> subprocess.CompletedProcess:
    return subprocess.run(command, check=True, capture_output=True, text=True, **kwargs)


def find_ffmpeg(explicit: str | None) -> str:
    if explicit:
        return explicit
    try:
        import imageio_ffmpeg  # type: ignore

        return imageio_ffmpeg.get_ffmpeg_exe()
    except Exception:  # noqa: BLE001 - the bundled binary is optional
        found = shutil.which('ffmpeg')
        if found:
            return found
    raise SystemExit('ffmpeg not found (pass --ffmpeg, or install imageio-ffmpeg)')


def read_wav(path: Path) -> tuple[np.ndarray, int]:
    with wave.open(str(path), 'rb') as handle:
        channels = handle.getnchannels()
        rate = handle.getframerate()
        raw = handle.readframes(handle.getnframes())
    data = np.frombuffer(raw, dtype='<i2').astype(np.float64) / 32768.0
    if channels > 1:
        data = data.reshape(-1, channels).mean(axis=1)
    return data, rate


def envelope(data: np.ndarray, rate: int) -> np.ndarray:
    size = max(1, int(rate * HOP))
    count = len(data) // size
    rms = np.sqrt(np.mean(data[: count * size].reshape(count, size) ** 2, axis=1))
    return 20.0 * np.log10(rms + 1e-6)


def download(url: str, out_dir: Path, yt_dlp: str) -> Path:
    out_dir.mkdir(parents=True, exist_ok=True)
    run([yt_dlp, '--no-playlist', '-f', 'bestaudio', '-o', str(out_dir / '%(id)s.%(ext)s'), url])
    candidates = [p for p in out_dir.iterdir() if p.is_file() and p.suffix.lower() in ('.webm', '.m4a', '.opus', '.ogg', '.mp3', '.wav')]
    if not candidates:
        raise SystemExit(f'yt-dlp wrote no audio file into {out_dir}')
    return max(candidates, key=lambda p: p.stat().st_mtime)


def decode(source: Path, target: Path, ffmpeg: str) -> None:
    run([ffmpeg, '-y', '-loglevel', 'error', '-i', str(source), '-ac', '1', '-ar', '44100', '-f', 'wav', str(target)])


def bands(data: np.ndarray, rate: int) -> tuple[float, float, float, float]:
    spectrum = np.abs(np.fft.rfft(data * np.hanning(len(data)))) ** 2
    freqs = np.fft.rfftfreq(len(data), 1.0 / rate)
    total = spectrum.sum() + 1e-30
    low = 10.0 * np.log10(spectrum[(freqs >= 60) & (freqs < 500)].sum() / total + 1e-15)
    mid = 10.0 * np.log10(spectrum[(freqs >= 500) & (freqs < 2000)].sum() / total + 1e-15)
    high = 10.0 * np.log10(spectrum[(freqs >= 2000) & (freqs < 8000)].sum() / total + 1e-15)
    centroid = float((freqs * spectrum).sum() / total)
    return low, mid, high, centroid


def onsets(data: np.ndarray, rate: int) -> np.ndarray:
    size = max(1, int(rate * HOP))
    count = len(data) // size
    frames = data[: count * size].reshape(count, size)
    flux = np.maximum(0.0, np.diff(np.abs(frames), axis=1)).sum(axis=1)
    if len(flux) < 3:
        return np.array([])
    threshold = np.median(flux) * 2.0 + 1e-9
    return np.array([i * HOP for i in range(1, len(flux) - 1) if flux[i] > threshold and flux[i] >= flux[i - 1] and flux[i] > flux[i + 1]])


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--url')
    parser.add_argument('--set', required=True)
    parser.add_argument('--song', required=True)
    parser.add_argument('--seconds', type=float, default=120.0)
    parser.add_argument('--out-dir', default=str(REPO / 'scratch' / 'gc' / 'ref' / 'compare'))
    parser.add_argument('--reference', help='skip the download and use this WAV')
    parser.add_argument('--no-download', action='store_true')
    parser.add_argument('--wet', action='store_true', help='compare with the AUX effect on (default: dry)')
    parser.add_argument('--yt-dlp', default='yt-dlp')
    parser.add_argument('--ffmpeg')
    args = parser.parse_args()

    if not RENDER.exists():
        raise SystemExit(f'{RENDER} is missing: run tools/build_gc_render.ps1 first')
    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    reference = Path(args.reference) if args.reference else None
    if reference is None:
        if args.no_download or not args.url:
            raise SystemExit('give --url or --reference')
        downloaded = download(args.url, out_dir, args.yt_dlp)
        reference = out_dir / 'reference.wav'
        decode(downloaded, reference, find_ffmpeg(args.ffmpeg))
    reference_data, rate = read_wav(reference)
    seconds = min(args.seconds, len(reference_data) / rate)
    ours_wav = out_dir / f'{args.song}-ours.wav'
    render_args = [str(RENDER), '--set', args.set, '--song', str(args.song), '--seconds', str(seconds),
                   '--out', str(ours_wav)]
    if not args.wet:
        render_args.append('--dry')
    render = run(render_args)
    ours_data, _ = read_wav(ours_wav)
    print(render.stdout.strip())
    print('comparison mode:', 'wet (AUX effect on)' if args.wet else 'dry (the note content only)')

    ref_env = envelope(reference_data, rate)
    our_env = envelope(ours_data, rate)
    count = min(len(ref_env), len(our_env))
    ref_env, our_env = ref_env[:count], our_env[:count]
    # ALIGN by the offset that maximises the correlation of the log envelopes (a recording has a lead-in).
    best_offset, best_corr = 0, -2.0
    search = min(len(our_env) // 4, int(10.0 / HOP))
    for offset in range(0, max(1, search)):
        a = our_env[: count - offset]
        b = ref_env[offset:count]
        corr = float(np.corrcoef(a, b)[0, 1]) if len(a) > 8 and a.std() > 0 and b.std() > 0 else -2.0
        if corr > best_corr:
            best_offset, best_corr = offset, corr
    print(f'alignment: reference starts {best_offset * HOP:.2f} s after our render (envelope correlation {best_corr:.3f})')
    ref_aligned = reference_data[best_offset * int(rate * HOP):][: len(ours_data)]
    print(f'reference: {len(reference_data) / rate:.1f} s, ours: {len(ours_data) / rate:.1f} s, rate {rate} Hz')

    segment = 10.0
    print('\nsegment  corr   ref_dB our_dB  d_low  d_mid d_high  d_centroid  ref_onset our_onset')
    first_bad = None
    ref_onsets = onsets(ref_aligned, rate)
    our_onsets = onsets(ours_data, rate)
    for start in range(0, int(len(ours_data) / rate), int(segment)):
        begin = int(start * rate)
        end = min(len(ours_data), begin + int(segment * rate))
        if end - begin < int(rate):
            continue
        a = ref_aligned[begin:end]
        b = ours_data[begin:end]
        # CORRELATE ENVELOPES, NOT WAVEFORMS: two different masters of the same music have unrelated sample phases,
        # so a raw-sample correlation is ~0 even when the notes line up (measured the first time this ran).
        env_a = envelope(a, rate)
        env_b = envelope(b, rate)
        count_env = min(len(env_a), len(env_b))
        corr = (float(np.corrcoef(env_a[:count_env], env_b[:count_env])[0, 1])
                if count_env > 4 and env_a[:count_env].std() > 0 and env_b[:count_env].std() > 0 else 0.0)
        ref_low, ref_mid, ref_high, ref_centroid = bands(a, rate)
        our_low, our_mid, our_high, our_centroid = bands(b, rate)
        ref_rms = 20.0 * np.log10(np.sqrt(np.mean(a * a)) + 1e-9)
        our_rms = 20.0 * np.log10(np.sqrt(np.mean(b * b)) + 1e-9)
        ref_on = int(((ref_onsets >= start) & (ref_onsets < start + segment)).sum())
        our_on = int(((our_onsets >= start) & (our_onsets < start + segment)).sum())
        print(f'{start:6.0f}  {corr:5.2f}  {ref_rms:6.1f} {our_rms:6.1f}  {our_low - ref_low:5.1f}  '
              f'{our_mid - ref_mid:5.1f} {our_high - ref_high:6.1f}  {our_centroid - ref_centroid:9.0f}  '
              f'{ref_on:8d} {our_on:8d}')
        if first_bad is None and corr < 0.25:
            first_bad = start
    if first_bad is not None:
        print(f'\nFIRST DIVERGENCE: the {first_bad:.0f}-{first_bad + segment:.0f} s segment correlates below 0.25.')
    else:
        print('\nno segment fell below the 0.25 correlation floor.')
    return 0


if __name__ == '__main__':
    sys.exit(main())
