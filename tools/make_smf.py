#!/usr/bin/env python3
"""Generates data/test_song.mid, the SMF the firmware plays in `midi smf`.

Format 1, 480 ticks per quarter note, 8 bars of 4/4:
  track 0  conductor: name, time signature, GM System On (SysEx),
           120 BPM for bars 1-4 and 150 BPM for bars 5-8
  track 1  lead, channel 1: eighth-note arpeggios, note-offs written as
           note-on velocity 0 with running status, a mod wheel ramp
  track 2  bass, channel 2: quarter-note roots, explicit note-offs
  track 3  drums, channel 10: kick, snare, closed hi-hat

The song is 8 + 6.4 = 14.4 seconds long. Run this script again after
changing it; CMake embeds the .mid file in the firmware.
"""

import os
import struct

PPQ = 480
BAR = 4 * PPQ
BARS = 8
END = BARS * BAR

CHORDS = [  # root note, arpeggio
    (48, [60, 64, 67, 72]),   # C
    (45, [57, 60, 64, 69]),   # Am
    (41, [53, 57, 60, 65]),   # F
    (43, [55, 59, 62, 67]),   # G
] * 2


def vlq(n):
    out = [n & 0x7F]
    n >>= 7
    while n:
        out.insert(0, 0x80 | (n & 0x7F))
        n >>= 7
    return bytes(out)


def track(events, running_status=False):
    """events: (tick, bytes) pairs. Stable sort keeps same-tick order.
    With running_status, a channel message whose status repeats the previous
    one is written without it."""
    events = sorted(events, key=lambda e: e[0])
    out = bytearray()
    now = 0
    status = None
    for tick, data in events:
        out += vlq(tick - now)
        now = tick
        if running_status and data[0] < 0xF0 and data[0] == status:
            out += data[1:]
        else:
            out += data
            status = data[0] if data[0] < 0xF0 else None
    out += vlq(END - now) + b"\xFF\x2F\x00"
    return b"MTrk" + struct.pack(">I", len(out)) + out


def meta(kind, payload):
    return bytes([0xFF, kind]) + vlq(len(payload)) + payload


def tempo(bpm):
    return meta(0x51, struct.pack(">I", round(60_000_000 / bpm))[1:])


def conductor():
    gm_on = bytes([0x7E, 0x7F, 0x09, 0x01, 0xF7])
    return track([
        (0, meta(0x03, b"MIDI Audio Tester")),
        (0, meta(0x58, bytes([4, 2, 24, 8]))),
        (0, bytes([0xF0]) + vlq(len(gm_on)) + gm_on),
        (0, tempo(120)),
        (4 * BAR, tempo(150)),
    ])


def lead():
    ch = 0
    ev = [
        (0, meta(0x03, b"Lead")),
        (0, bytes([0xC0 | ch, 80])),     # square lead
        (0, bytes([0xB0 | ch, 7, 100])),
    ]
    for bar, (_, arp) in enumerate(CHORDS):
        for i in range(8):
            t = bar * BAR + i * PPQ // 2
            note = arp[i % 4] + (12 if i >= 4 else 0)
            ev.append((t, bytes([0x90 | ch, note, 96 if i % 2 == 0 else 72])))
            ev.append((t + PPQ // 2 - 20, bytes([0x90 | ch, note, 0])))
    for i in range(16):  # mod wheel ramp over the last bar
        ev.append((7 * BAR + i * PPQ // 4, bytes([0xB0 | ch, 1, min(127, i * 8)])))
    ev.append((END - 1, bytes([0xB0 | ch, 1, 0])))
    return track(ev, running_status=True)


def bass():
    ch = 1
    ev = [
        (0, meta(0x03, b"Bass")),
        (0, bytes([0xC0 | ch, 33])),     # fingered bass
    ]
    for bar, (root, _) in enumerate(CHORDS):
        for beat in range(4):
            t = bar * BAR + beat * PPQ
            note = root + (12 if beat == 3 else 0)
            ev.append((t, bytes([0x90 | ch, note, 100])))
            ev.append((t + PPQ - 40, bytes([0x80 | ch, note, 64])))
    return track(ev)


def drums():
    ch = 9
    KICK, SNARE, HAT = 36, 38, 42
    ev = [(0, meta(0x03, b"Drums"))]
    for bar in range(BARS):
        for i in range(8):
            t = bar * BAR + i * PPQ // 2
            hits = [HAT]
            if i in (0, 4):
                hits.insert(0, KICK)
            if i in (2, 6):
                hits.insert(0, SNARE)
            for note in hits:
                ev.append((t, bytes([0x99, note, 110 if note != HAT else 70])))
                ev.append((t + 60, bytes([0x89, note, 0])))
    return track(ev)


def main():
    tracks = [conductor(), lead(), bass(), drums()]
    header = b"MThd" + struct.pack(">IHHH", 6, 1, len(tracks), PPQ)
    path = os.path.join(os.path.dirname(__file__), "..", "data", "test_song.mid")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(header + b"".join(tracks))
    print(f"wrote {os.path.normpath(path)}: {os.path.getsize(path)} bytes")


if __name__ == "__main__":
    main()
