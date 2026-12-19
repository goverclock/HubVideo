"""Extend the pinned NXMP 0.9.3 font ranges for Hub's Chinese text."""
from hashlib import sha256
from pathlib import Path
import struct

FONT_TABLE = 0x1784990
FONT_PAIRS = 4348
FONT_TABLE_SHA = "b5a5c451dac37f102b367356ec44cf4fc3488406b11269a5b2dbd3f19e65d59c"
LAYOUT = struct.Struct("<" + "H" * (2 * (FONT_PAIRS + 1)))


def original_ranges(nro):
    data = nro[FONT_TABLE:FONT_TABLE + LAYOUT.size]
    if sha256(data).hexdigest() != FONT_TABLE_SHA:
        raise ValueError("NXMP v0.9.3 font ranges do not match")
    points = LAYOUT.unpack(data)
    return list(zip(points[:-2:2], points[1:-2:2]))


def chinese_codepoints(text):
    return {ord(c) for c in text if 0x3400 <= ord(c) <= 0x9FFF}


def ranges_for(points):
    ranges = []
    for codepoint in sorted(points):
        if ranges and ranges[-1][1] + 1 == codepoint:
            ranges[-1][1] = codepoint
        else:
            ranges.append([codepoint, codepoint])
    return ranges


def with_chinese_fonts(nro, translation, library):
    source = original_ranges(nro)
    original = {x for a, b in source for x in range(a, b + 1)}
    text = chinese_codepoints(translation)
    for file in Path(library).rglob("*"):
        text.update(chinese_codepoints(file.name))
    ranges = ranges_for(original | text)
    # Merge the smallest gaps only inside CJK. This fits the fixed table
    # without enlarging the binary or asking ImGui to bake the full CJK block.
    while len(ranges) > FONT_PAIRS:
        options = [(b[0] - a[1], i) for i, (a, b) in enumerate(zip(ranges, ranges[1:]))
                   if 0x3400 <= a[1] < b[0] <= 0x9FFF]
        gap, i = min(options)
        if gap > 4:
            raise ValueError("Chinese font additions would exceed the safe atlas budget")
        ranges[i][1] = ranges[i + 1][1]
        del ranges[i + 1]
    flat = [point for bounds in ranges for point in bounds]
    new = LAYOUT.pack(*(flat + [0] * (2 * (FONT_PAIRS + 1) - len(flat))))
    data = bytearray(nro)
    data[FONT_TABLE:FONT_TABLE + LAYOUT.size] = new
    print(f"Font table covers {len(text)} Chinese UI and library characters; {len(text - original)} added.")
    return bytes(data)
