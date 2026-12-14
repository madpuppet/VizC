# Makes wizard_data.vc, the rooms, character set and sprites of wizard.vc, from the drawings below.
# Run it after changing a drawing: python examples/c64/wizard/make_data.py
import os, random

# ------------------------------------------------------------------------------------------------- rooms
#
# Each room is 20 x 11 tiles of 16 x 16 pixels (2 x 2 characters).
#   .  empty            #  brick wall         =  stone platform      H  ladder          h  broken ladder (MEND)
#   X  cracked wall (BLAST)    ^  spikes       S  magic seal (all four pots)              D  E  exit door (top, bottom)
#   1  red pot: FIRE    2  blue pot: LEAP     3  green pot: MEND     4  yellow pot: BLAST
#   t  torch            w  window             g  goblin              r  dragon          m  maiden     P  where the wizard starts
#
# The map is 4 x 3 rooms; walking off an edge goes to the room beside it, and ladders carry on into the room above or below.

ROOMS = [
    # (column, row, name, brick colour, platform colour, back wall colour (None: open sky), drawing)
    (0, 0, "THE OWL TOWER", "grey", "brown", "dark_grey", [
        "####################",
        "#..................#",
        "#..3......t........#",
        "#=======...........#",
        "#.........r........#",
        "#.......======.....#",
        "#..............r...#",
        "#..................#",
        "#..........===......",
        "#...................",
        "####################"]),
    (1, 0, "WINDY BATTLEMENTS", "grey", "brown", None, [
        "#...................",
        "#...................",
        "#..........r........",
        "#...................",
        "#...................",
        "#.......====........",
        "#...................",
        "#...............r...",
        "....................",
        "....................",
        "###H################"]),
    (0, 1, "THE ALCHEMY HALL", "red", "brown", "dark_grey", [
        "####################",
        "#..................#",
        "#.1.......w........#",
        "#======............#",
        "#..................#",
        "#......====....t...#",
        "#..................#",
        "#...........=====..#",
        "#...................",
        "#....g..............",
        "####################"]),
    (1, 1, "THE GREAT HALL", "light_grey", "brown", "dark_grey", [
        "###H################",
        "#..H...............#",
        "#..H......w........#",
        "#..H.............t.#",
        "#..H...............#",
        "#..H.......t.......#",
        "#=====.............#",
        "#..................#",
        "....................",
        "........P...........",
        "####################"]),
    (2, 1, "GOBLIN TUNNEL", "green", "brown", "dark_grey", [
        "####################",
        "#..................#",
        "#..t.........r.....#",
        "#..................#",
        "#..................#",
        "#......#############",
        "#......#############",
        "#......#############",
        "....................",
        "............g.......",
        "####################"]),
    (3, 1, "THE EAST KEEP", "light_blue", "brown", "blue", [
        "####################",
        "#..................#",
        "#...............2..#",
        "#.............=====#",
        "#.....r............#",
        "#........=====.....#",
        "#..................#",
        "#...====...........#",
        "...................#",
        "...........t.......#",
        "#################H##"]),
    (3, 2, "THE WELL SHAFT", "cyan", "brown", "blue", [
        "#################H##",
        "#................H.#",
        ".................H.#",
        ".........t.......H.#",
        "##########h......H.#",
        "#.........h......H.#",
        "#.........h......H.#",
        "#.....r...h......H.#",
        "#.........h......H.#",
        "#.........h......H.#",
        "####################"]),
    (2, 2, "THE DEEP CELLAR", "brown", "brown", "dark_grey", [
        "####################",
        "#..................#",
        "#.....t.............",
        "#...................",
        "#......#############",
        "#..................#",
        "#.......r..........#",
        "#..................#",
        "X..............4...#",
        "X.......g......=...#",
        "####################"]),
    (1, 2, "THE SPIKE PIT", "purple", "brown", "dark_grey", [
        "####################",
        "#..................#",
        "#....t........t....#",
        "#..................#",
        "#....r.............#",
        "#..................#",
        "#..................#",
        "#..................#",
        "S...................",
        "S............g......",
        "########^^^#########"]),
    (0, 2, "THE MAIDEN'S CELL", "light_red", "brown", "dark_grey", [
        "####################",
        "#..................#",
        "#...t........t.....#",
        "#..................#",
        "#.....r............#",
        "#..................#",
        "#...........r......#",
        "#..................#",
        "#.D.................",
        "#.E.m...............",
        "####################"]),
]

TILES = {'.': 0, '#': 1, '=': 2, 'H': 3, 'h': 4, 'X': 5, '^': 6, 'S': 7, 'D': 8, 'E': 9,
         '1': 10, '2': 11, '3': 12, '4': 13, 't': 14, 'w': 15}
