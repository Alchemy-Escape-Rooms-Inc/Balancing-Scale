"""
scale_cam.py - the camera names the spice, the scale says "level", together
they decide when each spice is correct.

HOW IT WORKS (plain words)
  The Balancing Scale (v2) is a real balance. Its angle sensor only knows one
  thing: "the beam is hanging level" (MermaidsTale/BalancingScale/message/Level).
  It cannot tell WHICH spice pouch is on it. This script watches the scale with
  the room camera (10.1.10.45, the one aimed at the scale), finds the white
  label card on the pouch and compares it with a saved photo of each of the
  five labels.

      camera sees a spice  +  scale says Level = true   ->   that spice is correct

  Each spice counts once. When all five are done the scale is solved.

  LABEL NOT CLEAR? It deduces. It never credits a spice that was already
  weighed, so the choice is only among the spices still missing, and it takes
  the one the label looks most like. If only one spice is left, that is the
  answer. A guess is remembered as a guess: if the same spice later shows up
  with a clear label, the earlier guess is moved to another missing spice.

MQTT (broker 10.1.10.115) - the same messages the old RFID scale (v1) sent,
so M3, Unreal and the AI characters need no change:
  listens   MermaidsTale/BalancingScale/message/Level     true / false (from the scale board)
            MermaidsTale/BalancingScale/command           PUZZLE_RESET (from M3) -> forget all credits
            MermaidsTale/BalancingScale/status            SOLVED (to confirm the board answered)
  publishes MermaidsTale/BalancingScale/message/SuccessCount   0..5  (M3 "Balancing Scale Correct" dings)
            MermaidsTale/BalancingScale/<Spice>                true  when that spice is credited
            MermaidsTale/BalancingScale/message/Spice          what the camera sees right now
            MermaidsTale/BalancingScale/command                YAY when a spice is correct (needle to YAY)
            MermaidsTale/BalancingScale/command                EMPTY / LOADED: nothing / something on the pans
                                                               (EMPTY = needle rests in the middle)
            MermaidsTale/BalancingScale/command                SOLVE at 5 of 5 (board swings to YAY and
                                                               sends SOLVED on /status -> M3 ScaleSolved)
            MermaidsTale/BalancingScale/log                    "ScaleCam: ..." lines
            MermaidsTale/BalancingScale/vision/status          retained ONLINE, last-will OFFLINE
            MermaidsTale/BalancingScale/vision/heartbeat       JSON every 15 s

USAGE
  python scale_cam.py --learn Vanilla   # that pouch on the scale, label up -> save its label photo
  python scale_cam.py --learn-empty     # scale EMPTY and LEVEL -> save the "nothing on it" photo
  python scale_cam.py --once --debug    # say what it sees now, save scale_debug.jpg
  python scale_cam.py                   # run the puzzle

  Learn every label once (labels/<Spice>.png). Learn it again with
  "--learn Vanilla --add" under different light to keep both photos.

Camera password: env REOLINK_PASSWORD, or a one-line file .camera_password
next to this script (git-ignored).

TWO CAMERAS (v1.5.0)
  "reolink"  the room camera 10.1.10.45 (what the puzzle has used since 11-26)
  "board"    the small camera on the back of the scale's motor housing
             (Code/ScaleCamBoard, http://10.1.10.195/jpg, no password)
  Which one the puzzle uses is "camera_source" in the settings ("reolink" until the board is
  mounted, aimed and has learned the labels). Each camera has its OWN saved labels, its own
  empty photo and its own picture boxes, because they see the scale from different places:
  labels/ + empty_level_ref.png for the room camera, labels_board/ + empty_level_ref_board.png
  for the board. Every tool takes --source, so the board can be taught while the puzzle keeps
  running on the room camera:
      python scale_cam.py --source board --once --debug
      python scale_cam.py --source board --learn Yeast
      python scale_cam.py --source board --learn-empty
"""
import argparse
import glob
import json
import os
import sys
import threading
import time
from collections import deque

import urllib.request

import cv2
import numpy as np

VERSION = "1.5.0"
HERE = os.path.dirname(os.path.abspath(__file__))
CONFIG_PATH = os.path.join(HERE, "scale_cam_config.json")
LABEL_DIR = os.path.join(HERE, "labels")
EMPTY_REF_PATH = os.path.join(HERE, "empty_level_ref.png")

CARD_W, CARD_H = 240, 176          # every label card is flattened to this size
HEARTBEAT_S = 15.0
STATUS_REASSERT_S = 60.0

