#!/usr/bin/env python3
"""
pack_wad.py - fit a Doom IWAD into the ESP32-S3 flash partition.

    python3 tools/pack_wad.py freedoom1.wad                # -> wad/packed.bin
    python3 tools/pack_wad.py doom1.wad -o wad/packed.bin
    python3 tools/pack_wad.py freedoom1.wad --episodes 1   # keep only episode 1

What it does:
  * Empties sound effects and music (the board has no speaker). The lumps stay
    in the directory with length 0, because the engine looks music up by name.
  * Optionally keeps only some episodes (--episodes), and then replaces wall
    patches that no remaining texture uses with tiny blank patches. Demos that
    play a removed map are replaced by one that plays a kept map.
  * Aligns every lump to 4 bytes (the engine reads 16/32-bit values straight
    from the memory-mapped flash; Xtensa faults on unaligned 32-bit loads).
  * Writes a 64-byte header (magic, length, original file name) in front of the
    WAD so the firmware knows what it is and what to call it.

By default --episodes is "auto": every episode is kept if it fits, otherwise
episodes are dropped from the end until it fits.

Works on any IWAD you are allowed to use: Freedoom (BSD licence), the
shareware doom1.wad, or your own copy of doom.wad / doom2.wad.
"""
import argparse
import os
import re
import struct
import sys

MAGIC = b"ESRDOOM1"
HEADER_SIZE = 64
DEFAULT_MAX = 0xCF0000  # wad partition size in partitions.csv

MAP_LUMPS = {"THINGS", "LINEDEFS", "SIDEDEFS", "VERTEXES", "SEGS", "SSECTORS", "NODES",
             "SECTORS", "REJECT", "BLOCKMAP", "BEHAVIOR"}

# Vanilla animated wall textures (p_spec.c animdefs): first and last frame.
# A range is kept whole if any texture inside it is used.
ANIM_TEXTURES = [("BLODGR1", "BLODGR4"), ("SLADRIP1", "SLADRIP3"), ("BLODRIP1", "BLODRIP4"),
                 ("FIREWALA", "FIREWALL"), ("GSTFONT1", "GSTFONT3"), ("FIRELAVA", "FIRELAV3"),
                 ("FIREMAG1", "FIREMAG3"), ("FIREBLU1", "FIREBLU2"), ("ROCKRED1", "ROCKRED3"),
                 ("BFALL1", "BFALL4"), ("SFALL1", "SFALL4"), ("WFALL1", "WFALL4"),
                 ("DBRAIN1", "DBRAIN4")]

# Vanilla switch pairs (p_switch.c alphSwitchList). The engine looks up both
# names of every pair for the episodes it has, so all of them are kept.
SWITCHES = ["SW1BRCOM", "SW2BRCOM", "SW1BRN1", "SW2BRN1", "SW1BRN2", "SW2BRN2", "SW1BRNGN",
            "SW2BRNGN", "SW1BROWN", "SW2BROWN", "SW1COMM", "SW2COMM", "SW1COMP", "SW2COMP",
            "SW1DIRT", "SW2DIRT", "SW1EXIT", "SW2EXIT", "SW1GRAY", "SW2GRAY", "SW1GRAY1",
            "SW2GRAY1", "SW1METAL", "SW2METAL", "SW1PIPE", "SW2PIPE", "SW1SLAD", "SW2SLAD",
            "SW1STARG", "SW2STARG", "SW1STON1", "SW2STON1", "SW1STON2", "SW2STON2", "SW1STONE",
            "SW2STONE", "SW1STRTN", "SW2STRTN", "SW1BLUE", "SW2BLUE", "SW1CMT", "SW2CMT",
            "SW1GARG", "SW2GARG", "SW1GSTON", "SW2GSTON", "SW1HOT", "SW2HOT", "SW1LION",
            "SW2LION", "SW1SATYR", "SW2SATYR", "SW1SKIN", "SW2SKIN", "SW1VINE", "SW2VINE",
            "SW1WOOD", "SW2WOOD", "SW1PANEL", "SW2PANEL", "SW1ROCK", "SW2ROCK", "SW1MET2",
            "SW2MET2", "SW1WDMET", "SW2WDMET", "SW1BRIK", "SW2BRIK", "SW1MOD1", "SW2MOD1",
            "SW1ZIM", "SW2ZIM", "SW1STON6", "SW2STON6", "SW1TEK", "SW2TEK", "SW1MARB",
            "SW2MARB", "SW1SKULL", "SW2SKULL"]


def name8(raw):
    return raw.split(b"\0", 1)[0].decode("latin1").upper()


