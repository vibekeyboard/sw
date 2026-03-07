#!/usr/bin/env python3
"""Pack lv_font_conv generated C font files into a custom binary (VKFN) for flash partition.

Binary format:
  File Header (16B): magic "VKFN", version, font_count, reserved
  Per font: Font Entry (32B) + cmap_count * Cmap Entry (20B)
  Then font data sections (bitmap, glyph_dsc, unicode_list, glyph_id_ofs_list)
  with proper alignment for direct mmap pointer access.
"""

import argparse
import re
import struct
import sys
from pathlib import Path

MAGIC = b"VKFN"
VERSION = 1

CMAP_TYPE_MAP = {
    "LV_FONT_FMT_TXT_CMAP_FORMAT0_FULL": 0,
    "LV_FONT_FMT_TXT_CMAP_SPARSE_FULL": 1,
    "LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY": 2,
    "LV_FONT_FMT_TXT_CMAP_SPARSE_TINY": 3,
}

# struct sizes
FILE_HEADER_SIZE = 16
FONT_ENTRY_SIZE = 32
CMAP_ENTRY_SIZE = 20
GLYPH_DSC_SIZE = 16  # LARGE format: u32 + u32 + u16 + u16 + i16 + i16


def align4(offset):
    return (offset + 3) & ~3


def align2(offset):
    return (offset + 1) & ~1


def parse_font_c(path):
    """Parse a lv_font_conv C file and extract all font data."""
    text = Path(path).read_text()

    # 1. Extract glyph_bitmap[] hex bytes
    m = re.search(
        r"const uint8_t glyph_bitmap\[\]\s*=\s*\{(.*?)\};", text, re.DOTALL
    )
    if not m:
        raise ValueError(f"glyph_bitmap[] not found in {path}")
    bitmap_hex = re.findall(r"0x([0-9a-fA-F]+)", m.group(1))
    bitmap_bytes = bytes(int(h, 16) for h in bitmap_hex)

    # 2. Extract glyph_dsc[] entries (LARGE format)
    m = re.search(
        r"const lv_font_fmt_txt_glyph_dsc_t glyph_dsc\[\]\s*=\s*\{(.*?)\};",
        text,
        re.DOTALL,
    )
    if not m:
        raise ValueError(f"glyph_dsc[] not found in {path}")
    glyph_entries = re.findall(
        r"\.bitmap_index\s*=\s*(-?\d+)\s*,\s*"
        r"\.adv_w\s*=\s*(-?\d+)\s*,\s*"
        r"\.box_w\s*=\s*(-?\d+)\s*,\s*"
        r"\.box_h\s*=\s*(-?\d+)\s*,\s*"
        r"\.ofs_x\s*=\s*(-?\d+)\s*,\s*"
        r"\.ofs_y\s*=\s*(-?\d+)",
        m.group(1),
    )
    glyph_dsc = [
        (int(bi), int(aw), int(bw), int(bh), int(ox), int(oy))
        for bi, aw, bw, bh, ox, oy in glyph_entries
    ]

    # 3. Extract unicode_list_N[] (uint16_t) and glyph_id_ofs_list_N[] (uint8_t)
    unicode_lists = {}
    for m2 in re.finditer(
        r"const uint16_t (unicode_list_\d+)\[\]\s*=\s*\{(.*?)\};", text, re.DOTALL
    ):
        name = m2.group(1)
        vals = [int(x, 0) for x in re.findall(r"0x[0-9a-fA-F]+|\d+", m2.group(2))]
        unicode_lists[name] = vals

    glyph_id_ofs_lists = {}
    for m2 in re.finditer(
        r"const uint8_t (glyph_id_ofs_list_\d+)\[\]\s*=\s*\{(.*?)\};", text, re.DOTALL
    ):
        name = m2.group(1)
        vals = [int(x, 0) for x in re.findall(r"\d+", m2.group(2))]
        glyph_id_ofs_lists[name] = vals

    # 4. Extract cmaps[]
    m = re.search(
        r"const lv_font_fmt_txt_cmap_t cmaps\[\]\s*=\s*\{(.*?)\};", text, re.DOTALL
    )
    if not m:
        raise ValueError(f"cmaps[] not found in {path}")
    cmap_blocks = re.findall(r"\{([^}]+)\}", m.group(1))
    cmaps = []
    for block in cmap_blocks:
        range_start = int(re.search(r"\.range_start\s*=\s*(\d+)", block).group(1))
        range_length = int(re.search(r"\.range_length\s*=\s*(\d+)", block).group(1))
        glyph_id_start = int(
            re.search(r"\.glyph_id_start\s*=\s*(\d+)", block).group(1)
        )
        list_length = int(re.search(r"\.list_length\s*=\s*(\d+)", block).group(1))

        ul_match = re.search(r"\.unicode_list\s*=\s*(\w+)", block)
        ul_name = (
            ul_match.group(1)
            if ul_match and ul_match.group(1) != "NULL"
            else None
        )

        gl_match = re.search(r"\.glyph_id_ofs_list\s*=\s*(\w+)", block)
        gl_name = (
            gl_match.group(1)
            if gl_match and gl_match.group(1) != "NULL"
            else None
        )

        type_match = re.search(r"\.type\s*=\s*(LV_FONT_FMT_TXT_CMAP_\w+)", block)
        cmap_type = CMAP_TYPE_MAP[type_match.group(1)]

        cmaps.append(
            {
                "range_start": range_start,
                "range_length": range_length,
                "glyph_id_start": glyph_id_start,
                "list_length": list_length,
                "unicode_list": unicode_lists.get(ul_name) if ul_name else None,
                "glyph_id_ofs_list": glyph_id_ofs_lists.get(gl_name) if gl_name else None,
                "type": cmap_type,
            }
        )

    # 5. Extract font_dsc fields
    m = re.search(r"font_dsc\s*=\s*\{(.*?)\};", text, re.DOTALL)
    if not m:
        raise ValueError(f"font_dsc not found in {path}")
    dsc_text = m.group(1)
    bpp = int(re.search(r"\.bpp\s*=\s*(\d+)", dsc_text).group(1))
    bitmap_format = int(re.search(r"\.bitmap_format\s*=\s*(\d+)", dsc_text).group(1))
    cmap_num = int(re.search(r"\.cmap_num\s*=\s*(\d+)", dsc_text).group(1))
    assert cmap_num == len(cmaps), f"cmap_num mismatch: {cmap_num} vs {len(cmaps)}"

    # 6. Extract lv_font_t fields
    m = re.search(r"const lv_font_t \w+\s*=\s*\{(.*?)\};", text, re.DOTALL)
    if not m:
        raise ValueError(f"lv_font_t not found in {path}")
    font_text = m.group(1)
    line_height = int(re.search(r"\.line_height\s*=\s*(-?\d+)", font_text).group(1))
    base_line = int(re.search(r"\.base_line\s*=\s*(-?\d+)", font_text).group(1))
    underline_position = int(
        re.search(r"\.underline_position\s*=\s*(-?\d+)", font_text).group(1)
    )
    underline_thickness = int(
        re.search(r"\.underline_thickness\s*=\s*(-?\d+)", font_text).group(1)
    )

    return {
        "bitmap": bitmap_bytes,
        "glyph_dsc": glyph_dsc,
        "cmaps": cmaps,
        "bpp": bpp,
        "bitmap_format": bitmap_format,
        "line_height": line_height,
        "base_line": base_line,
        "underline_position": underline_position,
        "underline_thickness": underline_thickness,
    }