DEFAULT_CONFIG = {
    # which camera the puzzle looks through: "reolink" (room camera) or "board" (camera on the scale)
    "camera_source": "reolink",
    "board_url": "http://10.1.10.195/jpg",
    "camera_ip": "10.1.10.45",
    "camera_user": "admin",
    "mqtt_host": "10.1.10.115",
    "root": "MermaidsTale/BalancingScale/",
    # the five spices, spelled exactly as the MQTT topic names
    "spices": ["Yeast", "SugarCane", "Vanilla", "Molasses", "Cloves"],
    # part of the 2560x1920 picture that holds both pans through their whole swing: x0, y0, x1, y1
    # 12-07: re-aimed. The camera view moved since 11-26 (scale now sits lower right in the picture and
    # the loaded pan was cut by the old box [850, 1050, 1550, 1900], so no label was ever "in view").
    "roi": [1200, 1150, 1750, 1920],
    # parts of that box that are NOT the scale (x0, y0, x1, y1 inside the box): the table corner
    # at the lower left, where pouches wait their turn - a label lying there must not count
    "ignore": [[0, 550, 185, 770], [440, 190, 550, 370]],   # 12-07 view: coin box at the lower left; white strip on the wall behind the spice pan
    # where the two pans sit when the scale is EMPTY (x0, y0, x1, y1 inside the box): coin pan,
    # spice pan. Only these are compared with the empty photo to say "nothing on the scale",
    # so pouches parked on the shelf or the table do not count as "on the scale".
    "pan_boxes": [[110, 300, 350, 430], [370, 460, 655, 665]],
    "pan_changed_cells": 2,         # this many changed 50 px cells inside the pan boxes = something is on a pan
    "empty_resend_s": 60,           # repeat EMPTY to the board this often (board forgets it after 150 s)
    # label card size limits in picture pixels
    "card_min_area": 4000,
    "card_max_area": 26000,
    "card_min_fill": 0.80,          # how box-shaped the bright patch must be
    "card_aspect": [1.0, 2.0],      # long side / short side (a card seen at a slant looks square)
    # the room lights change colour and strength all the time, so the card is looked for at many
    # brightness levels - at one of them it stands free of the shiny pan
    "brightness_steps": [230, 220, 210, 200, 190, 180, 170, 160, 150, 140, 130, 120, 110, 100],
    # a label is CLEAR when its best match is at least this good...
    "clear_score": 0.50,
    # ...and beats the second-best spice by at least this much
    "clear_margin": 0.10,
    # a white patch whose best match is below this is NOT a label (the burlap pad in an
    # empty pan scored 0.19-0.26 and was counted as a guessed spice on 11-26)
    "card_min": 0.30,
    # a guess made with at least this much likeness is trusted like a clear read later on
    "guess_support": 0.35,
    # v1.4.0 (11-26 paid game: Yeast was credited on a 0.36 likeness, "closest of the 3 left").
    # An UNCLEAR label only counts when it still looks a good deal like one spice that is left:
    # at least guess_min, and guess_margin ahead of every other spice still left. Measured
    # 11-27 on the five saved labels: a WRONG spice never scores above 0.26, a patch that is
    # not a label at all never above 0.27 - so 0.45 is far outside "could be anything".
    "guess_min": 0.45,
    "guess_margin": 0.10,
    "decide_wait_s": 3.0,           # level but label unclear: keep looking this long, then deduce
    "pre_level_s": 4.0,             # label reads from this long before "level" also count
    "pan_clear_s": 2.0,             # no label seen this long = the pouch was taken off
    "interval": 0.1,                # the camera takes about 1.5 s per still photo, that sets the pace
}


# --------------------------------------------------------------------------
# config / camera
# --------------------------------------------------------------------------
# Settings that are different when looking through the camera on the scale (2048x1536 picture,
# much closer to the pan). NOT YET MEASURED: these are starting values from the bench. Once the
# board is mounted, set roi / pan_boxes / card sizes from a "--source board --once --debug" photo.
BOARD_CONFIG = {
    "roi": [0, 0, 2048, 1536],      # the whole picture until the real view is known
    "ignore": [],
    "pan_boxes": [],                # none yet = "is the scale empty" is not judged (no EMPTY message)
    "card_min_area": 8000,          # the card is closer, so it is bigger in the picture
    "card_max_area": 400000,
    "interval": 0.3,                # the board gives a picture in under 1 s; no need to hammer it
}


def use_source(cfg, source=None):
    """Point the settings, the saved labels and the empty photo at one camera."""
    global LABEL_DIR, EMPTY_REF_PATH
    if source:
        cfg["camera_source"] = source
    if cfg["camera_source"] not in ("reolink", "board"):
        sys.exit("camera_source must be 'reolink' or 'board', not %r" % cfg["camera_source"])
    if cfg["camera_source"] == "board":
        for k, v in BOARD_CONFIG.items():
            cfg[k] = cfg.get("board", {}).get(k, v)
        LABEL_DIR = os.path.join(HERE, "labels_board")
        EMPTY_REF_PATH = os.path.join(HERE, "empty_level_ref_board.png")
    else:
        LABEL_DIR = os.path.join(HERE, "labels")
        EMPTY_REF_PATH = os.path.join(HERE, "empty_level_ref.png")
    return cfg


def camera_name(cfg):
    return "board %s" % cfg["board_url"] if cfg["camera_source"] == "board" else "room camera %s" % cfg["camera_ip"]


def load_config():
    """Settings = the defaults above, changed by scale_cam_config.json when that file exists.
    Board-only values go in that file under "board": {"roi": [...], "pan_boxes": [...], ...}."""
    cfg = dict(DEFAULT_CONFIG)
    if os.path.exists(CONFIG_PATH):
        with open(CONFIG_PATH, "r", encoding="utf-8") as f:
            cfg.update(json.load(f))
    return cfg


def camera_password():
    pw = os.environ.get("REOLINK_PASSWORD")
    if pw:
        return pw
    p = os.path.join(HERE, ".camera_password")
    if os.path.exists(p):
        with open(p, "r", encoding="utf-8") as f:
            return f.read().strip()
    sys.exit("No camera password: set REOLINK_PASSWORD or create .camera_password")


