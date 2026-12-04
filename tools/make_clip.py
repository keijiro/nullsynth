#!/usr/bin/env python3
"""Converts a WAV file into the clip that NullSynth plays by default.

Usage:
  make_clip.py INPUT.wav [-o OUTPUT.qoa] [--reference REF.wav]

The clip is stored as QOA, the "Quite OK Audio" format (https://qoaformat.org):
16-bit samples coded with 3.2 bits each, a fifth of the size of 16-bit PCM.
The output defaults to data/default_clip.qoa, which the next build embeds.
The device plays the clip at both stream rates: at the other rate it is
resampled on the device.

The input must be an uncompressed WAV file (8/16/24/32-bit integer or
32/64-bit float) with 1 or 2 channels at 44100 or 48000 Hz. Convert anything
else with ffmpeg first, for example:

  ffmpeg -i input.flac -ar 48000 -c:a pcm_s24le input.wav

--reference writes the decoded clip as a 16-bit WAV file: exactly the samples
the device sends.

Only the Python standard library is used.
"""

import argparse
import array
import math
import os
import struct
import sys
import wave

SAMPLE_RATES = (44100, 48000)

# Room for the clip on a board with 2 MB of flash: the rest of the firmware
# takes about 80 KB; a margin is left for it to grow
FLASH_2MB_CLIP_MAX = 2 * 1024 * 1024 - 128 * 1024

# QOA constants and tables (see qoa.h of the reference implementation)
SLICE_LEN = 20
SLICES_PER_FRAME = 256
FRAME_LEN = SLICE_LEN * SLICES_PER_FRAME

