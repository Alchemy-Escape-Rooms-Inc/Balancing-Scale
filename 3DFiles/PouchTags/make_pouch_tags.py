"""Makes the five pouch tags for the balancing scale (owner 2026-12-07).

Each spice pouch gets a flat square tag glued to its BOTTOM. The camera under the scale
(Code/ScaleCamBoard) looks up through a clear window in the spice pan and reads the tag.
The tags are black-and-white square codes (ArUco, the 4x4 set), because the room lights
change colour all the time and a colour tag would not read the same twice.

WHICH TAG IS WHICH SPICE (scale_cam.py must use the same list):
    code 0 = Yeast      code 1 = SugarCane   code 2 = Vanilla
    code 3 = Molasses   code 4 = Cloves

THE TAG
    38 mm square, corners rounded off the print bed by the slicer if wanted.
    1.2 mm white plate + 0.6 mm raised black pattern = 1.8 mm thick.
    Pattern = 6 x 6 squares of 5 mm (30 mm), with a 4 mm white edge all round. The white
    edge matters: the camera needs white around the black frame to find the code.
    The spice name is cut 0.4 mm deep into the BACK (the glue side), so the tags cannot
    be mixed up. It is mirrored in the file so it reads correctly on the finished tag.

FILES (per spice)
    <Spice>_tag.stl          the whole tag in one piece. Print in WHITE and change to BLACK
                             filament at 1.2 mm height (layer 7 at 0.2 mm layers after a
                             0.2 mm first layer = "change filament at Z 1.2").
    <Spice>_tag_white.stl    only the white plate   \\  for printers that print two colours
    <Spice>_tag_black.stl    only the black pattern //  by themselves: load both, same spot.
    <Spice>_preview.png      what the finished tag looks like from the camera side.

Print flat, pattern UP, no supports. Matte filament if you have it (shiny black glares).

Run:  python make_pouch_tags.py     (writes the files next to this script and checks every
                                     preview reads back as the right code)
"""
import os

import cv2
import numpy as np
import trimesh
from trimesh.creation import box

HERE = os.path.dirname(os.path.abspath(__file__))
SPICES = ["Yeast", "SugarCane", "Vanilla", "Molasses", "Cloves"]     # code number = place in this list
CELL = 5.0          # mm, one square of the code
CELLS = 6           # 4 data squares + the black frame
EDGE = 4.0          # mm of white around the code
PLATE = 1.2         # mm, white plate
RAISE = 0.6         # mm, black pattern on top
NAME_DEPTH = 0.4    # mm, spice name cut into the back
SIZE = CELLS * CELL + 2 * EDGE

DICT = cv2.aruco.getPredefinedDictionary(cv2.aruco.DICT_4X4_50)


def code_cells(code):
    """6x6 grid, True = black. Row 0 is the TOP of the code as the camera sees it."""
    img = cv2.aruco.generateImageMarker(DICT, code, CELLS)      # 1 pixel per square
    return img < 128


def name_cells(text, max_w, max_h):
    """The name as a grid of small squares (True = cut away), sized to fit max_w x max_h mm."""
    font, scale, thick = cv2.FONT_HERSHEY_SIMPLEX, 1.0, 3
    (w, h), base = cv2.getTextSize(text, font, scale, thick)
    img = np.zeros((h + base + 8, w + 8), np.uint8)
    cv2.putText(img, text, (4, h + 4), font, scale, 255, thick, cv2.LINE_AA)
    px = 0.35                                                    # mm per square of the name
    out_w = int(max_w / px)
    out_h = max(1, int(img.shape[0] * out_w / img.shape[1]))
    if out_h * px > max_h:
        out_h = int(max_h / px)
        out_w = max(1, int(img.shape[1] * out_h / img.shape[0]))
    small = cv2.resize(img, (out_w, out_h), interpolation=cv2.INTER_AREA)
    return small > 110, px