def read_wad(path):
    data = open(path, "rb").read()
    kind, count, diroff = struct.unpack_from("<4sii", data, 0)
    if kind not in (b"IWAD", b"PWAD"):
        sys.exit(f"{path}: not a WAD file")
    lumps = []
    for i in range(count):
        pos, size, raw = struct.unpack_from("<ii8s", data, diroff + 16 * i)
        lumps.append([name8(raw), data[pos:pos + size]])
    return kind, lumps


def map_groups(lumps):
    """{map name: (marker index, end index)} for ExMy / MAPxx maps."""
    groups = {}
    i = 0
    while i < len(lumps):
        name = lumps[i][0]
        if re.fullmatch(r"E\dM\d|MAP\d\d", name):
            j = i + 1
            while j < len(lumps) and lumps[j][0] in MAP_LUMPS:
                j += 1
            groups[name] = (i, j)
            i = j
        else:
            i += 1
    return groups


def parse_textures(lump):
    """[(texture name, [patch indices])] from a TEXTURE1/2 lump."""
    out = []
    (count,) = struct.unpack_from("<i", lump, 0)
    for k in range(count):
        (off,) = struct.unpack_from("<i", lump, 4 + 4 * k)
        tname = name8(lump[off:off + 8])
        (patchcount,) = struct.unpack_from("<h", lump, off + 20)
        patches = [struct.unpack_from("<hhh", lump, off + 22 + 10 * p)[2] for p in range(patchcount)]
        out.append((tname, patches))
    return out


def blank_patch(old):
    """Same width/height/offsets, every column empty (just the 0xFF end marker)."""
    if len(old) < 8:
        return old
    w, h, lo, to = struct.unpack_from("<hhhh", old, 0)
    if w <= 0 or w > 4096:
        return old
    head = struct.pack("<hhhh", w, h, lo, to)
    start = 8 + 4 * w
    cols = struct.pack(f"<{w}i", *[start + c for c in range(w)])
    return head + cols + b"\xff" * w


def episode_of(map_name):
    if map_name.startswith("MAP"):
        return None
    return int(map_name[1])


def build(lumps, keep_episodes, verbose):
    lumps = [list(l) for l in lumps]
    stats = {}

    # 1. Silence: empty sound effects and music, keep their names.
    in_marker = None
    for l in lumps:
        n = l[0]
        if n.endswith("_START"):
            in_marker = n
        elif n.endswith("_END"):
            in_marker = None
        if in_marker is None and (n.startswith("D_") or re.fullmatch(r"D[SP][A-Z0-9_]+", n)):
            stats["audio"] = stats.get("audio", 0) + len(l[1])
            l[1] = b""

    groups = map_groups(lumps)
    removed_maps = set()
    if keep_episodes is not None:
        removed_maps = {m for m in groups if episode_of(m) not in (None,) and episode_of(m) not in keep_episodes}

    if removed_maps:
        # 2. Drop the maps.
        drop = set()
        for m in removed_maps:
            a, b = groups[m]
            drop.update(range(a, b))
            stats["maps"] = stats.get("maps", 0) + sum(len(lumps[i][1]) for i in range(a, b))
        kept_maps = sorted(set(groups) - removed_maps)

        # 3. Demos of removed maps -> a demo of a kept map.
        demos = {i: l for i, l in enumerate(lumps) if re.fullmatch(r"DEMO\d", l[0])}

        def demo_map(d):
            if len(d) < 4:
                return None
            if d[0] >= 104:  # v1.4+ header: version, skill, episode, map
                ep, mp = d[2], d[3]
            else:            # old header: skill, episode, map
                ep, mp = d[1], d[2]
            return f"E{ep}M{mp}" if ep else f"MAP{mp:02d}"

        good = next((l[1] for l in demos.values() if demo_map(l[1]) in kept_maps), None)
        for i, l in demos.items():
            if demo_map(l[1]) in removed_maps:
                if good is None:
                    sys.exit("no demo plays a kept map; keep more episodes")
                l[1] = good

        # 4. Wall patches no kept texture uses -> blank patches.
        used_tex = {"-"}
        for m in kept_maps:
            a, b = groups[m]
            for i in range(a, b):
                if lumps[i][0] == "SIDEDEFS":
                    sd = lumps[i][1]
                    for k in range(0, len(sd) - 29, 30):
                        for f in range(3):
                            used_tex.add(name8(sd[k + 4 + 8 * f:k + 12 + 8 * f]))
        used_tex.update(SWITCHES)
        tex_lists = [parse_textures(l[1]) for l in lumps if l[0] in ("TEXTURE1", "TEXTURE2")]
        all_tex = [t for lst in tex_lists for t in lst]
        order = [t[0] for t in all_tex]
        for first, last in ANIM_TEXTURES:
            if first in order and last in order:
                a, b = order.index(first), order.index(last)
                rng = order[min(a, b):max(a, b) + 1]
                if used_tex & set(rng):
                    used_tex.update(rng)
        used_tex.update(t for t in order if t.startswith("SKY"))
        pnames_lump = next(l[1] for l in lumps if l[0] == "PNAMES")
        (np_,) = struct.unpack_from("<i", pnames_lump, 0)
        pnames = [name8(pnames_lump[4 + 8 * k:12 + 8 * k]) for k in range(np_)]
        used_patches = set()
        for tname, patches in all_tex:
            if tname in used_tex:
                used_patches.update(pnames[p] for p in patches if 0 <= p < len(pnames))
        in_patches = False
        for l in lumps:
            if l[0] in ("P_START", "PP_START"):
                in_patches = True
            elif l[0] in ("P_END", "PP_END"):
                in_patches = False
            elif in_patches and l[1] and l[0] not in used_patches and not l[0].endswith(("_START", "_END")):
                blank = blank_patch(l[1])
                stats["patches"] = stats.get("patches", 0) + len(l[1]) - len(blank)
                l[1] = blank
        lumps = [l for i, l in enumerate(lumps) if i not in drop]

    if verbose:
        for k, v in stats.items():
            print(f"  removed {k:8s} {v / 1e6:6.2f} MB")
    return lumps, removed_maps