class FrameGrabber:
    """Keeps asking the camera for a fresh still photo (web interface, login token).

    v1.0.0 read the live video stream (RTSP). This Reolink shuffles two video streams
    together when a second reader connects from the same PC ("RTP: bad cseq" flood,
    smeared pictures) - which happened every time --learn / --once ran while the puzzle
    was running. Still photos have no such problem, any number of readers can ask."""

    def __init__(self, cfg, background=True):
        self.base = "http://%s/cgi-bin/api.cgi" % cfg["camera_ip"]
        self.user = cfg["camera_user"]
        self.token = None
        self.token_until = 0.0
        self.frame = None
        self.stamp = 0.0
        self.lock = threading.Lock()
        self.running = True
        if background:
            threading.Thread(target=self._loop, daemon=True).start()

    def _login(self):
        body = json.dumps([{"cmd": "Login", "param": {"User": {
            "userName": self.user, "password": camera_password()}}}]).encode()
        req = urllib.request.Request(self.base + "?cmd=Login", data=body,
                                     headers={"Content-Type": "application/json"})
        r = json.loads(urllib.request.urlopen(req, timeout=10).read())
        tok = r[0]["value"]["Token"]
        self.token = tok["name"]
        self.token_until = time.time() + max(60, int(tok.get("leaseTime", 3600)) - 120)

    def logout(self):
        if not self.token:
            return
        try:
            req = urllib.request.Request(self.base + "?cmd=Logout&token=" + self.token,
                                         data=json.dumps([{"cmd": "Logout", "param": {}}]).encode(),
                                         headers={"Content-Type": "application/json"})
            urllib.request.urlopen(req, timeout=5).read()
        except Exception:
            pass
        self.token = None

    def snap(self):
        """One full-size picture, or None."""
        if not self.token or time.time() > self.token_until:
            self.logout()
            self._login()
        data = urllib.request.urlopen(
            "%s?cmd=Snap&channel=0&rs=scalecam%d&token=%s" % (self.base, int(time.time() * 1000), self.token),
            timeout=15).read()
        img = cv2.imdecode(np.frombuffer(data, np.uint8), cv2.IMREAD_COLOR)
        if img is None:                               # the camera answered with an error text: token no longer good
            self.token = None
        return img

    def _loop(self):
        bad = 0
        while self.running:
            try:
                img = self.snap()
            except Exception as e:
                img = None
                self.token = None
                if bad == 0:
                    print("[cam] no picture from the camera (%s), retrying" % type(e).__name__, flush=True)
            if img is None:
                bad += 1
                time.sleep(min(5.0, 0.5 * bad))
                continue
            if bad:
                print("[cam] pictures are back", flush=True)
            bad = 0
            with self.lock:
                self.frame, self.stamp = img, time.time()

    def latest(self, max_age=5.0, timeout=15.0):
        end = time.time() + timeout
        while time.time() < end:
            with self.lock:
                if self.frame is not None and time.time() - self.stamp < max_age:
                    return self.frame.copy()
            time.sleep(0.05)
        return None


class BoardGrabber(FrameGrabber):
    """The camera on the scale (Code/ScaleCamBoard): one plain web address gives one fresh picture.
    No login, no password. Everything else (the loop, 'latest') is the same as the room camera."""

    def __init__(self, cfg, background=True):
        self.url = cfg["board_url"]
        self.token = None
        self.frame = None
        self.stamp = 0.0
        self.lock = threading.Lock()
        self.running = True
        if background:
            threading.Thread(target=self._loop, daemon=True).start()

    def _login(self):
        pass

    def logout(self):
        pass

    def snap(self):
        data = urllib.request.urlopen("%s?t=%d" % (self.url, int(time.time() * 1000)), timeout=8).read()
        return cv2.imdecode(np.frombuffer(data, np.uint8), cv2.IMREAD_COLOR)


def make_grabber(cfg, background=True):
    return (BoardGrabber if cfg["camera_source"] == "board" else FrameGrabber)(cfg, background=background)


def grab_settled(cfg):
    """One clean picture for the tools (--learn, --once ...)."""
    g = make_grabber(cfg, background=False)
    frame = None
    for _ in range(3):
        try:
            frame = g.snap()
        except Exception as e:
            print("[cam] %s" % e, flush=True)
        if frame is not None:
            break
        time.sleep(1)
    g.logout()
    if frame is None:
        sys.exit("Could not get a picture from the camera")
    return frame


# --------------------------------------------------------------------------
# seeing: find the label card, flatten it, compare with the saved labels
# --------------------------------------------------------------------------
def roi_gray(frame, cfg):
    x0, y0, x1, y1 = cfg["roi"]
    return cv2.cvtColor(frame[y0:y1, x0:x1], cv2.COLOR_BGR2GRAY)


def _order_quad(pts):
    """4 corner points -> clockwise, starting so that the first edge is a LONG edge."""
    pts = np.array(pts, np.float32).reshape(4, 2)
    c = pts.mean(axis=0)
    ang = np.arctan2(pts[:, 1] - c[1], pts[:, 0] - c[0])
    pts = pts[np.argsort(ang)]                       # clockwise in picture coordinates
    e0 = np.linalg.norm(pts[1] - pts[0])
    e1 = np.linalg.norm(pts[2] - pts[1])
    if e1 > e0:
        pts = np.roll(pts, -1, axis=0)
    return pts


def find_cards(gray, cfg):
    """Bright, box-shaped patches the size of a label card.
    Returns a list of {"quad": 4 points (ROI coords), "img": flattened card, "center": (x, y)}."""
    blur = cv2.GaussianBlur(gray, (5, 5), 0)
    lo_a, hi_a = cfg["card_min_area"], cfg["card_max_area"]
    lo_r, hi_r = cfg["card_aspect"]
    found = []
    H, W = gray.shape
    for thr, cut in [(t, o) for t in cfg["brightness_steps"] for o in (0, 5, 25)]:
        m = (blur > thr).astype(np.uint8) * 255
        m = cv2.morphologyEx(m, cv2.MORPH_CLOSE, np.ones((7, 7), np.uint8))
        if cut:                                       # cuts bright things that touch the card off it:
            m = cv2.morphologyEx(                     # 5 = twine / pan rim, 25 = a paper strip or ribbon
                m, cv2.MORPH_OPEN, cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (cut, cut)))
        contours, _ = cv2.findContours(m, cv2.RETR_EXTERNAL, cv2.CHAIN_APPROX_SIMPLE)
        for c in contours:
            bx, by, bw, bh = cv2.boundingRect(c)
            if bx <= 1 or by <= 1 or bx + bw >= W - 1 or by + bh >= H - 1:
                continue                              # cut by the picture edge: not a whole card
            area = cv2.contourArea(c)
            if not (lo_a <= area <= hi_a):
                continue
            (cx, cy), (w, h), _ = cv2.minAreaRect(c)
            if min(w, h) < 1:
                continue
            if area / (w * h) < cfg["card_min_fill"]:
                continue
            if not (lo_r <= max(w, h) / min(w, h) <= hi_r):
                continue
            if any(ix0 <= cx <= ix1 and iy0 <= cy <= iy1 for ix0, iy0, ix1, iy1 in cfg.get("ignore", [])):
                continue                              # lies on the table, not on the scale
            if any(np.hypot(cx - f["center"][0], cy - f["center"][1]) < 40 for f in found):
                continue                              # same card already found at a brighter step
            hull = cv2.convexHull(c)
            quad = cv2.approxPolyDP(hull, 0.03 * cv2.arcLength(hull, True), True)
            if len(quad) != 4:
                quad = cv2.boxPoints(cv2.minAreaRect(c))
            quad = _order_quad(quad)
            dst = np.array([[0, 0], [CARD_W, 0], [CARD_W, CARD_H], [0, CARD_H]], np.float32)
            img = cv2.warpPerspective(gray, cv2.getPerspectiveTransform(quad, dst), (CARD_W, CARD_H))
            found.append({"quad": quad, "img": img, "center": (float(cx), float(cy))})
    return found


