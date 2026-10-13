#!/usr/bin/env python3
"""flappy - a Flappy-style game whose physics, pipes, collision and score are the document's own script.

    python3 plugin/caps/cap_python/flappy.py [--size 480x320]   print the document

One `shapes` widget draws the scene, every point read from state the script writes each frame;
a tap is the emit `flap`, which the script hears through lumilang.on() and which still goes
upstream. Nobody tapping, it plays itself; a crash shows the score, emits `flappy_score` and
goes back to playing itself. The script uses `lumilang` and `math` only, and the document is self-contained:
nothing of it is in an image. panel/test/qemu_python.py boots it. @req PLG-102
"""
import argparse
import json
import math

GROUND = 86
BIRD_X = 28
PIPE_W = 11
GAP = 14   # half the opening
PIPES = 3

SCRIPT = f"""
GROUND = {GROUND}
BIRD_X = {BIRD_X}
PIPE_W = {PIPE_W}
GAP = {GAP}
PIPES = {PIPES}
SPACING = 46
SPEED = 26
GRAVITY = 230
FLAP = -62
OVER_MS = 2600

seed = 1
def rand():
    global seed
    seed = (seed * 75 + 74) % 65537
    return seed / 65537

def gap_at():
    return 30 + rand() * 32

def fresh(mode):
    px = [70 + pipe * SPACING for pipe in range(PIPES)]
    return {{'by': 45, 'vy': 0, 'px': px, 'gy': [gap_at() for _ in px], 'gx': 0, 'score': 0,
            'passed': [False] * PIPES, 'mode': mode, 'over_at': 0}}

def hits(w):
    if w['by'] >= GROUND - 3:
        return True
    for pipe in range(PIPES):
        x = w['px'][pipe]
        if BIRD_X + 3 > x - 1 and BIRD_X - 3 < x + PIPE_W + 1 and abs(w['by'] - w['gy'][pipe]) > GAP - 3:
            return True
    return False

def step(w, dt, now):
    if w['mode'] == 'over':
        w['vy'] = min(w['vy'] + GRAVITY * dt, 120)
        w['by'] = min(GROUND - 3, w['by'] + w['vy'] * dt)
        return fresh('auto') if now - w['over_at'] > OVER_MS else w
    for pipe in range(PIPES):
        w['px'][pipe] -= SPEED * dt
        if w['px'][pipe] < -PIPE_W - 2:
            w['px'][pipe] = max(w['px']) + SPACING
            w['gy'][pipe] = gap_at()
            w['passed'][pipe] = False
        if not w['passed'][pipe] and w['px'][pipe] + PIPE_W < BIRD_X:
            w['passed'][pipe] = True
            w['score'] += 1
    w['gx'] = (w['gx'] + SPEED * dt) % 9
    if w['mode'] == 'auto':
        ahead = [pipe for pipe in range(PIPES) if w['px'][pipe] + PIPE_W > BIRD_X - 4]
        aim = min(ahead, key=lambda pipe: w['px'][pipe]) if ahead else None
        if w['by'] > (w['gy'][aim] + 5 if aim is not None else 50) and w['vy'] > -10:
            w['vy'] = FLAP
    w['vy'] = min(w['vy'] + GRAVITY * dt, 120)
    w['by'] += w['vy'] * dt
    if w['by'] < 3:
        w['by'] = 3
        w['vy'] = 0
    if w['mode'] == 'play' and hits(w):
        w['mode'] = 'over'
        w['over_at'] = now
        lumilang.emit('flappy_score', w['score'])
    return w

def tenth(value):
    return round(value * 10) / 10

def show(w):
    state = {{'by': tenth(w['by']), 'ba': int(max(-25, min(70, w['vy'] * 0.9))), 'gx': tenth(w['gx']),
             'score': '' if w['mode'] == 'auto' else str(w['score']),
             'hint': 'Score ' + str(w['score']) if w['mode'] == 'over' else 'Tap to flap',
             'show_hint': 0 if w['mode'] == 'play' else 1}}
    for pipe in range(PIPES):
        state['px' + str(pipe)] = tenth(w['px'][pipe])
        state['gy' + str(pipe)] = tenth(w['gy'][pipe])
    lumilang.set(**state)

world = fresh('auto')
last = lumilang.uptime()

def tick():
    global world, last
    now = lumilang.uptime()
    world = step(world, min(0.1, (now - last) / 1000), now)
    last = now
    show(world)

def flap():
    global world
    if world['mode'] == 'over':
        return
    if world['mode'] == 'auto':
        by = world['by']
        world = fresh('play')
        world['by'] = by
    world['vy'] = FLAP

lumilang.on('flap', flap)
lumilang.every(40, tick)
show(world)
"""