def pack_fonts(font_data_list, output_path):
    """Pack multiple font data into a VKFN binary file."""
    font_count = len(font_data_list)

    # Calculate directory size (file header + all font entries + all cmap entries)
    dir_size = FILE_HEADER_SIZE
    for fd in font_data_list:
        dir_size += FONT_ENTRY_SIZE
        dir_size += CMAP_ENTRY_SIZE * len(fd["cmaps"])

    # Data starts after directory, 4-byte aligned
    data_offset = align4(dir_size)

    # First pass: calculate all offsets
    font_offsets = []
    cur = data_offset

    for fd in font_data_list:
        offsets = {}

        # glyph_bitmap (4-byte aligned)
        cur = align4(cur)
        offsets["bitmap_offset"] = cur
        offsets["bitmap_size"] = len(fd["bitmap"])
        cur += len(fd["bitmap"])

        # glyph_dsc (4-byte aligned, 16 bytes each)
        cur = align4(cur)
        offsets["glyph_dsc_offset"] = cur
        offsets["glyph_count"] = len(fd["glyph_dsc"])
        cur += GLYPH_DSC_SIZE * len(fd["glyph_dsc"])

        # Per-cmap sub-arrays
        offsets["cmap_data"] = []
        for cmap in fd["cmaps"]:
            co = {}
            if cmap["unicode_list"] is not None:
                cur = align2(cur)  # uint16_t array needs 2-byte alignment
                co["unicode_list_offset"] = cur
                cur += 2 * len(cmap["unicode_list"])
            else:
                co["unicode_list_offset"] = 0

            if cmap["glyph_id_ofs_list"] is not None:
                co["glyph_id_ofs_list_offset"] = cur  # uint8_t, no alignment needed
                cur += len(cmap["glyph_id_ofs_list"])
            else:
                co["glyph_id_ofs_list_offset"] = 0

            offsets["cmap_data"].append(co)

        font_offsets.append(offsets)

    total_size = cur

    # Second pass: build the binary
    buf = bytearray(total_size)

    # File header (16 bytes)
    struct.pack_into("<4sHH8s", buf, 0, MAGIC, VERSION, font_count, b"\x00" * 8)

    # Font entries and cmap entries
    pos = FILE_HEADER_SIZE
    for i, fd in enumerate(font_data_list):
        fo = font_offsets[i]

        # Font entry (32 bytes)
        struct.pack_into(
            "<IIIIHBBHhhH4s",
            buf,
            pos,
            fo["bitmap_offset"],
            fo["bitmap_size"],
            fo["glyph_dsc_offset"],
            fo["glyph_count"],
            len(fd["cmaps"]),
            fd["bpp"],
            fd["bitmap_format"],
            fd["line_height"],
            fd["base_line"],
            fd["underline_position"],
            fd["underline_thickness"],
            b"\x00" * 4,
        )
        pos += FONT_ENTRY_SIZE

        # Cmap entries (20 bytes each)
        for j, cmap in enumerate(fd["cmaps"]):
            co = fo["cmap_data"][j]
            struct.pack_into(
                "<IHHHBBII",
                buf,
                pos,
                cmap["range_start"],
                cmap["range_length"],
                cmap["glyph_id_start"],
                cmap["list_length"],
                cmap["type"],
                0,  # reserved
                co["unicode_list_offset"],
                co["glyph_id_ofs_list_offset"],
            )
            pos += CMAP_ENTRY_SIZE

    # Write data sections
    for i, fd in enumerate(font_data_list):
        fo = font_offsets[i]

        # glyph_bitmap
        off = fo["bitmap_offset"]
        buf[off : off + len(fd["bitmap"])] = fd["bitmap"]

        # glyph_dsc (16 bytes: u32 bitmap_index, u32 adv_w, u16 box_w, u16 box_h, i16 ofs_x, i16 ofs_y)
        off = fo["glyph_dsc_offset"]
        for bi, aw, bw, bh, ox, oy in fd["glyph_dsc"]:
            struct.pack_into("<IIHHhh", buf, off, bi, aw, bw, bh, ox, oy)
            off += GLYPH_DSC_SIZE

        # Per-cmap sub-arrays
        for j, cmap in enumerate(fd["cmaps"]):
            co = fo["cmap_data"][j]
            if cmap["unicode_list"] is not None:
                off = co["unicode_list_offset"]
                for val in cmap["unicode_list"]:
                    struct.pack_into("<H", buf, off, val)
                    off += 2
            if cmap["glyph_id_ofs_list"] is not None:
                off = co["glyph_id_ofs_list_offset"]
                for val in cmap["glyph_id_ofs_list"]:
                    buf[off] = val
                    off += 1

    Path(output_path).parent.mkdir(parents=True, exist_ok=True)
    Path(output_path).write_bytes(buf)
    print(f"Packed {font_count} font(s) into {output_path}")
    print(f"  Total size: {total_size:,} bytes ({total_size / 1024:.1f} KB)")
    for i, fd in enumerate(font_data_list):
        fo = font_offsets[i]
        print(
            f"  Font {i}: {fd['line_height']}px, {fd['bpp']}bpp, "
            f"{fo['glyph_count']} glyphs, {len(fd['cmaps'])} cmaps, "
            f"bitmap {fo['bitmap_size']:,}B"
        )


def main():
    parser = argparse.ArgumentParser(
        description="Pack LVGL font C files into VKFN binary for flash partition"
    )
    parser.add_argument("inputs", nargs="+", help="Input .c font files from lv_font_conv")
    parser.add_argument("-o", "--output", required=True, help="Output .bin file path")
    args = parser.parse_args()

    fonts = []
    for path in args.inputs:
        print(f"Parsing {path}...")
        fonts.append(parse_font_c(path))

    pack_fonts(fonts, args.output)


if __name__ == "__main__":
    main()