STAR = 16
ENEMIES = {'g': 1, 'r': 2, 'm': 3}

# ---------------------------------------------------------------------------------------- characters
#
# 16 x 16 pixels, cut into 4 characters. Tile 0 is the back wall of the castle's rooms.

TILE_ART = [
    [   # 0 back wall
        "................", ".......#........", "................", ".......#........",
        "................", ".......#........", "................", "#.#.#.#.#.#.#.#.",
        "................", "...............#", "................", "...............#",
        "................", "...............#", "................", "#.#.#.#.#.#.#.#."],
    [   # 1 brick
        "###############.", "#.#############.", "###############.", "###############.",
        "#############.#.", "###############.", "###############.", "................",
        "#######.########", "#######.#.######", "#######.########", "#######.########",
        ".######.########", "#######.#######.", "#######.########", "................"],
    [   # 2 stone platform
        "################", "#..............#", "#.############.#", "#.#..........#.#",
        "#.############.#", "#..............#", "################", "................",
        "################", "#..............#", "#.############.#", "#.#..........#.#",
        "#.############.#", "#..............#", "################", "................"],
    [   # 3 ladder
        ".##.........##..", ".##.........##..", ".#############..", ".##.........##..",
        ".##.........##..", ".##.........##..", ".#############..", ".##.........##..",
        ".##.........##..", ".##.........##..", ".#############..", ".##.........##..",
        ".##.........##..", ".##.........##..", ".#############..", ".##.........##.."],
    [   # 4 broken ladder
        ".##.........##..", ".##.........##..", ".##..........#..", ".#...........#..",
        "............##..", ".##.........#...", ".#######.....#..", ".##.........##..",
        ".##..........#..", "..#.............", ".#.......#####..", ".##.........##..",
        ".##.........#...", ".#..........##..", "........######..", ".##.........##.."],
    [   # 5 cracked wall
        "######.########.", "#.#####.#######.", "#######.#######.", "#####..####.###.",
        "#####.#####.##..", "####.#######.##.", "####.#########..", "...#.....#......",
        "###.###.######.#", "##.####.#.####.#", "##.####.######.#", "#.#####.#####.##",
        ".######.####.###", "#.#####.####.##.", "##.####.###.####", "................"],
    [   # 6 spikes
        "................", "................", "................", "................",
        "................", "................", "................", "................",
        ".#...#...#...#..", ".#...#...#...#..", ".#...#...#...#..", "###.###.###.###.",
        "###.###.###.###.", "################", "#.#.#.#.#.#.#.#.", "################"],
    [   # 7 magic seal
        "#...#...#...#...", ".#.#.#.#.#.#.#.#", "..#...#...#...#.", "................",
        "..#...#...#...#.", ".#.#.#.#.#.#.#.#", "#...#...#...#...", "................",
        "#...#...#...#...", ".#.#.#.#.#.#.#.#", "..#...#...#...#.", "................",
        "..#...#...#...#.", ".#.#.#.#.#.#.#.#", "#...#...#...#...", "................"],
    [   # 8 door, top
        "................", ".....######.....", "...##......##...", "..#..#.##.#..#..",
        ".#..##.##.##..#.", ".#.###.##.###.#.", "#.####.##.####.#", "#.####.##.####.#",
        "#.####.##.####.#", "#.####.##.####.#", "#..............#", "#.####.##.####.#",
        "#.####.##.####.#", "#.####.##.####.#", "#.####.##.####.#", "#.####.##.####.#"],
    [   # 9 door, bottom
        "#.####.##.####.#", "#.####.##.####.#", "#.####.##.##..##", "#.####.##.#.##.#",
        "#.####.##.##..##", "#.####.##.####.#", "#..............#", "#.####.##.####.#",
        "#.####.##.####.#", "#.####.##.####.#", "#.####.##.####.#", "#.####.##.####.#",
        "#.####.##.####.#", "#..............#", "################", "################"],
    [   # 10 pot (11, 12 and 13 too, in their own colours)
        "................", "......####......", ".....#....#.....", "......####......",
        "......#..#......", ".....##..##.....", "...####..####...", "..#..#######.#..",
        ".#.##########.#.", ".#.##########.#.", ".#.##########.#.", ".##.########.##.",
        "..#...######.##.", "...##.......##..", ".....#######....", "................"],
    None, None, None,
    [   # 14 torch
        "................", ".......#........", "......##........", "......###.......",
        ".....##.##......", ".....#.#.#......", "......###.......", "....#######.....",
        ".....#####......", "......###.......", ".......#........", ".......#........",
        ".......#........", "......###.......", "................", "................"],
    [   # 15 window
        "................", ".....######.....", "...##......##...", "..#....##....#..",
        ".#.....##.....#.", ".#.....##.....#.", "#......##......#", "#......##......#",
        "################", "#......##......#", "#......##......#", "#......##......#",
        "#......##......#", "################", "################", "................"],
    [   # 16 star
        "................", "................", "....#...........", "...###..........",
        "....#...........", "................", "................", "................",
        "................", "................", "................", "...........#....",
        "................", "................", "................", "................"],
]
TILE_ART[11] = TILE_ART[12] = TILE_ART[13] = TILE_ART[10]

