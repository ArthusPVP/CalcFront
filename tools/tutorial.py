#!/usr/bin/env python3
"""Make the tutorial map CFTUTOR (maps/calc/CFTUTOR.8xv, maps/pc/tutorial.cfm,
maps/preview/tutorial.png): four islands drawn by hand, and the tutorial's
prompts and the help screen's texts.

Same CFM2 layout as tools/mapconv.py. Nation entry 0 is where the player
starts, the others are the bots. The prompts (one per step, NUL-terminated,
\n = new line), then the help texts, sit between the nation table and the
tiles: the game's map loader skips them, the game reads them in place."""
import os
import struct
import subprocess

import numpy as np

from mapconv import CONVBIN, OUT_CALC, OUT_PC, OUT_PREV, label_water, preview, zx0

W, H = 160, 84
SCALE16 = 640
# (centre x, centre y, radius x, radius y)
ISLANDS = [(50, 46, 28, 17),   # home
           (125, 18, 14, 7),   # free island, reached by boat
           (82, 10, 9, 5),     # Norland
           (125, 64, 22, 8)]   # Sudmark
NATIONS = [(30, 46, b"You"), (82, 10, b"Norland"), (125, 64, b"Sudmark")]

PROMPTS = [
    "Welcome! The bar at the bottom shows what\nthe keys y= to graph do. Press y= (Start)\nto found your nation at the cursor.",
    "Land nobody owns is free. Aim the cursor at\nit, next to your land, and press enter to\nattack. To leave: clear, then Quit.",
    "Attacks send a share of your troops, shown\non the y= key. Change it: More, then\nAtk - or Atk +.",
    "Cities raise your troop limit (the tutorial\npays). clear goes back; aim at your land\nand press Build, then City.",
    "Ports bring gold from trade ships. Once your\nland reaches the sea, aim at your coast and\npress Build, then Port.",
    "Boats carry troops across the sea. Aim at\nthe free island in the north-east and press\nBoat.",
    "Allies do not attack you. Aim at Norland,\nthe small island, and press More, Diplo,\nthen Ally. It answers in a few seconds.",
    "Nukes need a missile silo. Aim at your land\nand press Build, More, then Silo. It takes\na few seconds to build.",
    "Once the silo is built, aim at Sudmark's\nland and press Nuke, then Atom.",
    "Own 80% of the land to win: take the free\nland and Sudmark's island (Boat). More >\nSpeed makes the game faster.",
    "You won the tutorial! Continue plays on\nhere; Menu goes back to the title.\nNew game has the real maps. Have fun!",
]

# the help screen's texts (src/main.c help_screen(), which has each row's
# sprite and colour): the 4 page titles, then each row's lead and text
HELP_TITLES = ["Controls", "Grow and win", "Buildings", "Ships, nukes, diplomacy"]
HELP_ROWS = [
    ("<|>|^|v", "Move the cursor (hold: faster)"),
    ("8|4|6|2", "Scroll the map"),
    ("+|-", "Zoom in and out"),
    ("enter", "Attack under the cursor"),
    ("clear", "Back. On the map: the pause\nmenu (resume, help, save, quit)"),
    ("y=|window|zoom|trace|graph", "\nThe actions on the bottom bar,\nwhich change with each menu"),

    ("Start", "Pick free land away from the\nothers and press Start"),
    ("Attack", "Free land first, then weak\nneighbours. More > Atk -/+"),
    ("Boat", "Attacks land across the sea"),
    ("Troops", "Grow fastest near half of your\nmaximum; cities raise it"),
    ("Gold", "Comes in every second, from\ntrade ships and from trains"),
    ("Win", "Own 80% of the land"),

    ("City", "Raises your troop maximum"),
    ("Port", "Sends trade ships: gold"),
    ("Factory", "Rails to cities and ports;\ntrains earn gold at stops"),
    ("Defense post", "Nearby land is costly\nto take"),
    ("Missile silo", "Launches nukes"),
    ("SAM launcher", "Shoots nukes down"),

    ("Boat", "Carries an attack overseas"),
    ("Trade ship", "Gold for both ports"),
    ("Warship", "Sinks boats, steals trade.\nOn it, Ship sends it away"),
    ("Nukes", "Atom, Hydrogen, MIRV:\nfire from a missile silo"),
    ("Diplomacy", "More > Diplo: ally, betray,\ntarget, embargo"),
    ("Info", "More > Info: your nation\nand the leaderboard"),
]


def make_tiles():
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float64)
    rng = np.random.default_rng(23)
    wob = rng.normal(0, 0.05, (H, W))
    land = np.zeros((H, W), bool)
    hill = np.zeros((H, W))
    for cx, cy, rx, ry in ISLANDS:
        d = ((xx - cx) / rx) ** 2 + ((yy - cy) / ry) ** 2 + wob
        land |= d < 1
        hill = np.maximum(hill, 1 - d)
    land[0, :] = land[-1, :] = land[:, 0] = land[:, -1] = False
    terr = np.where(land, 1 + (hill > 0.8) + (hill > 0.93), 0).astype(np.uint8)
    inner = ~land
    inner[0, :] = inner[-1, :] = inner[:, 0] = inner[:, -1] = False
    lab, sizes = label_water(inner)
    comp = np.zeros((H, W), np.uint8)
    comp[lab == 1 + int(np.argmax(sizes[1:]))] = 1  # the one sea; lakes stay 0
    return ((terr << 5) | np.where(land, 0, comp)).astype(np.uint8), land, terr, comp


def pack(comp_flag, blob, nland):
    texts = b"".join(p.encode() + b"\0" for p in PROMPTS + HELP_TITLES + [t for r in HELP_ROWS for t in r])
    hdr = 4 + 16 + 2 + 10 + 1 + len(NATIONS) * 18
    out = b"CFM2" + b"Tutorial".ljust(16, b"\0") + bytes([comp_flag, 1])
    out += struct.pack("<HHHHH", W, H, nland, SCALE16, hdr + len(texts))
    out += bytes([len(NATIONS)])
    for x, y, name in NATIONS:
        out += struct.pack("<HH", int((x + 0.5) * 65536 / W), int((y + 0.5) * 65536 / H)) + name.ljust(14, b"\0")
    assert len(out) == hdr
    return out + texts + blob


if __name__ == "__main__":
    for d in (OUT_CALC, OUT_PC, OUT_PREV):
        os.makedirs(d, exist_ok=True)
    assert all(len(line) <= 44 for p in PROMPTS for line in p.split("\n"))
    tiles, land, terr, comp = make_tiles()
    for x, y, _ in NATIONS:
        assert land[y, x]
    nland = int(land.sum())
    open(os.path.join(OUT_PC, "tutorial.cfm"), "wb").write(pack(0, tiles.tobytes(), nland))
    calc = pack(1, zx0(tiles.tobytes()), nland)
    tmp = os.path.join(OUT_CALC, "_tmp.all")
    open(tmp, "wb").write(calc)
    subprocess.run([CONVBIN, "-j", "bin", "-k", "8xv", "-r", "-n", "CFTUTOR", "-i", tmp,
                    "-o", os.path.join(OUT_CALC, "CFTUTOR.8xv"), "-l", "1"], check=True,
                   stdin=subprocess.DEVNULL)
    os.remove(tmp)
    preview(os.path.join(OUT_PREV, "tutorial.png"), terr, land, comp, np.zeros_like(land),
            [(int((x + 0.5) * 65536 / W), int((y + 0.5) * 65536 / H), n) for x, y, n in NATIONS], W, H)
    print(f"tutorial 160x84 land={nland} appvar={len(calc)}B")