def runs(row):
    """(start, end) of each stretch of True in a row."""
    out, start = [], None
    for i, v in enumerate(list(row) + [False]):
        if v and start is None:
            start = i
        elif not v and start is not None:
            out.append((start, i))
            start = None
    return out


def union(parts):
    return trimesh.boolean.union(parts, engine="manifold") if len(parts) > 1 else parts[0]


def build(spice, code):
    cells = code_cells(code)

    # black pattern: sits on top of the plate, sunk 0.05 mm into it so the two bodies join
    blocks = []
    for r in range(CELLS):
        for c0, c1 in runs(cells[r]):
            x0 = EDGE + c0 * CELL
            x1 = EDGE + c1 * CELL
            y1 = SIZE - EDGE - r * CELL              # row 0 = top = high Y
            y0 = y1 - CELL
            b = box(extents=[x1 - x0, y1 - y0, RAISE + 0.05])
            b.apply_translation([(x0 + x1) / 2, (y0 + y1) / 2, PLATE + (RAISE - 0.05) / 2])
            blocks.append(b)
    black = union(blocks)

    # white plate with the name cut into the underside (mirrored left-right, so it reads
    # correctly when the tag is turned over)
    plate = box(extents=[SIZE, SIZE, PLATE])
    plate.apply_translation([SIZE / 2, SIZE / 2, PLATE / 2])
    letters, px = name_cells(spice, SIZE - 8, 9)
    letters = letters[:, ::-1]                                    # mirror
    cut = []
    h, w = letters.shape
    ox = (SIZE - w * px) / 2
    oy = (SIZE - h * px) / 2
    for r in range(h):
        for c0, c1 in runs(letters[r]):
            x0, x1 = ox + c0 * px, ox + c1 * px
            y1 = oy + (h - r) * px
            y0 = y1 - px - 0.02                                   # tiny overlap so rows join
            b = box(extents=[x1 - x0, y1 - y0, NAME_DEPTH + 0.1])
            b.apply_translation([(x0 + x1) / 2, (y0 + y1) / 2, (NAME_DEPTH - 0.1) / 2])
            cut.append(b)
    white = trimesh.boolean.difference([plate, union(cut)], engine="manifold")

    whole = union([white, black])
    return whole, white, black, cells


def preview(spice, cells):
    s = 12                                                       # pixels per mm
    img = np.full((int(SIZE * s), int(SIZE * s)), 255, np.uint8)
    for r in range(CELLS):
        for c in range(CELLS):
            if cells[r, c]:
                x0, y0 = int((EDGE + c * CELL) * s), int((EDGE + r * CELL) * s)
                img[y0:y0 + int(CELL * s), x0:x0 + int(CELL * s)] = 0
    return img


def main():
    detector = cv2.aruco.ArucoDetector(DICT, cv2.aruco.DetectorParameters())
    for code, spice in enumerate(SPICES):
        whole, white, black, cells = build(spice, code)
        for mesh, tail in ((whole, "tag"), (white, "tag_white"), (black, "tag_black")):
            mesh.export(os.path.join(HERE, "%s_%s.stl" % (spice, tail)))
        img = preview(spice, cells)
        cv2.imwrite(os.path.join(HERE, "%s_preview.png" % spice), img)
        # proof: a slightly blurred, turned copy of the preview must read back as this code
        m = cv2.getRotationMatrix2D((img.shape[1] / 2, img.shape[0] / 2), 30 + 40 * code, 0.8)
        test = cv2.GaussianBlur(cv2.warpAffine(img, m, img.shape[::-1], borderValue=255), (9, 9), 0)
        _, ids, _ = detector.detectMarkers(test)
        got = None if ids is None else [int(i) for i in ids.flatten()]
        size = whole.bounds[1] - whole.bounds[0]
        print("%-10s code %d  %.1f x %.1f x %.1f mm  watertight=%s  reads back as %s  %s" % (
            spice, code, size[0], size[1], size[2], whole.is_watertight, got,
            "OK" if got == [code] else "*** WRONG ***"))


if __name__ == "__main__":
    main()
