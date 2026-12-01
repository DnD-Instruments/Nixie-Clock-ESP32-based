#!/usr/bin/env python3
"""Синтез звуков боя (свои, без чужих записей): PCM16 моно 16 кГц.

    python scripts/make_bell_sounds.py

Пишет:
  data/sfx_hourly_bell.wav                    — бой во внутренней памяти (запасной вариант)
  audio/sd_card/bells/chime_hourly_bell.wav   — часовой/получасовой бой для карты (/bells)
  audio/sd_card/bells/chime_quarter.wav       — четвертной бой для карты (/bells)

Колокол — сумма негармонических обертонов с затуханием (типичный спектр колокола:
0.5 «гул», 1 «основной», 1.2 «терция», 1.5 «квинта», 2 «октава», 2.5, 3 — у верхних короче).
"""
import math
import os
import struct
import wave

RATE = 16000
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')

PARTIALS = [  # (отношение к основному, амплитуда, время затухания, с)
    (0.50, 0.55, 2.6),
    (1.00, 1.00, 1.9),
    (1.19, 0.45, 1.3),
    (1.50, 0.35, 1.0),
    (2.00, 0.40, 0.9),
    (2.51, 0.22, 0.6),
    (3.01, 0.15, 0.45),
]


def strike(freq, dur, gain=1.0):
    n = int(RATE * dur)
    out = [0.0] * n
    for ratio, amp, tau in PARTIALS:
        f = freq * ratio
        if f >= RATE / 2:
            continue
        w = 2 * math.pi * f / RATE
        for i in range(n):
            t = i / RATE
            attack = min(1.0, t / 0.004)            # мягкий удар без щелчка
            out[i] += gain * amp * attack * math.exp(-t / tau) * math.sin(w * i)
    return out


def mix(parts, total):
    n = int(RATE * total)
    buf = [0.0] * n
    for start, sig in parts:
        s0 = int(RATE * start)
        for i, v in enumerate(sig):
            if s0 + i < n:
                buf[s0 + i] += v
    return buf


def resample(buf, rate):
    # линейная интерполяция: синтез идёт в 16 кГц, для карты переводим в 44,1 кГц
    k = RATE / rate
    return [buf[min(int(i * k), len(buf) - 1)] * (1 - (i * k) % 1) + buf[min(int(i * k) + 1, len(buf) - 1)] * ((i * k) % 1)
            for i in range(int(len(buf) / k))]


def save(path, buf, peak=0.8, rate=RATE):
    m = max(1e-9, max(abs(v) for v in buf))
    k = peak * 32767 / m
    fade = int(RATE * 0.05)
    data = bytearray()
    for i, v in enumerate(buf):
        if i > len(buf) - fade:
            v *= (len(buf) - i) / fade
        data += struct.pack('<h', int(max(-32767, min(32767, v * k))))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with wave.open(path, 'wb') as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(bytes(data))
    print('%s  %.1f с, %d Гц, %d КБ' % (os.path.relpath(path, ROOT), len(buf) / rate, rate, len(data) // 1024))


hour = mix([(0.0, strike(392.0, 3.2))], 3.2)                       # соль: один глубокий удар
quarter = mix([(0.0, strike(659.3, 1.4, 0.8)), (0.45, strike(523.3, 1.6, 0.8))], 2.1)   # ми-до

save(os.path.join(ROOT, 'data', 'sfx_hourly_bell.wav'), hour)
save(os.path.join(ROOT, 'audio', 'sd_card', 'bells', 'chime_hourly_bell.wav'), resample(hour, 44100), rate=44100)
save(os.path.join(ROOT, 'audio', 'sd_card', 'bells', 'chime_quarter.wav'), resample(quarter, 44100), rate=44100)