QUANT_TAB = [7, 7, 7, 5, 5, 3, 3, 1, 0, 0, 2, 2, 4, 4, 6, 6, 6]  # residual -8..8 -> index
SF_TAB = [int(math.floor((s + 1) ** 2.75 + 0.5)) for s in range(16)]
RECIP_TAB = [((1 << 16) + sf - 1) // sf for sf in SF_TAB]
DEQUANT_TAB = [
    [int(math.copysign(math.floor(abs(sf * q) + 0.5), q)) for q in (0.75, -0.75, 2.5, -2.5, 4.5, -4.5, 7, -7)]
    for sf in SF_TAB
]

INF = 1 << 62


def s16(v):
    return ((v + 0x8000) & 0xffff) - 0x8000


def wrap32(v):
    return ((v + 0x80000000) & 0xffffffff) - 0x80000000


#----------------------------------------------------------------------------
# WAV input
#----------------------------------------------------------------------------

def read_wav(path):
    """Returns (rate, description, channels) with each channel as an array of
    16-bit samples."""
    with open(path, "rb") as f:
        data = f.read()
    if data[0:4] != b"RIFF" or data[8:12] != b"WAVE":
        sys.exit("error: %s is not a WAV file" % path)

    fmt = pcm = None
    pos = 12
    while pos + 8 <= len(data):
        cid = data[pos:pos + 4]
        size = struct.unpack_from("<I", data, pos + 4)[0]
        if cid == b"fmt ":
            fmt = data[pos + 8:pos + 8 + size]
        elif cid == b"data":
            pcm = data[pos + 8:pos + 8 + size]  # a truncated chunk is cut short here
        pos += 8 + size + (size & 1)
    if fmt is None or pcm is None:
        sys.exit("error: %s has no fmt or data chunk" % path)

    tag, channels, rate, _, block_align, bits = struct.unpack_from("<HHIIHH", fmt)
    if tag == 0xfffe and len(fmt) >= 26:  # WAVE_FORMAT_EXTENSIBLE: the subformat GUID starts with the tag
        tag = struct.unpack_from("<H", fmt, 24)[0]
    if channels not in (1, 2):
        sys.exit("error: %d channels; NullSynth takes 1 or 2" % channels)
    if rate not in SAMPLE_RATES:
        sys.exit("error: %d Hz; NullSynth takes 44100 or 48000 Hz. Resample first, e.g.\n"
                 "  ffmpeg -i %s -ar 48000 -c:a pcm_s24le out.wav" % (rate, path))

    n = len(pcm) // block_align
    pcm = pcm[:n * block_align]
    if tag == 1 and bits == 8:
        desc = "8-bit integer"
        samples = [(b - 128) << 8 for b in pcm]
    elif tag == 1 and bits == 16:
        desc = "16-bit integer"
        samples = native(array.array("h", pcm))
    elif tag == 1 and bits == 24:
        desc = "24-bit integer"
        wide = bytearray(4 * n * channels)  # 24-bit samples in the top bytes of 32-bit words
        wide[1::4] = pcm[0::3]
        wide[2::4] = pcm[1::3]
        wide[3::4] = pcm[2::3]
        samples = [min((v + 0x8000) >> 16, 32767) for v in native(array.array("i", bytes(wide)))]
    elif tag == 1 and bits == 32:
        desc = "32-bit integer"
        samples = [min((v + 0x8000) >> 16, 32767) for v in native(array.array("i", pcm))]
    elif tag == 3 and bits in (32, 64):
        desc = "%d-bit float" % bits
        samples = [max(-32768, min(32767, int(math.floor(x * 32768 + 0.5))))
                   for x in native(array.array("f" if bits == 32 else "d", pcm))]
    else:
        sys.exit("error: unsupported WAV encoding (format tag %d, %d bits)" % (tag, bits))
    if n == 0:
        sys.exit("error: %s holds no samples" % path)

    return rate, desc, [array.array("h", samples[c::channels]) for c in range(channels)]


def native(a):
    if sys.byteorder != "little":
        a.byteswap()
    return a


#----------------------------------------------------------------------------
# QOA encoder
#----------------------------------------------------------------------------

def default_state():
    # history[4] then weights[4]; the reference encoder's initial weights
    return [0, 0, 0, 0, 0, 0, -(1 << 13), 1 << 14]


def encode_slice(x, state, prev_sf):
    """Codes the samples x (one channel, at most 20) from the LMS state.
    Tries every scale factor, starting with the previous slice's, and keeps
    the one with the least error. Returns (scale factor, slice bits, new
    state, reconstructed samples). The reconstruction is the same integer
    arithmetic as the decoders (src/tape.c and decode() below)."""
    best_rank = INF
    best = None
    for i in range(16):
        sf = (i + prev_sf) & 15
        recip = RECIP_TAB[sf]
        dq = DEQUANT_TAB[sf]
        h0, h1, h2, h3, w0, w1, w2, w3 = state
        rank = 0
        bits = sf
        rec_out = []
        for s in x:
            p = w0 * h0 + w1 * h1 + w2 * h2 + w3 * h3
            if not -0x80000000 <= p <= 0x7fffffff:
                p = wrap32(p)  # the decoders compute this sum in 32 bits
            p >>= 13
            r = s - p
            q = (r * recip + 32768) >> 16
            if r > 0:
                q = 1 if q < 1 else (8 if q > 8 else q)
            elif r < 0:
                q = -1 if q > -1 else (-8 if q < -8 else q)
            else:
                q = 0
            qi = QUANT_TAB[q + 8]
            d = dq[qi]
            rec = p + d
            if rec > 32767:
                rec = 32767
            elif rec < -32768:
                rec = -32768
            e = s - rec
            # Penalty for large weights, as in the reference encoder: keeps
            # the predictor from running away (pops and clicks)
            wp = ((w0 * w0 + w1 * w1 + w2 * w2 + w3 * w3) >> 18) - 0x8ff
            rank += e * e + (wp * wp if wp > 0 else 0)
            if rank > best_rank:
                break
            delta = d >> 4
            w0 += -delta if h0 < 0 else delta
            w1 += -delta if h1 < 0 else delta
            w2 += -delta if h2 < 0 else delta
            w3 += -delta if h3 < 0 else delta
            h0, h1, h2, h3 = h1, h2, h3, rec
            bits = (bits << 3) | qi
            rec_out.append(rec)
        else:
            if rank < best_rank:
                best_rank = rank
                best = (sf, bits, [h0, h1, h2, h3, w0, w1, w2, w3], rec_out)
    return best


def encode(chans, rate, init, limit=None):
    """Encodes the channels starting from the LMS states init. Returns the
    QOA file and the reconstructed channels. With limit, stops after that
    many samples (for trials; the file is then incomplete)."""
    channels = len(chans)
    total = len(chans[0])
    n = total if limit is None else min(limit, total)
    states = [list(s) for s in init]
    prev_sf = [0] * channels
    out = bytearray(b"qoaf" + struct.pack(">I", total))
    recon = [array.array("h", bytes(2 * n)) for _ in range(channels)]

    for fstart in range(0, n, FRAME_LEN):
        flen = min(FRAME_LEN, n - fstart)
        slices = (flen + SLICE_LEN - 1) // SLICE_LEN
        fsize = 8 + 16 * channels + 8 * slices * channels
        out += struct.pack(">Q", (channels << 56) | (rate << 32) | (flen << 16) | fsize)
        for c in range(channels):
            st = states[c]
            # The frame header stores the state in 16 bits. Weights can grow
            # past that (rarely); clamp them, and continue from what the
            # decoder will read.
            st[4:] = [max(-32768, min(32767, w)) for w in st[4:]]
            hist = wts = 0
            for i in range(4):
                hist = (hist << 16) | (st[i] & 0xffff)
                wts = (wts << 16) | (st[4 + i] & 0xffff)
            out += struct.pack(">QQ", hist, wts)

        for sstart in range(fstart, fstart + flen, SLICE_LEN):
            slen = min(SLICE_LEN, fstart + flen - sstart)
            for c in range(channels):
                sf, bits, states[c], rec = encode_slice(chans[c][sstart:sstart + slen], states[c], prev_sf[c])
                prev_sf[c] = sf
                out += struct.pack(">Q", bits << ((SLICE_LEN - slen) * 3))
                recon[c][sstart:sstart + slen] = array.array("h", rec)

    return bytes(out), recon


def primed_state(chans):
    """The LMS state after coding the last frame's worth of the clip, so that
    the predictor starts out as if it had just played the end of the clip."""
    n = len(chans[0])
    start = n - min(n, FRAME_LEN) // SLICE_LEN * SLICE_LEN  # the last slice ends at the last sample
    states = [default_state() for _ in chans]
    prev_sf = [0] * len(chans)
    for s in range(start, n, SLICE_LEN):
        for c, ch in enumerate(chans):
            prev_sf[c], _, states[c], _ = encode_slice(ch[s:s + SLICE_LEN], states[c], prev_sf[c])
    return states


def squared_error(chans, recon):
    return sum((a - b) * (a - b) for ch, rc in zip(chans, recon) for a, b in zip(ch, rc))


#----------------------------------------------------------------------------
# QOA decoder (an independent check of the encoder's output)
#----------------------------------------------------------------------------

def decode(data):
    if data[0:4] != b"qoaf":
        raise ValueError("not a QOA file")
    total = struct.unpack_from(">I", data, 4)[0]
    out = None
    pos = 0
    p = 8
    while p < len(data):
        header = struct.unpack_from(">Q", data, p)[0]
        p += 8
        channels = header >> 56
        fsamples = (header >> 16) & 0xffff
        if out is None:
            out = [array.array("h", bytes(2 * total)) for _ in range(channels)]
        lms = []
        for c in range(channels):
            hist, wts = struct.unpack_from(">QQ", data, p)
            p += 16
            lms.append([s16(hist >> (48 - 16 * i)) for i in range(4)] + [s16(wts >> (48 - 16 * i)) for i in range(4)])
        for sstart in range(0, fsamples, SLICE_LEN):
            for c in range(channels):
                bits = struct.unpack_from(">Q", data, p)[0]
                p += 8
                dq = DEQUANT_TAB[bits >> 60]
                h0, h1, h2, h3, w0, w1, w2, w3 = lms[c]
                dst = out[c]
                for i in range(min(SLICE_LEN, fsamples - sstart)):
                    pred = wrap32(w0 * h0 + w1 * h1 + w2 * h2 + w3 * h3) >> 13
                    d = dq[(bits >> (57 - 3 * i)) & 7]
                    s = max(-32768, min(32767, pred + d))
                    dst[pos + sstart + i] = s
                    delta = d >> 4
                    w0 += -delta if h0 < 0 else delta
                    w1 += -delta if h1 < 0 else delta
                    w2 += -delta if h2 < 0 else delta
                    w3 += -delta if h3 < 0 else delta
                    h0, h1, h2, h3 = h1, h2, h3, s
                lms[c] = [h0, h1, h2, h3, w0, w1, w2, w3]
        pos += fsamples
    if pos != total:
        raise ValueError("frame lengths add up to %d samples, header says %d" % (pos, total))
    return out


#----------------------------------------------------------------------------
# Main
#----------------------------------------------------------------------------

def seam_warning(chans):
    """Warns when the clip's end does not run into its start: the step from
    the last sample to the first is larger than 99.9 % of the steps between
    neighbouring samples inside the clip."""
    for c, ch in enumerate(chans):
        if len(ch) < 2:
            return None
        steps = sorted(abs(ch[i + 1] - ch[i]) for i in range(len(ch) - 1))
        typical = steps[int(len(steps) * 0.999)]
        seam = abs(ch[0] - ch[-1])
        if seam > typical:
            return ("the clip ends at %d and starts at %d (channel %d), a step larger than 99.9 %% "
                    "of those inside the clip (%d). It will click where it loops."
                    % (ch[-1], ch[0], c + 1, typical))
    return None


def write_wav(path, rate, chans):
    inter = array.array("h", bytes(2 * len(chans[0]) * len(chans)))
    for c, ch in enumerate(chans):
        inter[c::len(chans)] = ch
    with wave.open(path, "wb") as w:
        w.setnchannels(len(chans))
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(native(inter).tobytes())


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    ap = argparse.ArgumentParser(description="Converts a WAV file into a NullSynth clip (QOA).")
    ap.add_argument("input", help="WAV file, 1 or 2 channels, 44100 or 48000 Hz")
    ap.add_argument("-o", "--output", default=os.path.join(root, "data", "default_clip.qoa"),
                    help="QOA file to write (default: data/default_clip.qoa)")
    ap.add_argument("--reference", metavar="WAV", help="also write the decoded clip as a 16-bit WAV file")
    args = ap.parse_args()

    rate, desc, chans = read_wav(args.input)
    n = len(chans[0])
    print("input   %s: %d frames (%.3f s), %d Hz, %d ch, %s"
          % (args.input, n, n / rate, rate, len(chans), desc))

    # Start the predictor either from the reference encoder's default state
    # or primed with the end of the clip, whichever codes the samples right
    # after the loop point better. Priming avoids a burst of noise at the
    # start of a clip that loops seamlessly; the default state is better for
    # a clip that starts from silence. Only the first few slices are
    # compared: later on, both have adapted to the signal.
    candidates = [("default", [default_state() for _ in chans]), ("primed", primed_state(chans))]
    trial = min(n, 4 * SLICE_LEN)
    trial_errors = [squared_error([ch[:trial] for ch in chans], encode(chans, rate, init, trial)[1])
                    for _, init in candidates]
    choice = 0 if trial_errors[0] <= trial_errors[1] else 1

    data, recon = encode(chans, rate, candidates[choice][1])
    if decode(data) != recon:
        sys.exit("internal error: the decoded clip differs from the encoder's reconstruction")

    signal = sum(v * v for ch in chans for v in ch)
    error = squared_error(chans, recon)
    snr = "inf" if error == 0 else "%.1f" % (10 * math.log10(signal / error) if signal else -math.inf)

    os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
    with open(args.output, "wb") as f:
        f.write(data)
    print("output  %s: %d bytes (%.0f kbit/s, %.1f %% of 16-bit PCM)"
          % (args.output, len(data), len(data) * 8 * rate / n / 1000, 100.0 * len(data) / (2 * n * len(chans))))
    print("quality SNR %s dB" % snr)
    print("loop    predictor starts from the %s state" % candidates[choice][0])

    if args.reference:
        write_wav(args.reference, rate, recon)
        print("ref     %s" % args.reference)

    warning = seam_warning(chans)
    if warning:
        print("warning: " + warning)
    if len(data) > FLASH_2MB_CLIP_MAX:
        print("warning: %d bytes do not fit next to the firmware in 2 MB of flash (about %d bytes do);"
              " on such a board the build fails with \"region `FLASH' overflowed\""
              % (len(data), FLASH_2MB_CLIP_MAX))


if __name__ == "__main__":
    main()