def document(width: int, height: int) -> dict:
    """The game for a glass of `width` x `height` pixels: the bird is drawn in pixels, so it stays round."""
    scale_x, scale_y = 100 / width, 100 / height

    def bird(dx: int, dy: int) -> dict:
        return {"x": {"expr": f"{BIRD_X} + ({dx} * cos(ba) - {dy} * sin(ba)) * {scale_x:.4f}"},
                "y": {"expr": f"by + ({dx} * sin(ba) + {dy} * cos(ba)) * {scale_y:.4f}"}}

    radius = round(min(width, height) * 0.04) + 4

    def ring(count: int, across: int, down: int, left: int = 0, top: int = 0) -> list:
        return [bird(round(left + across * math.cos(corner * 2 * math.pi / count)),
                     round(top + down * math.sin(corner * 2 * math.pi / count))) for corner in range(count)]

    def shape(look: str, points: list) -> dict:
        return {"type": "polygon", "class": look, "width": "100%", "height": "100%", "points": points}

    def value(v):
        return v if isinstance(v, (int, float)) else {"expr": v}

    def rect(look: str, left, top, right, bottom) -> dict:
        corners = [(left, top), (right, top), (right, bottom), (left, bottom)]
        return shape(look, [{"x": value(x), "y": value(y)} for x, y in corners])

    def plain(points: list) -> list:
        return [{"x": x, "y": y} for x, y in points]

    pipes = []
    for pipe in range(PIPES):
        across, gap = f"px{pipe}", f"gy{pipe}"
        pipes += [rect("pipe", across, 0, f"{across} + {PIPE_W}", f"{gap} - {GAP + 5}"),
                  rect("lip", f"{across} - 1", f"{gap} - {GAP + 5}", f"{across} + {PIPE_W + 1}", f"{gap} - {GAP}"),
                  rect("pipe", across, f"{gap} + {GAP + 5}", f"{across} + {PIPE_W}", GROUND),
                  rect("lip", f"{across} - 1", f"{gap} + {GAP}", f"{across} + {PIPE_W + 1}", f"{gap} + {GAP + 5}")]
    stripes = [shape("stripe", [{"x": {"expr": f"{left} - gx"}, "y": y} for left, y in
                                [(stripe * 9, GROUND), (stripe * 9 + 4, GROUND), (stripe * 9 + 2.5, GROUND + 3),
                                 (stripe * 9 - 1.5, GROUND + 3)]]) for stripe in range(13)]
    part = round(radius * 0.3), round(radius * 0.15), round(radius * 0.6), round(radius * 0.5)
    return {
        "lumilang": 1,
        "id": "flappy",
        "classes": {
            "sky": {"background_color": "#4ec0ca", "gradient_to": "#c4f0f2", "gradient_direction": "to_bottom"},
            "cloud": {"fill_color": "#eafbfc"},
            "city": {"fill_color": "#a5e3c8"},
            "pipe": {"fill_color": "#74bf2e", "stroke_color": "#3f6b17", "stroke_width": 2},
            "lip": {"fill_color": "#8fd93f", "stroke_color": "#3f6b17", "stroke_width": 2},
            "ground": {"fill_color": "#ded895"},
            "grass": {"fill_color": "#73bf2e"},
            "stripe": {"fill_color": "#9ee04f"},
            "body": {"fill_color": "#f8d02c", "stroke_color": "#5a3a12", "stroke_width": 2},
            "wing": {"fill_color": "#fff6c2", "stroke_color": "#5a3a12", "stroke_width": 1},
            "eye": {"fill_color": "#ffffff", "stroke_color": "#5a3a12", "stroke_width": 1},
            "pupil": {"fill_color": "#202020"},
            "beak": {"fill_color": "#f2701f", "stroke_color": "#5a3a12", "stroke_width": 1},
            "score": {"color": "#ffffff", "font": "display"},
            "hint": {"color": "#ffffff", "font": "title"},
        },
        "script": SCRIPT,
        "root": {
            "type": "box", "id": "game", "class": "sky", "width": "fill", "height": "fill",
            "on": {"tap": "flap"},
            "children": [
                {"type": "shapes", "id": "scene", "width": "fill", "height": "fill", "children": [
                    shape("cloud", plain([[6, 64], [12, 58], [19, 60], [24, 55], [31, 59], [36, 64]])),
                    shape("cloud", plain([[58, 66], [64, 60], [71, 61], [77, 56], [86, 60], [92, 66]])),
                    shape("city", plain([[0, 86], [0, 72], [8, 72], [8, 66], [16, 66], [16, 75], [27, 75], [27, 63],
                                         [36, 63], [36, 74], [52, 74], [52, 67], [63, 67], [63, 76], [100, 76],
                                         [100, 86]])),
                    *pipes,
                    rect("ground", 0, GROUND, 100, 100),
                    rect("grass", 0, GROUND, 100, GROUND + 3),
                    *stripes,
                    shape("body", ring(10, radius, round(radius * 0.82))),
                    shape("wing", [bird(-radius, -part[0]), bird(-part[1], 0), bird(-part[2], part[3])]),
                    shape("eye", ring(8, round(radius * 0.36), round(radius * 0.36), round(radius * 0.38),
                                      -round(radius * 0.32))),
                    shape("pupil", ring(4, max(2, round(radius * 0.12)), max(2, round(radius * 0.12)),
                                        round(radius * 0.52), -round(radius * 0.3))),
                    shape("beak", [bird(round(radius * 0.6), round(radius * 0.05)),
                                   bird(round(radius * 1.45), round(radius * 0.25)), bird(part[2], part[3])]),
                ]},
                {"type": "label", "id": "score", "class": "score", "text": {"$": "score"}, "at": [50, 13]},
                {"type": "label", "id": "hint", "class": "hint", "text": {"$": "hint"}, "at": [50, 38],
                 "hidden": {"$": "show_hint", "eq": 0}},
            ],
        },
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--size", default="480x320", help="the glass, WxH pixels")
    width, height = (int(side) for side in parser.parse_args().size.split("x"))
    print(json.dumps(document(width, height), indent=1))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
