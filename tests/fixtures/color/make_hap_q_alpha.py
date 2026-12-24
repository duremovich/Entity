"""Writes hap_q.mov and hap_q_alpha_{opaque,clear,left}.mov next to this file,
and hap_unreadable.mov: plain Hap that opens, with frames nothing can decode.

FFmpeg can read Hap Q Alpha (HapM) but not write it, so the packets are made by
hand: ten 64x64 frames of white; alpha 1, 0, or 1 in the left half only. FFmpeg
(any build, it only has to write an MJPEG .mov) supplies the container.
"""
import pathlib
import struct
import subprocess
import tempfile

SIZE, FRAMES = 64, 10
BLOCKS = SIZE // 4
CONTAINERS = {b"moov", b"trak", b"mdia", b"minf", b"stbl"}


def section(kind, data):
    return struct.pack("<I", len(data))[:3] + bytes([kind]) + data


def packet(alpha):
    # BC3: Y in the alpha half; Co and Cg at their middle (16/31, 32/63), scale 1.
    luma = bytes([255, 255]) + bytes(6)
    chroma = struct.pack("<HHI", 16 << 11 | 32 << 5, 16 << 11 | 32 << 5, 0)
    colour = section(0xAF, (luma + chroma) * BLOCKS * BLOCKS)
    if alpha is None:
        return colour
    row = b"".join(bytes([255 * alpha(x)] * 2) + bytes(6) for x in range(BLOCKS))
    return section(0x0D, colour + section(0xA1, row * BLOCKS))


def atoms(data):
    at = 0
    while at < len(data):
        size, kind = struct.unpack(">I4s", data[at:at + 8])
        yield kind, data[at + 8:at + size]
        at += size


def atom(kind, body):
    return struct.pack(">I4s", len(body) + 8, kind) + body


def rewrite(kind, body, tag, size, first):
    if kind in CONTAINERS:
        body = b"".join(rewrite(k, b, tag, size, first) for k, b in atoms(body))
    elif kind == b"stsd":
        body = body[:12] + tag + body[16:]
    elif kind == b"stsz":
        body = struct.pack(">III", 0, size, FRAMES)
    elif kind == b"stsc":
        body = struct.pack(">IIIII", 0, 1, 1, 1, 1)
    elif kind == b"stco":
        body = struct.pack(">II", 0, FRAMES) + b"".join(
            struct.pack(">I", first + i * size) for i in range(FRAMES))
    return atom(kind, body)


def main():
    here = pathlib.Path(__file__).parent
    with tempfile.TemporaryDirectory() as tmp:
        source = pathlib.Path(tmp) / "source.mov"
        subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i",
                        f"color=white:s={SIZE}x{SIZE}:r=30", "-frames:v", str(FRAMES),
                        "-c:v", "mjpeg", str(source)], check=True)
        parts = dict(atoms(source.read_bytes()))
    for name, tag, data in (
            ("hap_q", b"HapY", packet(None)),
            ("hap_q_alpha_opaque", b"HapM", packet(lambda x: 1)),
            ("hap_q_alpha_clear", b"HapM", packet(lambda x: 0)),
            ("hap_q_alpha_left", b"HapM", packet(lambda x: int(x < BLOCKS // 2))),
            ("hap_unreadable", b"Hap1", bytes([255]) * 64)):
        head = atom(b"ftyp", parts[b"ftyp"])
        (here / f"{name}.mov").write_bytes(
            head + atom(b"mdat", data * FRAMES) +
            rewrite(b"moov", parts[b"moov"], tag, len(data), len(head) + 8))


if __name__ == "__main__":
    main()