def _prep(img):
    """Keep only the writing: remove lighting, normalise contrast."""
    f = img.astype(np.float32)
    f = f - cv2.GaussianBlur(f, (0, 0), 12)
    s = f.std()
    return f / s if s > 1e-3 else f


class LabelBook:
    """The saved label photos: labels/<Spice>.png (+ <Spice>_2.png ... for other light)."""

    def __init__(self, spices):
        self.spices = list(spices)
        self.templates = {sp: [] for sp in self.spices}
        for sp in self.spices:
            for p in sorted(glob.glob(os.path.join(LABEL_DIR, sp + "*.png"))):
                base = os.path.splitext(os.path.basename(p))[0]
                if base != sp and not base.startswith(sp + "_"):
                    continue
                img = cv2.imread(p, cv2.IMREAD_GRAYSCALE)
                if img is None:
                    continue
                img = cv2.resize(img, (CARD_W, CARD_H))
                m = 18                                # inner part slides over the card: tolerates a few px of misfit
                self.templates[sp].append(_prep(img)[m:CARD_H - m, m:CARD_W - m])

    def learned(self):
        return [sp for sp in self.spices if self.templates[sp]]

    def scores(self, card_img):
        """spice -> 0..1 likeness (only spices that have a saved label)."""
        # the card may lie upside down; seen at a slant it can also look almost square, and then
        # the long and short sides get swapped - so try all four turns
        views = [_prep(card_img), _prep(cv2.rotate(card_img, cv2.ROTATE_180))]
        for rot in (cv2.ROTATE_90_CLOCKWISE, cv2.ROTATE_90_COUNTERCLOCKWISE):
            views.append(_prep(cv2.resize(cv2.rotate(card_img, rot), (CARD_W, CARD_H))))
        out = {}
        for sp, tpls in self.templates.items():
            best = None
            for t in tpls:
                for v in views:
                    s = float(cv2.matchTemplate(v, t, cv2.TM_CCOEFF_NORMED).max())
                    best = s if best is None else max(best, s)
            if best is not None:
                out[sp] = max(0.0, best)
        return out


def read_frame(frame, cfg, book):
    """One look at the scale -> {"card": bool, "scores": {spice: likeness}, "cards": [...]}.
    With two cards in view the better-matching one is used."""
    gray = roi_gray(frame, cfg)
    cards = find_cards(gray, cfg)
    best_scores, best_top = {}, -1.0
    for c in cards:
        c["scores"] = book.scores(c["img"])
        top = max(c["scores"].values()) if c["scores"] else 0.0
        if top > best_top:
            best_top, best_scores = top, c["scores"]
    return {"card": bool(cards), "scores": best_scores, "cards": cards, "gray": gray}


def clear_pick(scores, cfg):
    """The spice this label clearly is, or None."""
    if not scores:
        return None
    ranked = sorted(scores.items(), key=lambda kv: -kv[1])
    top, s1 = ranked[0]
    s2 = ranked[1][1] if len(ranked) > 1 else 0.0
    if s1 >= cfg["clear_score"] and s1 - s2 >= cfg["clear_margin"]:
        return top
    return None


def loaded_vs_empty(gray):
    """True/False = something is on the scale compared with the saved empty+level
    photo; None = no such photo yet (--learn-empty)."""
    if not os.path.exists(EMPTY_REF_PATH):
        return None
    ref = cv2.imread(EMPTY_REF_PATH, cv2.IMREAD_GRAYSCALE)
    if ref is None or ref.shape != gray.shape:
        return None
    a = cv2.GaussianBlur(gray, (0, 0), 4).astype(np.float32)
    b = cv2.GaussianBlur(ref, (0, 0), 4).astype(np.float32)
    a *= (np.median(b) + 1.0) / (np.median(a) + 1.0)          # room lights brighter/dimmer
    diff = np.abs(a - b)
    cell = 50
    changed = 0
    for y in range(0, gray.shape[0] - cell + 1, cell):
        for x in range(0, gray.shape[1] - cell + 1, cell):
            if diff[y:y + cell, x:x + cell].mean() > 22:
                changed += 1
    return changed >= 4


def pans_changed(gray, cfg):
    """How many 50 px cells inside the two pan boxes differ from the saved empty photo;
    None = no empty photo saved yet (--learn-empty)."""
    if not os.path.exists(EMPTY_REF_PATH):
        return None
    ref = cv2.imread(EMPTY_REF_PATH, cv2.IMREAD_GRAYSCALE)
    if ref is None or ref.shape != gray.shape:
        return None
    a = cv2.GaussianBlur(gray, (0, 0), 4).astype(np.float32)
    b = cv2.GaussianBlur(ref, (0, 0), 4).astype(np.float32)
    a *= (np.median(b) + 1.0) / (np.median(a) + 1.0)          # room lights brighter/dimmer
    diff = np.abs(a - b)
    cell, changed = 50, 0
    for x0, y0, x1, y1 in cfg["pan_boxes"]:
        for y in range(y0, y1 - cell + 1, cell):
            for x in range(x0, x1 - cell + 1, cell):
                if diff[y:y + cell, x:x + cell].mean() > 22:
                    changed += 1
    return changed


