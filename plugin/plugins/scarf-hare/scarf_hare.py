# Scarf Hare's script, run by the python capability (MicroPython, `lumilang` and `math` only). @req PLG-103
# A snow hare runs through the night; a tap jumps over tree stumps, boulders and young firs.
# Lengths are in hundredths of the glass's short side, obstacles measured from the hare; generate.py draws them.
import math

import lumilang

WIDTHS = (8, 10, 9)     # stump, boulder, fir
REACH = 4               # half the hare's body, a little forgiving
JUMP = 165
GRAVITY = 440
SPEED = 42              # per second at the start
FASTEST = 70
OVER_MS = 2600
EARLY_MS = 150          # a tap this long before landing still jumps

seed = 1


def random_fraction():
    global seed
    seed = (seed * 75 + 74) % 65537
    return seed / 65537


def height_at():
    return 8 + random_fraction() * 5


def fresh(mode):
    across = [90, 185, 280]
    return {"up": 0, "speed": 0, "across": across, "high": [height_at() for _ in across], "run": 0,
            "score": 0, "passed": [False] * 3, "mode": mode, "over_at": 0, "wanted": -EARLY_MS}


def pace(world):
    return min(FASTEST, SPEED + world["score"])


def hits(world):
    for slot in range(3):
        near = abs(world["across"][slot]) < WIDTHS[slot] / 2 + REACH
        if near and world["up"] < world["high"][slot] - 2:
            return True
    return False


def move(world, seconds):
    travelled = pace(world) * seconds
    world["run"] += travelled
    for slot in range(3):
        world["across"][slot] -= travelled
        if world["across"][slot] < -60:
            world["across"][slot] = max(world["across"]) + 75 + random_fraction() * 40
            world["high"][slot] = height_at()
            world["passed"][slot] = False
        if not world["passed"][slot] and world["across"][slot] < -REACH - WIDTHS[slot] / 2:
            world["passed"][slot] = True
            world["score"] += 1


def rise(world, seconds, now):
    if world["up"] == 0 and world["speed"] <= 0:
        return
    world["speed"] -= GRAVITY * seconds
    world["up"] = max(0, world["up"] + world["speed"] * seconds)
    if world["up"] == 0:
        world["speed"] = JUMP if now - world["wanted"] < EARLY_MS else 0
        world["wanted"] = -EARLY_MS


def autopilot(world):
    lead = pace(world) * JUMP / GRAVITY    # across covered while rising
    if world["up"] == 0 and any(0 < left <= lead for left in world["across"]):
        world["speed"] = JUMP


def step(world, seconds, now):
    if world["mode"] == "over":
        return fresh("auto") if now - world["over_at"] > OVER_MS else world
    move(world, seconds)
    if world["mode"] == "auto":
        autopilot(world)
    rise(world, seconds, now)
    if world["mode"] == "play" and hits(world):
        world["mode"] = "over"
        world["over_at"] = now
        lumilang.emit("hare_score", world["score"])
    return world


def tenth(value):
    return round(value * 10) / 10


def show(world):
    over = world["mode"] == "over"
    stride = 2.5 if world["up"] else 2 * math.sin(world["run"] * 0.5)
    state = {"jy": tenth(world["up"]), "lg": tenth(stride), "fl": tenth(math.sin(world["run"] * 0.3)),
             "gx": tenth(world["run"] % 20), "score": "" if world["mode"] == "auto" else str(world["score"]),
             "hint": "Score " + str(world["score"]) if over else "Tap to jump",
             "show_hint": 0 if world["mode"] == "play" else 1}
    for slot in range(3):
        state["ox" + str(slot)] = tenth(world["across"][slot])
        state["oh" + str(slot)] = tenth(world["high"][slot])
    lumilang.set(**state)


current = fresh("auto")
last = lumilang.uptime()


def tick():
    global current, last
    now = lumilang.uptime()
    current = step(current, min(0.1, (now - last) / 1000), now)
    last = now
    show(current)


def jump():
    global current
    if current["mode"] == "over":
        return
    if current["mode"] == "auto":
        up, speed = current["up"], current["speed"]
        current = fresh("play")
        current["up"], current["speed"] = up, speed
    if current["up"] == 0:
        current["speed"] = JUMP
    else:
        current["wanted"] = lumilang.uptime()


lumilang.on("jump", jump)
lumilang.every(40, tick)
show(current)