# ------------------------------------------------------------------------------------------- sprites
#
# Multicolour sprites, 12 x 21 double width pixels:  .  clear   a  white (shared)   b  the sprite's colour   c  light red (shared)

WIZ_TOP = [
    "......b.....",
    ".....bbb....",
    ".....bbbb...",
    "....bbabb...",
    "....bbbbbb..",
    "...bbbbbbb..",
    ".bbbbbbbbbbb",
    "....cccc..a.",
    "....c.ccc.a.",
    "....ccccc.c.",
    "...aaaaaa.c.",
    "..baaaaaabc.",
    ".bbbaaaabbc.",
    ".bbbbaabbbc.",
    "..bbbbbbb.c.",
    "..bbbbbbb.c.",
    "..bbbbbbb.c.",
    "..bbbbbbbbc.",
    ".bbbbbbbbbc.",
]
WIZ_STAND = WIZ_TOP + ["...cc..cc...", "..ccc..ccc.."]
WIZ_WALK1 = WIZ_TOP + ["..cc....cc..", ".ccc.....cc."]
WIZ_WALK2 = WIZ_TOP + ["....cccc....", "...ccccc...."]
WIZ_CLIMB = [
    "......b.....",
    ".....bbb....",
    ".....bbbb...",
    ".c..bbbbb...",
    ".c..bbbbbb..",
    ".c.bbbbbbb..",
    ".bbbbbbbbbbb",
    ".bb.aaaa....",
    ".bbaaaaaa...",
    "..baaaaaab..",
    "..bbaaaabbb.",
    "..bbbaabbbb.",
    "..bbbbbbbbc.",
    "..bbbbbbbb..",
    "..bbbbbbbb..",
    "..bbbbbbbb..",
    "..bbbbbbbb..",
    "..bbbbbbbb..",
    ".bbbbbbbbbb.",
    "...cc..cc...",
    "..ccc...cc..",
]
GOB_TOP = [
    "............",
    "............",
    "............",
    "....bbbb....",
    "...bbbbbb...",
    "b..babbab..b",
    "bbbbbbbbbbbb",
    ".bbbbbbbbbb.",
    "...baaaab...",
    "....bbbb....",
    "...cccccc..a",
    "..bccccccb.a",
    ".bb.cccc.bba",
    ".b..cccc...a",
    "....cccc...a",
    "....cccc....",
]
GOB_WALK1 = GOB_TOP + ["...cc..cc...", "...cc..cc...", "...bb..bb...", "...bb..bb...", "..bbb..bbb.."]
GOB_WALK2 = GOB_TOP + ["....cccc....", "....cccc....", "....bbbb....", "....bbbb....", "...bbbbbb..."]
DRAGON_UP = [
    "............",
    "............",
    "..b.........",
    "..bb........",
    "..bbb.......",
    "..bbbb......",
    "...bbbb..bb.",
    "....bbb.bbab",
    "b...bbbbbbbb",
    "bb.bbbbbbbcc",
    ".bbbcccbbb..",
    "..bbccccb...",
    "...bbbbbb...",
    "....b..b....",
    "...bb.bb....",
] + ["............"] * 6
DRAGON_DOWN = [
    "............",
    "............",
    "............",
    "............",
    "............",
    "............",
    ".........bb.",
    ".........bab",
    "b...bbbbbbbb",
    "bb.bbbbbbbcc",
    ".bbbcccbbb..",
    "..bbbbccb...",
    "..bbbbbbbb..",
    "..bbbb.b....",
    "..bbb.bb....",
    "..bb........",
    "..b.........",
] + ["............"] * 4
FIRE1 = ["............"] * 6 + [
    "....c.c.....",
    "...cbcbc....",
    "..cbbbbbc...",
    ".cbbaabbbc..",
    ".cbaaaabbcc.",
    ".cbbaabbbc..",
    "..cbbbbbc...",
    "...cbcbc....",
    "....c.c.....",
] + ["............"] * 6
FIRE2 = ["............"] * 6 + [
    "...c..c.....",
    "....cbcbc...",
    ".ccbbbbbc...",
    "..cbbaabbc..",
    ".cbaaaabbbcc",
    "..cbbaabbc..",
    ".ccbbbbbc...",
    "....cbcbc...",
    "...c..c.....",
] + ["............"] * 6
ARROW = ["............"] * 9 + [
    "a........a..",
    ".aabbbbbbbaa",
    "a........a..",
] + ["............"] * 9
MAIDEN1 = [
    "............",
    "....bbbb....",
    "...bbbbbb...",
    "..bbcccccb..",
    "..bbc.c.cb..",
    "..bbccccbb..",
    "..bbbccbbb..",
    "..bb.cc.bb..",
    "...aaaaaa...",
    "..caaaaaac..",
    "..c.aaaa.c..",
    "....aaaa....",
    "...aaaaaa...",
    "...aaaaaa...",
    "..aaaaaaaa..",
    "..aaaaaaaa..",
    ".aaaaaaaaaa.",
    ".aaaaaaaaaa.",
    "aaaaaaaaaaaa",
    "...cc..cc...",
    "............",
]
MAIDEN2 = MAIDEN1[:7] + [
    "..bb.cc.bbc.",
    "...aaaaaac..",
    "..caaaaaa...",
    "..c.aaaa....",
] + MAIDEN1[11:]
POOF = ["............"] * 4 + [
    ".....a......",
    "..a..a..a...",
    "...a.c.a....",
    "....ccc.....",
    "aaccc.ccaa..",
    "....ccc.....",
    "...a.c.a....",
    "..a..a..a...",
    ".....a......",
] + ["............"] * 8