# --------------------------------------------------------------------------
# deciding: pure logic, no camera and no MQTT in here (see selftest)
# --------------------------------------------------------------------------
class ScaleJudge:
    """Feed it camera reads and Level changes; it calls emit(kind, value):
         ("credit", spice)   a spice was just credited (guess or sure)
         ("count", n)        credited total changed
         ("solved", None)    all spices credited
         ("yay", spice)      a correct spice is on a level scale -> needle to YAY
         ("log", text)
    """

    def __init__(self, cfg, emit):
        self.cfg = cfg
        self.emit = emit
        self.spices = list(cfg["spices"])
        self.reset(silent=True)

    def reset(self, silent=False):
        self.credited = {}            # spice -> {"sure": bool, "scores": {...}}
        self.level = False
        self.level_since = 0.0
        self.decided = False          # this level spell already handled
        self.reads = deque()          # (t, card, scores, loaded)
        self.hold = None              # spice just credited: wait for the pouch to leave
        self.last_card_t = 0.0
        self.solved = False
        if not silent:
            self.emit("count", 0)

    # ----- inputs -----
    def on_level(self, is_level, now):
        if is_level and not self.level:
            self.level_since = now
            self.decided = False
        self.level = is_level

    def on_read(self, now, card, scores, loaded=None):
        self.reads.append((now, card, dict(scores or {}), loaded))
        while self.reads and now - self.reads[0][0] > 30:
            self.reads.popleft()
        if card:
            self.last_card_t = now
        # pouch taken off (no label for a while) -> the next pouch may be credited
        if self.hold and now - self.last_card_t >= self.cfg["pan_clear_s"]:
            self.hold = None
        self._tick(now)

    # ----- helpers -----
    def remaining(self):
        return [s for s in self.spices if s not in self.credited]

    def _window(self, now):
        t0 = self.level_since - self.cfg["pre_level_s"]
        # reads from before "level" only count back to the last moment no label was
        # in view: an older read belongs to the pouch that was on the scale before
        for t, card, _, _ in self.reads:
            if not card and t0 <= t < self.level_since:
                t0 = t
        return [r for r in self.reads if r[0] >= t0]

    def _summary(self, window):
        """-> (clear spice or None, best likeness per spice, label seen, loaded)"""
        votes, best = {}, {}
        card_seen, loaded = False, None
        for _, card, scores, ld in window:
            card_seen = card_seen or card
            if ld is not None:
                loaded = ld if loaded is None else (loaded or ld)
            for sp, s in scores.items():
                best[sp] = max(best.get(sp, 0.0), s)
            pick = clear_pick(scores, self.cfg)
            if pick:
                votes[pick] = votes.get(pick, 0) + 1
        clear = None
        if votes:
            top = max(votes, key=votes.get)
            others = sum(v for k, v in votes.items() if k != top)
            if votes[top] >= 2 and votes[top] > 2 * others:
                clear = top
        return clear, best, card_seen, loaded

    def _credit(self, spice, sure, scores, why):
        self.credited[spice] = {"sure": sure, "scores": dict(scores)}
        self.hold = spice
        self.decided = True
        self.emit("log", "%s CORRECT (%s) - %d of %d" % (spice, why, len(self.credited), len(self.spices)))
        self.emit("credit", spice)
        self.emit("yay", spice)
        self.emit("count", len(self.credited))
        if len(self.credited) == len(self.spices) and not self.solved:
            self.solved = True
            self.emit("solved", None)

    def _best_remaining(self, scores, exclude=()):
        rem = [s for s in self.remaining() if s not in exclude]
        if not rem:
            return None
        # most label-like first; with no evidence at all keep the listed order
        return max(rem, key=lambda s: (scores.get(s, 0.0), -self.spices.index(s)))

    # ----- the decision -----
    def _tick(self, now):
        if not self.level or self.decided or self.solved:
            return
        clear, best, card_seen, loaded = self._summary(self._window(now))
        waited = now - self.level_since >= self.cfg["decide_wait_s"]

        if clear:
            entry = self.credited.get(clear)
            if entry is None:
                self._credit(clear, True, best, "label read clearly, scale level")
            elif entry["sure"] or self.hold == clear:
                self.decided = True
                self.emit("log", "%s is level again - already counted" % clear)
                self.emit("yay", clear)
            else:
                # this spice was credited earlier on a GUESS
                if entry["scores"].get(clear, 0.0) >= self.cfg["guess_support"]:
                    entry["sure"] = True              # the guess had good support: same pouch weighed again
                    self.decided = True
                    self.emit("log", "%s is level again - already counted (earlier guess confirmed)" % clear)
                    self.emit("yay", clear)
                else:
                    # weak guess, so the earlier pouch was really another spice: move that guess
                    moved = self._best_remaining(entry["scores"], exclude=(clear,))
                    if moved is None:
                        entry["sure"] = True
                        self.decided = True
                        return
                    self.credited[moved] = {"sure": False, "scores": entry["scores"]}
                    del self.credited[clear]
                    self.emit("log", "earlier guess '%s' must have been %s (now %s is read clearly)" % (clear, moved, clear))
                    self.emit("credit", moved)
                    self._credit(clear, True, best, "label read clearly, scale level")
            return

        if not waited:
            return                                    # keep looking a little longer

        # level for a while and no clear label -> deduce
        self.decided = True
        if self.hold:
            self.emit("log", "level again, same pouch still on the scale (%s) - not counted twice" % self.hold)
            return
        rem = self.remaining()
        if not rem:
            return
        if card_seen:
            guess = self._best_remaining(best)
            top = best.get(guess, 0.0)
            if len(rem) == 1:
                self._credit(guess, False, best, "label unclear, it is the only spice left")
                return
            runner = max([best.get(s, 0.0) for s in rem if s != guess] or [0.0])
            if top >= self.cfg["guess_min"] and top - runner >= self.cfg["guess_margin"]:
                self._credit(guess, False, best,
                             "label not perfectly clear but well ahead of the %d other spices left (likeness %.2f, next %.2f)"
                             % (len(rem) - 1, top, runner))
            else:
                # v1.4.0: a weak look-alike is NOT a spice. Nothing is credited; the pouch can
                # be counted on a later level spell once its label reads properly.
                self.emit("log", "scale level, label too unclear to name (best %s %.2f, next %.2f; needs %.2f and a lead of %.2f) "
                                 "- NOT counted (%d spices left: %s)"
                          % (guess, top, runner, self.cfg["guess_min"], self.cfg["guess_margin"], len(rem), ",".join(rem)))
        elif loaded and len(rem) == 1:
            self._credit(rem[0], False, best, "no label in view, scale loaded and level, only spice left")
        elif loaded:
            self.emit("log", "scale level and loaded but NO label in view - not counted (%d spices left: %s)"
                      % (len(rem), ",".join(rem)))
        # else: nothing seen on the scale = an empty scale hanging level: ignore


