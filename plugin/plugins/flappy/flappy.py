# Flappy's script, run by the python capability (MicroPython, `lumilang` and `math` only). @req PLG-103
# The world is in the glass's 0-100 units, x across, y down; generate.py draws the scene from these constants.
import lumilang

GROUND = 86
BIRD_X = 28
PIPE_WIDTH = 11
GAP = 14
PIPES = 3
SPACING = 46
SPEED = 26
GRAVITY = 230
FLAP = -62
OVER_MS = 2600

seed = 1


def random_fraction():
    global seed
    seed = (seed * 75 + 74) % 65537
    return seed / 65537


def gap_at():
    return 30 + random_fraction() * 32


def fresh(mode):
    across = [70 + pipe * SPACING for pipe in range(PIPES)]
    return {"bird": 45, "speed": 0, "across": across, "gap": [gap_at() for _ in across], "ground": 0,
            "score": 0, "passed": [False] * PIPES, "mode": mode, "over_at": 0}


def hits(world):
    if world["bird"] >= GROUND - 3:
        return True
    for pipe in range(PIPES):
        left = world["across"][pipe]
        inside = BIRD_X + 3 > left - 1 and BIRD_X - 3 < left + PIPE_WIDTH + 1
        if inside and abs(world["bird"] - world["gap"][pipe]) > GAP - 3:
            return True
    return False


def fall(world, seconds):
    world["speed"] = min(world["speed"] + GRAVITY * seconds, 120)
    world["bird"] += world["speed"] * seconds


def move_pipes(world, seconds):
    for pipe in range(PIPES):
        world["across"][pipe] -= SPEED * seconds
        if world["across"][pipe] < -PIPE_WIDTH - 2:
            world["across"][pipe] = max(world["across"]) + SPACING
            world["gap"][pipe] = gap_at()
            world["passed"][pipe] = False
        if not world["passed"][pipe] and world["across"][pipe] + PIPE_WIDTH < BIRD_X:
            world["passed"][pipe] = True
            world["score"] += 1
    world["ground"] = (world["ground"] + SPEED * seconds) % 9


def autopilot(world):
    ahead = [pipe for pipe in range(PIPES) if world["across"][pipe] + PIPE_WIDTH > BIRD_X - 4]
    aim = min(ahead, key=lambda pipe: world["across"][pipe]) if ahead else None
    target = world["gap"][aim] + 5 if aim is not None else 50
    if world["bird"] > target and world["speed"] > -10:
        world["speed"] = FLAP


def step(world, seconds, now):
    if world["mode"] == "over":
        fall(world, seconds)
        world["bird"] = min(GROUND - 3, world["bird"])
        return fresh("auto") if now - world["over_at"] > OVER_MS else world
    move_pipes(world, seconds)
    if world["mode"] == "auto":
        autopilot(world)
    fall(world, seconds)
    if world["bird"] < 3:
        world["bird"] = 3
        world["speed"] = 0
    if world["mode"] == "play" and hits(world):
        world["mode"] = "over"
        world["over_at"] = now
        lumilang.emit("flappy_score", world["score"])
    return world


def tenth(value):
    return round(value * 10) / 10


def show(world):
    over = world["mode"] == "over"
    state = {"by": tenth(world["bird"]), "ba": int(max(-25, min(70, world["speed"] * 0.9))),
             "gx": tenth(world["ground"]), "score": "" if world["mode"] == "auto" else str(world["score"]),
             "hint": "Score " + str(world["score"]) if over else "Tap to flap",
             "show_hint": 0 if world["mode"] == "play" else 1}
    for pipe in range(PIPES):
        state["px" + str(pipe)] = tenth(world["across"][pipe])
        state["gy" + str(pipe)] = tenth(world["gap"][pipe])
    lumilang.set(**state)


current = fresh("auto")
last = lumilang.uptime()


def tick():
    global current, last
    now = lumilang.uptime()
    current = step(current, min(0.1, (now - last) / 1000), now)
    last = now
    show(current)


def flap():
    global current
    if current["mode"] == "over":
        return
    if current["mode"] == "auto":
        height = current["bird"]
        current = fresh("play")
        current["bird"] = height
    current["speed"] = FLAP


lumilang.on("flap", flap)
lumilang.every(40, tick)
show(current)
