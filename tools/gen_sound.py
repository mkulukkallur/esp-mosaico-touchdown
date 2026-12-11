#!/usr/bin/env python3
"""Generate components/app_sound/assets/touchdown.pcm (16 kHz mono s16le).

Stadium horn, then a shouted "TouchDown!!" over a swelling crowd roar.
The voice comes from the Windows speech synthesizer (System.Speech, run via
PowerShell); the horn and crowd are synthesized here. Standard library only.

Usage (Windows): python tools/gen_sound.py [--voice-wav existing.wav]

--clip FILE instead takes a ready-made sound (16 kHz mono 16-bit WAV, e.g.
converted with `ffmpeg -i in.webm -ac 1 -ar 16000 -sample_fmt s16 out.wav`),
normalises it, fades the end and writes assets/touchdown_custom.pcm. The build
prefers that file; it is git-ignored, so third-party audio stays local.
"""
from __future__ import annotations

import argparse
import math
import random
import struct
import subprocess
import tempfile
import wave
from pathlib import Path

RATE = 16000
LENGTH_S = 4.0
VOICE_AT_S = 0.55
ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "components" / "app_sound" / "assets" / "touchdown.pcm"
OUT_CUSTOM = OUT.with_name("touchdown_custom.pcm")
FADE_S = 0.08

SSML = (
    "<speak version='1.0' xmlns='http://www.w3.org/2001/10/synthesis' xml:lang='en-US'>"
    "<prosody rate='+15%' pitch='+25%' volume='100'>Touchdown!</prosody></speak>"
)

PS_SCRIPT = r"""
Add-Type -AssemblyName System.Speech
$s = New-Object System.Speech.Synthesis.SpeechSynthesizer
$male = $s.GetInstalledVoices() | Where-Object { $_.VoiceInfo.Gender -eq 'Male' } | Select-Object -First 1
if ($male) { $s.SelectVoice($male.VoiceInfo.Name) }
$fmt = New-Object System.Speech.AudioFormat.SpeechAudioFormatInfo(16000, [System.Speech.AudioFormat.AudioBitsPerSample]::Sixteen, [System.Speech.AudioFormat.AudioChannel]::Mono)
$s.SetOutputToWaveFile($args[0], $fmt)
$s.SpeakSsml($args[1])
$s.Dispose()
"""


def tts_voice(path: Path) -> None:
    with tempfile.NamedTemporaryFile("w", suffix=".ps1", delete=False, encoding="utf-8") as f:
        f.write(PS_SCRIPT)
        script = f.name
    try:
        subprocess.run(
            ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", script,
             str(path), SSML],
            check=True,
        )
    finally:
        Path(script).unlink(missing_ok=True)


def read_wav(path: Path) -> list[float]:
    with wave.open(str(path), "rb") as w:
        if w.getsampwidth() != 2 or w.getnchannels() != 1 or w.getframerate() != RATE:
            raise SystemExit(f"{path}: need 16 kHz mono 16-bit")
        data = w.readframes(w.getnframes())
    samples = [s / 32768.0 for s in struct.unpack(f"<{len(data) // 2}h", data)]
    # Trim leading/trailing silence.
    idx = [i for i, s in enumerate(samples) if abs(s) > 0.02]
    return samples[idx[0]: idx[-1] + 1] if idx else samples


def shout(voice: list[float]) -> list[float]:
    peak = max(abs(s) for s in voice) or 1.0
    # Normalise, then drive into a soft clipper for a louder, "shouted" edge.
    return [math.tanh(2.2 * s / peak) / math.tanh(2.2) for s in voice]


def horn(n: int) -> list[float]:
    out = [0.0] * n
    freqs = (233.08, 293.66, 349.23)  # B-flat major chord
    dur = int(0.5 * RATE)
    for i in range(min(n, dur)):
        t = i / RATE
        env = min(1.0, t / 0.03) * (1.0 if t < 0.38 else max(0.0, 1 - (t - 0.38) / 0.12))
        vib = 1 + 0.004 * math.sin(2 * math.pi * 6 * t)
        v = sum(2 * ((f * vib * t) % 1.0) - 1 for f in freqs) / len(freqs)
        out[i] = math.tanh(1.8 * v) * env * 0.55
    return out


def crowd(n: int, rng: random.Random) -> list[float]:
    out = [0.0] * n
    lp1 = lp2 = 0.0
    hp_prev_in = hp_prev_out = 0.0
    swell = 0.0
    for i in range(n):
        t = i / RATE
        white = rng.uniform(-1, 1)
        lp1 += 0.18 * (white - lp1)          # ~500 Hz roll-off
        lp2 += 0.35 * (lp1 - lp2)
        hp = 0.995 * (hp_prev_out + lp2 - hp_prev_in)  # remove rumble
        hp_prev_in, hp_prev_out = lp2, hp
        if i % 400 == 0:                     # random swells of cheering
            swell = 0.7 + 0.3 * rng.random()
        rise = min(1.0, max(0.0, (t - 0.25) / 0.9))
        fall = 1.0 if t < 2.9 else max(0.0, 1 - (t - 2.9) / (LENGTH_S - 2.9))
        out[i] = hp * 3.2 * swell * rise * fall
    return out


def write_pcm(path: Path, samples: list[float]) -> None:
    peak = max(abs(s) for s in samples) or 1.0
    gain = 0.95 / peak
    pcm = struct.pack(f"<{len(samples)}h",
                      *(int(max(-1, min(1, s * gain)) * 32767) for s in samples))
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(pcm)
    with wave.open(str(path.with_suffix(".wav")), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(pcm)
    print(f"Wrote {path} ({len(pcm)} bytes, {len(samples) / RATE:.2f} s) and "
          f"{path.with_suffix('.wav').name}")


def custom_clip(src: Path) -> None:
    clip = read_wav(src)
    fade = int(FADE_S * RATE)
    for i in range(min(fade, len(clip))):
        clip[-1 - i] *= i / fade
    write_pcm(OUT_CUSTOM, clip)


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--voice-wav", type=Path, help="use this 16 kHz mono WAV instead of TTS")
    ap.add_argument("--clip", type=Path, help="use this 16 kHz mono WAV as the whole sound")
    args = ap.parse_args()
    if args.clip:
        custom_clip(args.clip)
        return

    if args.voice_wav:
        voice = read_wav(args.voice_wav)
    else:
        with tempfile.TemporaryDirectory() as tmp:
            wav = Path(tmp) / "voice.wav"
            tts_voice(wav)
            voice = read_wav(wav)
    voice = shout(voice)

    n = int(LENGTH_S * RATE)
    rng = random.Random(7)
    mix = [h + c * 0.28 for h, c in zip(horn(n), crowd(n, rng))]
    start = int(VOICE_AT_S * RATE)
    for i, s in enumerate(voice):
        if start + i < n:
            mix[start + i] += s * 0.9
    peak = max(abs(s) for s in mix) or 1.0
    gain = 0.95 / peak
    OUT.parent.mkdir(parents=True, exist_ok=True)
    pcm = struct.pack(f"<{n}h", *(int(max(-1, min(1, s * gain)) * 32767) for s in mix))
    OUT.write_bytes(pcm)
    wav_preview = OUT.with_suffix(".wav")
    with wave.open(str(wav_preview), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(pcm)
    print(f"Wrote {OUT} ({len(pcm)} bytes, {LENGTH_S:.1f} s) and {wav_preview.name}")


if __name__ == "__main__":
    main()
