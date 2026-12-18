"""Independent offline oracle for installed example checks; no KEEL DSP processing.

Dense causal FIR filtering, explicit zero stuffing/decimation, and caller-supplied
transfer/integral functions. It intentionally uses a different summation order from
the polyphase float implementation; the SDK test compares with a numeric tolerance.
"""

import math
import struct


def f32(value):
    return struct.unpack("<f", struct.pack("<f", value))[0]


def prototype():
    def i0(x):
        return sum((x / 2) ** (2 * k) / math.factorial(k) ** 2 for k in range(60))

    taps = []
    for index in range(63):
        offset = index - 31
        if offset == 0:
            taps.append(0.5)
        elif offset % 2 == 0:
            taps.append(0.0)
        else:
            window = i0(9 * math.sqrt(1 - (offset / 31) ** 2)) / i0(9)
            taps.append(math.sin(math.pi * offset / 2) / (math.pi * offset) * window)
    scale = 0.5 / sum(tap for i, tap in enumerate(taps) if i != 31)
    return [0.5 if i == 31 else f32(f32(tap) * scale) for i, tap in enumerate(taps)]


def render(inputs, channels, factor, drive, value, average, adaa):
    taps = [(i, h) for i, h in enumerate(prototype()) if h != 0]

    def fir(signal):
        return [f32(sum(h * signal[i - j] for j, h in taps if j <= i)) for i in range(len(signal))]

    output = [0.0] * len(inputs)
    for channel in range(channels):
        signal = list(inputs[channel::channels])
        rate = 1
        while rate < factor:
            stuffed = [0.0] * (len(signal) * 2)
            stuffed[::2] = [2 * x for x in signal]
            signal = fir(stuffed)
            rate *= 2
        previous = 0.0
        for i, sample in enumerate(signal):
            x = sample * drive
            signal[i] = f32(average(previous, x) if adaa else value(x))
            previous = x
        if factor == 4:
            signal = [0.0, 0.0] + signal[:-2]
        while rate > 1:
            signal = fir(signal)[::2]
            rate //= 2
        output[channel::channels] = signal
    return output