# --------------------------------------------------------------------------
# MQTT
# --------------------------------------------------------------------------
class ScaleCamMqtt:
    def __init__(self, cfg):
        import paho.mqtt.client as mqtt
        self.cfg = cfg
        self.root = cfg["root"]
        self.lock = threading.Lock()
        self.pending = []
        self.started = time.time()
        c = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id="ScaleCam")
        c.will_set(self.root + "vision/status", "OFFLINE", qos=1, retain=True)
        c.on_connect = self._on_connect
        c.on_message = self._on_message
        c.reconnect_delay_set(1, 10)
        c.connect_async(cfg["mqtt_host"], 1883, 30)
        c.loop_start()
        self.client = c

    def _on_connect(self, client, userdata, flags, rc, props=None):
        print("[mqtt] connected rc=%s" % rc, flush=True)
        for sub in ("message/Level", "command", "status", "vision/status"):
            client.subscribe(self.root + sub)
        with self.lock:
            self.pending.append(("__connected__", "", False))

    def _on_message(self, client, userdata, msg):
        with self.lock:
            self.pending.append((msg.topic[len(self.root):] if msg.topic.startswith(self.root) else msg.topic,
                                 msg.payload.decode("utf-8", "replace").strip(), bool(msg.retain)))

    def take(self):
        with self.lock:
            msgs, self.pending = self.pending, []
        return msgs

    def pub(self, sub, payload, retain=False):
        self.client.publish(self.root + sub, payload, qos=1 if retain else 0, retain=retain)

    def log(self, text):
        print(time.strftime("%H:%M:%S"), text, flush=True)
        self.pub("log", "ScaleCam: " + text)


def run_forever(cfg):
    book = LabelBook(cfg["spices"])
    mq = ScaleCamMqtt(cfg)
    solve = {"sent_at": 0.0, "confirmed": False}

    def emit(kind, value):
        if kind == "log":
            mq.log(value)
        elif kind == "credit":
            mq.pub(value, "true")
        elif kind == "count":
            mq.pub("message/SuccessCount", str(value))
        elif kind == "yay":
            mq.pub("command", "YAY")          # board swings the needle to YAY while the beam stays level
        elif kind == "solved":
            mq.log("ALL %d SPICES CORRECT - sending SOLVE to the scale" % len(cfg["spices"]))
            mq.pub("command", "SOLVE")
            solve["sent_at"], solve["confirmed"] = time.time(), False

    judge = ScaleJudge(cfg, emit)
    g = make_grabber(cfg)
    missing = [s for s in cfg["spices"] if s not in book.learned()]
    print("ScaleCam v%s watching the scale (%s)" % (VERSION, camera_name(cfg)), flush=True)
    seen_hist = deque(maxlen=3)
    seen_pub = None
    empty_hist = deque(maxlen=2)
    empty_state = None            # True = told the board EMPTY, False = told it LOADED
    empty_sent = 0.0
    hb = sa = 0.0
    last_stamp = 0.0

    while True:
        now = time.time()
        for topic, payload, retained in mq.take():
            up = payload.upper()
            if topic == "__connected__":
                mq.pub("vision/status", "ONLINE", retain=True)
                mq.pub("message/SuccessCount", str(len(judge.credited)))
                mq.log("v%s online, %d of %d credited%s" % (
                    VERSION, len(judge.credited), len(cfg["spices"]),
                    "" if not missing else " - NO SAVED LABEL for: " + ",".join(missing)))
            elif topic == "message/Level":
                judge.on_level(up == "TRUE", now)
            elif topic == "command":
                # M3 sends every command retained: a retained PUZZLE_RESET replayed when we
                # reconnect must not wipe the credits in the middle of a game
                if up == "PUZZLE_RESET" and not retained:
                    judge.reset()
                    solve["sent_at"] = 0.0
                    mq.log("PUZZLE_RESET -> all credits cleared")
            elif topic == "status":
                if up == "SOLVED":
                    solve["confirmed"] = True
            elif topic == "vision/status":
                if payload != "ONLINE":               # wiped by the retained sweep, or an old last-will
                    mq.pub("vision/status", "ONLINE", retain=True)

        # the scale board did not answer SOLVE (offline?) -> say SOLVED ourselves, same message, not retained
        if solve["sent_at"] and not solve["confirmed"] and now - solve["sent_at"] > 3.0:
            mq.pub("status", "SOLVED")
            mq.log("scale board did not confirm SOLVE - published SOLVED for it")
            solve["confirmed"] = True

        frame = g.latest(timeout=1.0)
        cam_ok = frame is not None
        if cam_ok and g.stamp != last_stamp:
            last_stamp = g.stamp
            r = read_frame(frame, cfg, book)
            is_card = bool(r["card"]) and max(r["scores"].values(), default=0.0) >= cfg["card_min"]
            scores = r["scores"] if is_card else {}
            loaded = loaded_vs_empty(r["gray"]) if judge.level and not is_card else None
            judge.on_read(now, is_card, scores, loaded)
            seen = clear_pick(scores, cfg) or ("unclear" if is_card else "none")
            seen_hist.append(seen)
            # nothing on either pan -> tell the board, so the needle rests in the middle
            pc = None if is_card else pans_changed(r["gray"], cfg)
            empty_hist.append(pc is not None and pc < cfg["pan_changed_cells"])
            now_empty = all(empty_hist) if len(empty_hist) == 2 else None
            if now_empty is True and (empty_state is not True or now - empty_sent >= cfg["empty_resend_s"]):
                mq.pub("command", "EMPTY")
                empty_state, empty_sent = True, now
            elif empty_state is True and not empty_hist[-1]:
                mq.pub("command", "LOADED")       # one look is enough to start following again
                empty_state = False
            if len(seen_hist) == 3 and len(set(seen_hist)) == 1 and seen != seen_pub:
                seen_pub = seen
                mq.pub("message/Spice", seen)

        if now - hb >= HEARTBEAT_S:
            hb = now
            mq.pub("vision/heartbeat", json.dumps({
                "camera": "ok" if cam_ok else "no_frame", "source": cfg["camera_source"],
                "sees": seen_pub, "level": judge.level,
                "credited": list(judge.credited), "guessed": [s for s, e in judge.credited.items() if not e["sure"]],
                "count": len(judge.credited), "solved": judge.solved,
                "labels_saved": book.learned(), "v": VERSION}))
        if now - sa >= STATUS_REASSERT_S:
            sa = now
            mq.pub("vision/status", "ONLINE", retain=True)
        time.sleep(cfg["interval"])


