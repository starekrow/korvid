#!/usr/bin/env python3
"""warren's sounds, made by arithmetic so the files are the same anywhere.

    python3 examples/warren/assets/sounds/make_sounds.py

torch.wav: three seconds of a torch, to loop: a low bed of filtered noise that breathes,
and crackles (short bursts of bright noise) at uneven moments. Mono, 22,050 Hz, 16 bits;
the last fifth of a second is faded into the first so the loop has no seam.

hum.wav: two seconds of the lift's machinery, to loop: a hum at 50 Hz and its harmonics,
beating slowly against a tone a little off its third, and a breath of noise. Every tone
makes a whole number of cycles in the two seconds, and the noise is faded tail into head,
so the loop has no seam. Mono, 22,050 Hz, 16 bits.
"""
import math, os, struct, wave

RATE = 22050


class Lcg:
    def __init__(self, seed):
        self.s = seed & 0xFFFFFFFF

    def next(self):  # in [-1, 1)
        self.s = (self.s * 1664525 + 1013904223) & 0xFFFFFFFF
        return (self.s >> 8) / 8388608.0 - 1.0


def torch(seconds=3.0, seed=7):
    n = int(RATE * seconds)
    fade = RATE // 5
    rng = Lcg(seed)
    out = [0.0] * (n + fade)
    low = 0.0
    for i in range(n + fade):
        t = i / RATE
        low += 0.04 * (rng.next() - low)  # the bed: noise through a one-pole low-pass
        breath = 0.75 + 0.25 * math.sin(2 * math.pi * 0.7 * t) * math.sin(2 * math.pi * 0.23 * t + 1.0)
        out[i] = low * 3.0 * breath
    i = 0
    while i < n + fade:  # the crackles
        i += int(RATE * (0.03 + 0.22 * (rng.next() * 0.5 + 0.5) ** 2))
        size = int(RATE * (0.002 + 0.006 * (rng.next() * 0.5 + 0.5)))
        loud = 0.25 + 0.6 * (rng.next() * 0.5 + 0.5) ** 3
        for k in range(size):
            if i + k < n + fade:
                out[i + k] += rng.next() * loud * math.exp(-5.0 * k / size)
    for k in range(fade):  # the tail into the head
        a = k / fade
        out[k] = out[k] * a + out[n + k] * (1.0 - a)
    peak = max(abs(v) for v in out[:n])
    return [int(round(v / peak * 0.8 * 32767)) for v in out[:n]]


def hum(seconds=2.0, seed=11):
    n = int(RATE * seconds)
    fade = RATE // 5
    rng = Lcg(seed)
    # (Hz, loudness): each a whole number of cycles in `seconds`.
    tones = [(50.0, 1.0), (100.0, 0.55), (150.0, 0.35), (151.5, 0.2), (200.0, 0.15), (350.0, 0.05)]
    noise = [0.0] * (n + fade)
    low = 0.0
    for i in range(n + fade):
        low += 0.08 * (rng.next() - low)
        noise[i] = low
    for k in range(fade):  # the noise's tail into its head
        a = k / fade
        noise[k] = noise[k] * a + noise[n + k] * (1.0 - a)
    out = []
    for i in range(n):
        t = i / RATE
        v = sum(a * math.sin(2 * math.pi * f * t) for f, a in tones)
        out.append(v + noise[i] * 1.5)
    peak = max(abs(v) for v in out)
    return [int(round(v / peak * 0.8 * 32767)) for v in out]


def write(name, samples):
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), name)
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(struct.pack("<%dh" % len(samples), *samples))
    print("wrote", path, len(samples), "frames")


if __name__ == "__main__":
    write("torch.wav", torch())
    write("hum.wav", hum())