def mirror(art):
    return ["".join(reversed(row)) for row in art]


SPRITES = [  # (name, art): the names become entries of enum spr, numbered from block 160 (0xE800)
    ("wiz_r", WIZ_STAND), ("wiz_r1", WIZ_WALK1), ("wiz_r2", WIZ_WALK2),
    ("wiz_l", mirror(WIZ_STAND)), ("wiz_l1", mirror(WIZ_WALK1)), ("wiz_l2", mirror(WIZ_WALK2)),
    ("wiz_climb1", WIZ_CLIMB), ("wiz_climb2", mirror(WIZ_CLIMB)),
    ("gob_r1", GOB_WALK1), ("gob_r2", GOB_WALK2), ("gob_l1", mirror(GOB_WALK1)), ("gob_l2", mirror(GOB_WALK2)),
    ("dragon_r1", DRAGON_UP), ("dragon_r2", DRAGON_DOWN), ("dragon_l1", mirror(DRAGON_UP)), ("dragon_l2", mirror(DRAGON_DOWN)),
    ("fire1", FIRE1), ("fire2", FIRE2), ("arrow_r", ARROW), ("arrow_l", mirror(ARROW)),
    ("maiden1", MAIDEN1), ("maiden2", MAIDEN2), ("poof", POOF),
]

# ------------------------------------------------------------------------------------------- output


def sprite_bytes(art):
    assert len(art) == 21, len(art)
    out = []
    for row in art:
        assert len(row) == 12, row
        bits = "".join({'.': "00", 'a': "01", 'b': "10", 'c': "11"}[ch] for ch in row)
        out += [int(bits[0:8], 2), int(bits[8:16], 2), int(bits[16:24], 2)]
    return out + [0]


def tile_chars(art):
    assert len(art) == 16
    chars = []
    for cy in (0, 8):
        for cx in (0, 8):
            chars.append(tuple(int(art[cy + y][cx:cx + 8].replace('#', '1').replace('.', '0'), 2) for y in range(8)))
    return chars