# --------------------------------------------------------------------------
# tools
# --------------------------------------------------------------------------
def draw_debug(frame, cfg, r, path):
    x0, y0, x1, y1 = cfg["roi"]
    img = frame.copy()
    cv2.rectangle(img, (x0, y0), (x1, y1), (0, 255, 255), 3)
    for ix0, iy0, ix1, iy1 in cfg.get("ignore", []):
        cv2.rectangle(img, (x0 + ix0, y0 + iy0), (x0 + ix1, y0 + iy1), (0, 0, 255), 3)
    for c in r["cards"]:
        q = (c["quad"] + [x0, y0]).astype(np.int32)
        cv2.polylines(img, [q], True, (0, 255, 0), 4)
        pick = clear_pick(c.get("scores", {}), cfg)
        txt = pick or "unclear"
        if c.get("scores"):
            txt += " " + " ".join("%s %.2f" % (k[:3], v) for k, v in sorted(c["scores"].items(), key=lambda kv: -kv[1]))
        org = (max(10, int(q[:, 0].min()) - 300), int(q[:, 1].min()) - 20)
        cv2.putText(img, txt, org, cv2.FONT_HERSHEY_SIMPLEX, 1.2, (0, 0, 0), 6)
        cv2.putText(img, txt, org, cv2.FONT_HERSHEY_SIMPLEX, 1.2, (255, 255, 255), 2)
    cv2.imwrite(path, img[max(0, y0 - 200):y1 + 20, max(0, x0 - 350):x1 + 350])
    print("debug image:", path)


def run_once(cfg, debug):
    book = LabelBook(cfg["spices"])
    frame = grab_settled(cfg)
    r = read_frame(frame, cfg, book)
    print("saved labels:", ",".join(book.learned()) or "NONE")
    print("label cards in view:", len(r["cards"]))
    for i, c in enumerate(r["cards"]):
        print("  card %d at %s -> %s  %s" % (
            i + 1, [round(v) for v in c["center"]], clear_pick(c["scores"], cfg) or "unclear",
            {k: round(v, 2) for k, v in sorted(c["scores"].items(), key=lambda kv: -kv[1])}))
    print("loaded vs empty photo:", loaded_vs_empty(r["gray"]))
    print("pan cells changed vs empty photo:", pans_changed(r["gray"], cfg), "(empty = under %d)" % cfg["pan_changed_cells"])
    if debug:
        draw_debug(frame, cfg, r, os.path.join(HERE, "scale_debug.jpg"))


def learn(cfg, spice, add):
    if spice not in cfg["spices"]:
        sys.exit("unknown spice %r - use one of %s" % (spice, ", ".join(cfg["spices"])))
    frame = grab_settled(cfg)
    cards = find_cards(roi_gray(frame, cfg), cfg)
    if len(cards) != 1:
        sys.exit("need exactly ONE label card in view, found %d - put only the %s pouch on the scale, label up"
                 % (len(cards), spice))
    os.makedirs(LABEL_DIR, exist_ok=True)
    path = os.path.join(LABEL_DIR, spice + ".png")
    if add:
        n = 2
        while os.path.exists(os.path.join(LABEL_DIR, "%s_%d.png" % (spice, n))):
            n += 1
        path = os.path.join(LABEL_DIR, "%s_%d.png" % (spice, n))
    cv2.imwrite(path, cards[0]["img"])
    print("saved", path)
    book = LabelBook(cfg["spices"])
    s = book.scores(cards[0]["img"])
    print("check (this label vs every saved label):", {k: round(v, 2) for k, v in sorted(s.items(), key=lambda kv: -kv[1])})
    others = [v for k, v in s.items() if k != spice]
    if others and max(others) > cfg["clear_score"] - cfg["clear_margin"]:
        print("WARNING: this label also looks a lot like another saved label - check the photos in", LABEL_DIR)


def learn_empty(cfg):
    frame = grab_settled(cfg)
    cv2.imwrite(EMPTY_REF_PATH, roi_gray(frame, cfg))
    print("saved", EMPTY_REF_PATH, "(the scale must have been EMPTY and LEVEL)")