def serialize(kind, lumps):
    body = bytearray(b"\0" * 12)
    dirent = []
    cache = {}
    for n, d in lumps:
        if not d:
            dirent.append((0, 0, n))
            continue
        key = hash(d)
        hit = cache.get(key)
        if hit is not None and body[hit:hit + len(d)] == d:  # identical lump (e.g. copied demo)
            dirent.append((hit, len(d), n))
            continue
        while len(body) % 4:
            body += b"\0"
        cache[key] = len(body)
        dirent.append((len(body), len(d), n))
        body += d
    while len(body) % 4:
        body += b"\0"
    diroff = len(body)
    for pos, size, n in dirent:
        body += struct.pack("<ii8s", pos, size, n.encode("latin1"))
    struct.pack_into("<4sii", body, 0, kind, len(lumps), diroff)
    return bytes(body)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("wad", help="input IWAD (freedoom1.wad, doom1.wad, doom.wad, doom2.wad, ...)")
    ap.add_argument("-o", "--output", default=os.path.join(os.path.dirname(__file__), "..", "wad", "packed.bin"))
    ap.add_argument("--episodes", default="auto", help='"auto", "all" or a list such as "1" or "1,2"')
    ap.add_argument("--max-size", type=lambda s: int(s, 0), default=DEFAULT_MAX,
                    help="partition size in bytes (default 0x%X)" % DEFAULT_MAX)
    ap.add_argument("--name", help="IWAD file name the engine sees (default: input file name)")
    args = ap.parse_args()

    kind, lumps = read_wad(args.wad)
    in_size = os.path.getsize(args.wad)
    episodes = sorted({episode_of(m) for m in map_groups(lumps) if episode_of(m)})
    if args.episodes == "all" or not episodes:
        tries = [None]
    elif args.episodes == "auto":
        tries = [None] + [set(episodes[:k]) for k in range(len(episodes) - 1, 0, -1)]
    else:
        tries = [{int(x) for x in args.episodes.split(",")}]

    print(f"{os.path.basename(args.wad)}: {in_size / 1e6:.2f} MB, {len(lumps)} lumps, episodes {episodes or 'MAPxx'}")
    for keep in tries:
        packed, removed = build(lumps, keep, verbose=False)
        wad = serialize(kind, packed)
        if HEADER_SIZE + len(wad) <= args.max_size or keep is tries[-1]:
            break
    build(lumps, keep, verbose=True)
    total = HEADER_SIZE + len(wad)
    label = "all episodes" if keep is None else "episodes " + ",".join(map(str, sorted(keep)))
    print(f"packed ({label}): {total / 1e6:.2f} MB of {args.max_size / 1e6:.2f} MB partition")
    if total > args.max_size:
        sys.exit("does not fit: use --episodes with fewer episodes, or a smaller IWAD")

    name = (args.name or os.path.basename(args.wad)).lower().encode("latin1")
    if len(name) > 31:
        sys.exit("file name too long")
    header = MAGIC + struct.pack("<II", len(wad), HEADER_SIZE) + name.ljust(32, b"\0")
    header = header.ljust(HEADER_SIZE, b"\0")
    os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
    with open(args.output, "wb") as f:
        f.write(header + wad)
    print(f"wrote {os.path.relpath(args.output)}")


if __name__ == "__main__":
    main()