def vc_list(values, per_line=20, indent="    "):
    lines = []
    for i in range(0, len(values), per_line):
        lines.append(indent + ", ".join(str(v) for v in values[i:i + per_line]))
    return ",\n".join(lines)


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    rng = random.Random(64)

    # characters: 0 to 63 are the ROM's letters and digits, copied at the start; the tiles' start at 64
    patterns, char_of = [], {}
    tile_char_codes = []
    for art in TILE_ART:
        for pat in tile_chars(art):
            if pat not in char_of:
                char_of[pat] = 64 + len(patterns)
                patterns.append(pat)
            tile_char_codes.append(char_of[pat])
    assert 64 + len(patterns) <= 256

    room_map = [255] * 12
    tiles, enemies, start = [], [], None
    for n, (col, row, name, brick, plat, back, art) in enumerate(ROOMS):
        assert len(art) == 11, name
        room_map[row * 4 + col] = n
        found = []
        for y, line in enumerate(art):
            assert len(line) == 20, (name, y)
            for x, ch in enumerate(line):
                if ch in ENEMIES:
                    found.append((ENEMIES[ch], x, y))
                    ch = '.'
                elif ch == 'P':
                    start = (n, x, y)
                    ch = '.'
                t = TILES[ch]
                if t == 0 and back is None and rng.random() < 0.12:
                    t = STAR
                tiles.append(t)
        assert len(found) <= 4, name
        found += [(0, 0, 0)] * (4 - len(found))
        enemies.append(found)

    out = []
    w = out.append
    w("// Made by make_data.py from its drawings: change those, not this file.\n")
    w("enum tile : u8 { empty, brick, platform, ladder, broken_ladder, cracked, spikes, seal, door_top, door_bottom,")
    w("                 pot_fire, pot_leap, pot_mend, pot_blast, torch, window, star };\n")
    w("enum spr : u8 { " + ", ".join(f"{name} = {160 + i}" if i == 0 else name for i, (name, _) in enumerate(SPRITES)) + " };\n")
    w(f"u8 room_count = {len(ROOMS)};")
    w(f"u8 start_room = {start[0]};")
    w(f"u8 start_x = {start[1]};")
    w(f"u8 start_y = {start[2]};\n")
    w("// Which room is at each place on the 4 x 3 map (255: none).")
    w(f"array<u8,12> room_map = {{ {', '.join(map(str, room_map))} }};")
    w(f"array<u8,{len(ROOMS)}> room_column = {{ {', '.join(str(r[0]) for r in ROOMS)} }};")
    w(f"array<u8,{len(ROOMS)}> room_row = {{ {', '.join(str(r[1]) for r in ROOMS)} }};")
    w(f"array<colour,{len(ROOMS)}> room_brick = {{ {', '.join('colour.' + r[3] for r in ROOMS)} }};")
    w(f"array<colour,{len(ROOMS)}> room_platform = {{ {', '.join('colour.' + r[4] for r in ROOMS)} }};")
    w(f"array<colour,{len(ROOMS)}> room_back = {{ {', '.join('colour.' + (r[5] or 'black') for r in ROOMS)} }};")
    w(f"array<bool,{len(ROOMS)}> room_outside = {{ {', '.join('true' if r[5] is None else 'false' for r in ROOMS)} }};\n")
    w("// Each room's name.")
    w("void room_name(u8 room, u8 x, u8 y, colour c)\n{\n    switch (room)\n    {")
    for n, r in enumerate(ROOMS):
        w(f"    case {n}: text(x, y, \"{r[2]}\", c);")
    w("    };\n};\n")
    w("// 20 x 11 tiles a room.")
    w(f"array<u8,{len(tiles)}> room_tiles =\n{{\n{vc_list(tiles)}\n}};\n")
    w("// Up to 4 enemies a room: what (1 goblin, 2 dragon, 3 maiden; 0 none), and the tile they start on.")
    w(f"array<u8,{len(ROOMS) * 4}> room_enemy_kind = {{ {', '.join(str(e[0]) for r in enemies for e in r)} }};")
    w(f"array<u8,{len(ROOMS) * 4}> room_enemy_x = {{ {', '.join(str(e[1]) for r in enemies for e in r)} }};")
    w(f"array<u8,{len(ROOMS) * 4}> room_enemy_y = {{ {', '.join(str(e[2]) for r in enemies for e in r)} }};\n")
    w("// The 4 characters of each tile: top left, top right, bottom left, bottom right.")
    w(f"array<u8,{len(tile_char_codes)}> tile_chars =\n{{\n{vc_list(tile_char_codes, 16)}\n}};\n")
    flat = [b for p in patterns for b in p]
    w(f"// The tiles' characters, 8 bytes each, from character 64.")
    w(f"u8 tile_char_count = {len(patterns)};")
    w(f"array<u8,{len(flat)}> tile_char_bytes =\n{{\n{vc_list(flat, 16)}\n}};\n")
    sbytes = [b for _, art in SPRITES for b in sprite_bytes(art)]
    w(f"// The sprites, 64 bytes each, for block 160 on.")
    w(f"u8 sprite_count = {len(SPRITES)};")
    w(f"array<u8,{len(sbytes)}> sprite_bytes =\n{{\n{vc_list(sbytes, 16)}\n}};")
    with open(os.path.join(here, "wizard_data.vc"), "w", newline="\n") as f:
        f.write("\n".join(out) + "\n")


main()