def selftest():
    """The deciding rules, with made-up camera reads. No camera, no MQTT."""
    cfg = dict(DEFAULT_CONFIG)

    def play(steps):
        out = []
        j = ScaleJudge(cfg, lambda k, v: out.append((k, v)))
        t = 1000.0
        for kind, val in steps:
            if kind == "level":
                j.on_level(val, t)
            elif kind == "see":                       # val = (seconds, card, scores[, loaded])
                secs, card, scores = val[0], val[1], val[2]
                loaded = val[3] if len(val) > 3 else None
                for _ in range(int(secs / 0.3)):
                    t += 0.3
                    j.on_read(t, card, scores, loaded)
        return j, [v for k, v in out if k == "credit"], out

    clearV = {"Vanilla": 0.8, "Cloves": 0.2, "Yeast": 0.1, "Molasses": 0.15, "SugarCane": 0.1}
    clearC = {"Cloves": 0.8, "Vanilla": 0.2}
    fuzzyY = {"Yeast": 0.38, "Cloves": 0.3, "Vanilla": 0.36, "Molasses": 0.2, "SugarCane": 0.2}
    # not "clear" (Vanilla is within 0.10) but well ahead of every spice that is still left
    strongY = {"Yeast": 0.47, "Cloves": 0.3, "Vanilla": 0.44, "Molasses": 0.2, "SugarCane": 0.2}
    none = (3, False, {})

    # 1 clear label + level = credit, once
    j, cr, _ = play([("see", (2, True, clearV)), ("level", True), ("see", (1, True, clearV)),
                     ("level", False), ("level", True), ("see", (4, True, clearV))])
    assert cr == ["Vanilla"], cr
    # 2 a spice seen but never level = nothing
    j, cr, _ = play([("see", (5, True, clearV))])
    assert cr == [], cr
    # 3 empty scale hanging level = nothing
    j, cr, _ = play([("level", True), ("see", (5, False, {}, False))])
    assert cr == [], cr
    # 4 unclear label but well ahead of the spices left: never a spice already played
    j, cr, _ = play([("level", True), ("see", (1, True, clearV)), ("level", False), ("see", none),
                     ("level", True), ("see", (4, True, strongY))])
    assert cr == ["Vanilla", "Yeast"], cr           # Vanilla (0.44) is out: already played
    # 4b the same with a WEAK look-alike (0.38): nothing more is credited
    j, cr, out = play([("level", True), ("see", (1, True, clearV)), ("level", False), ("see", none),
                       ("level", True), ("see", (4, True, fuzzyY))])
    assert cr == ["Vanilla"], cr
    assert any(k == "log" and "NOT counted" in v for k, v in out), out
    strong2 = {"Yeast": 0.47, "Cloves": 0.3, "Vanilla": 0.3, "Molasses": 0.2, "SugarCane": 0.2}
    # 5 unclear label, same pouch bumped off level and back = not counted twice
    j, cr, _ = play([("level", True), ("see", (4, True, strong2)), ("level", False), ("see", (1, True, strong2)),
                     ("level", True), ("see", (4, True, strong2))])
    assert len(cr) == 1, cr
    # 6 last spice left, label hidden, scale loaded = that spice
    steps = []
    for sp in ("Vanilla", "Cloves", "Yeast", "Molasses"):
        steps += [("level", True), ("see", (1, True, {sp: 0.8})), ("level", False), ("see", none)]
    steps += [("level", True), ("see", (4, False, {}, True))]
    j, cr, out = play(steps)
    assert cr[-1] == "SugarCane" and ("solved", None) in out, cr
    # 7 a label-shaped patch that looks like nothing (0.05) is never a spice; a clear read after it counts
    blind = {"Cloves": 0.05, "Yeast": 0.04}
    j, cr, _ = play([("level", True), ("see", (4, True, blind)), ("level", False), ("see", none),
                     ("level", True), ("see", (1, True, clearC))])
    assert cr == ["Cloves"] and j.credited["Cloves"]["sure"], (cr, j.credited)
    # 8 the 11-26 game: Vanilla + SugarCane played, then an unclear label whose best match is Yeast 0.36
    game = {"Yeast": 0.36, "Molasses": 0.30, "Cloves": 0.28, "Vanilla": 0.2, "SugarCane": 0.2}
    j, cr, out = play([("level", True), ("see", (1, True, clearV)), ("level", False), ("see", none),
                       ("level", True), ("see", (1, True, {"SugarCane": 0.8})), ("level", False), ("see", none),
                       ("level", True), ("see", (5, True, game))])
    assert cr == ["Vanilla", "SugarCane"], cr       # Yeast is NOT credited on 0.36
    assert not any(k == "count" and v == 3 for k, v in out), out
    # 9 strong enough but two spices left look alike (lead under 0.10) = not counted
    twins = {"Yeast": 0.50, "Cloves": 0.46}
    j, cr, _ = play([("level", True), ("see", (5, True, twins))])
    assert cr == [], cr
    # 10 an earlier strong guess, the same spice then read clearly = still one credit
    j, cr, _ = play([("level", True), ("see", (4, True, strong2)), ("level", False), ("see", none),
                     ("level", True), ("see", (1, True, {"Yeast": 0.8}))])
    assert cr == ["Yeast"], cr
    print("selftest OK (11 cases)")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--learn", metavar="SPICE", help="save the label now on the scale as this spice")
    ap.add_argument("--add", action="store_true", help="with --learn: keep the old photo, add another")
    ap.add_argument("--learn-empty", action="store_true", help="scale EMPTY and LEVEL: save the empty photo")
    ap.add_argument("--once", action="store_true")
    ap.add_argument("--debug", action="store_true", help="with --once: save scale_debug.jpg")
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--test-root", help="use this MQTT root instead of MermaidsTale/BalancingScale/ (bench test)")
    ap.add_argument("--source", choices=["reolink", "board"],
                    help="which camera to look through (default: camera_source in the settings)")
    a = ap.parse_args()
    cfg = use_source(load_config(), a.source)
    if a.test_root:
        cfg["root"] = a.test_root.rstrip("/") + "/"
    if a.selftest:
        selftest()
    elif a.learn:
        learn(cfg, a.learn, a.add)
    elif a.learn_empty:
        learn_empty(cfg)
    elif a.once:
        run_once(cfg, a.debug)
    else:
        run_forever(cfg)


if __name__ == "__main__":
    main()
