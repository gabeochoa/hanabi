#!/usr/bin/env python3
import binascii
import math
import struct
import zlib
from pathlib import Path

HERE = Path(__file__).parent
WIDTH = 640
HEIGHT = 400


def chunk(kind: bytes, data: bytes) -> bytes:
    checksum = binascii.crc32(kind + data) & 0xFFFFFFFF
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", checksum)


def bar_height(i: int) -> int:
    return [120, 190, 260, 210, 300, 330, 280][i]


pixels = bytearray()
for y in range(HEIGHT):
    row = bytearray([0])
    for x in range(WIDTH):
        r, g, b = 250, 250, 247
        if y == HEIGHT - 40 or x == 48:
            r, g, b = 60, 60, 60
        col = (x - 64) // 80
        if 0 <= col < 7 and 64 + col * 80 <= x < 64 + col * 80 + 56:
            top = HEIGHT - 40 - bar_height(col)
            if top <= y < HEIGHT - 40:
                r, g, b = (66, 133, 244) if col != 5 else (247, 181, 70)
        if 30 <= y < 34 and 48 <= x < 48 + 300:
            r, g, b = 33, 33, 33
        row.extend((r, g, b, 255))
    pixels.extend(row)

png = b"\x89PNG\r\n\x1a\n"
png += chunk(b"IHDR", struct.pack(">IIBBBBB", WIDTH, HEIGHT, 8, 6, 0, 0, 0))
png += chunk(b"IDAT", zlib.compress(bytes(pixels), 9))
png += chunk(b"IEND", b"")
(HERE / "chart.png").write_bytes(png)

RATE = 8000
SECONDS = 1.5
frames = bytearray()
count = int(RATE * SECONDS)
for i in range(count):
    t = i / RATE
    env = math.sin(math.pi * i / count)
    tone = math.sin(2 * math.pi * (330 + 220 * t) * t)
    frames.extend(struct.pack("<h", int(12000 * env * tone)))
data = bytes(frames)
wav = b"RIFF" + struct.pack("<I", 36 + len(data)) + b"WAVE"
wav += b"fmt " + struct.pack("<IHHIIHH", 16, 1, 1, RATE, RATE * 2, 2, 16)
wav += b"data" + struct.pack("<I", len(data)) + data
(HERE / "clip.wav").write_bytes(wav)

# A real one-page PDF and a real SQLite database, because the exit card's
# signature reading shouldn't be tested against bytes invented to match it.
# demo.mp4 beside them came from:
#   ffmpeg -f lavfi -i color=c=0x202d3a:s=320x180:r=12:d=1 \
#     -c:v libx264 -pix_fmt yuv420p -movflags +faststart demo.mp4
import sqlite3

objs = [
    b"<< /Type /Catalog /Pages 2 0 R >>",
    b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
    b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Contents 4 0 R "
    b"/Resources << /Font << /F1 5 0 R >> >> >>",
    None,
    b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
]
stream = b"BT /F1 18 Tf 72 720 Td (Pricing shadow report) Tj ET"
objs[3] = b"<< /Length %d >>\nstream\n%s\nendstream" % (len(stream), stream)
out = bytearray(b"%PDF-1.4\n")
offsets = []
for i, obj in enumerate(objs, 1):
    offsets.append(len(out))
    out += b"%d 0 obj\n%s\nendobj\n" % (i, obj)
xref = len(out)
out += b"xref\n0 6\n0000000000 65535 f \n"
for offset in offsets:
    out += b"%010d 00000 n \n" % offset
out += b"trailer\n<< /Size 6 /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % xref
(HERE / "paper.pdf").write_bytes(bytes(out))

db = HERE / "shadow.db"
db.unlink(missing_ok=True)
conn = sqlite3.connect(db)
conn.execute("create table shadow (tier text, accounts integer)")
conn.executemany(
    "insert into shadow values (?,?)",
    [("Supporter", 2104), ("Insider", 1928), ("Patron", 780)],
)
conn.commit()
conn.close()
