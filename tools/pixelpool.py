#!/usr/bin/env python3
"""pixelpool - one byte string that holds many pictures, each once, overlapping where bytes agree.

A picture another one holds, or whose start another's end holds, points into that one: a shortest common superstring.
Pixels stay byte for byte; only where each picture starts changes. The problem is an asymmetric travelling salesman
over the overlap graph (the blank rows and columns round ink are what overlaps). A greedy chain gives the start, a
seeded local search improves it (`thorough`: it reaches the proven optimum of every glyph face, checked once against
an exact solver). Deterministic: own generator, fixed seed, a fixed number of rounds and no time limit.

Shared by tools/fontshare.py (a face's glyph_bitmap) and panel/main/images/mdigen.py (the icons' pixel buffers), so the
layout and its check exist once. layout() is the entry point.

@req UI-177
"""
SEED, GREEDY_STARTS, ROUNDS_PER_PICTURE, LONGEST_RUN = 1, 8, 4, 3
WORD = (1 << 64) - 1


class Random:
    """xorshift64*: the same numbers on every Python, which random's randrange does not promise."""

    def __init__(self, seed):
        self.state = (seed * 0x9E3779B97F4A7C15 + 0x1234567) & WORD or 1

    def below(self, bound):
        self.state ^= self.state >> 12
        self.state ^= (self.state << 25) & WORD
        self.state ^= self.state >> 27
        return ((self.state * 0x2545F4914F6CDD1D) & WORD) % bound

    def unit(self):
        return self.below(1 << 30) / (1 << 30)


def uncontained(pictures):
    """The distinct pictures no other holds, longest first."""
    kept = []
    for picture in sorted(set(pictures), key=lambda picture: (-len(picture), picture)):
        if not any(picture in other for other in kept):
            kept.append(picture)
    return kept


def overlaps(kept):
    """(out, follow): out[first][second] = the most bytes `first` ends with and `second` starts with, short of either
    whole; follow[second][first] is the same. Prefixes are keyed by hash, so memory stays linear in the bytes."""
    heads = {}
    for second, picture in enumerate(kept):
        for size in range(1, len(picture)):
            heads.setdefault(hash(picture[:size]), []).append(second)
    out = [{} for _ in kept]
    follow = [{} for _ in kept]
    for first, picture in enumerate(kept):
        for size in range(len(picture) - 1, 0, -1):
            tail = picture[-size:]
            for second in heads.get(hash(tail), ()):
                if second != first and second not in out[first] and kept[second].startswith(tail) and len(kept[second]) > size:
                    out[first][second] = follow[second][first] = size
    return out, follow


def greedy(out, noise=0.0, generator=None):
    """The order from joining the longest overlaps first (each picture used once at each end, no cycle); with noise a
    shorter overlap sometimes goes first."""
    arcs = sorted((-size - (noise * generator.unit() if noise else 0.0), first, second)
                  for first, row in enumerate(out) for second, size in row.items())
    after, before, chain_head, chain_tail = {}, {}, list(range(len(out))), list(range(len(out)))
    for _, first, second in arcs:
        if first not in after and second not in before and chain_head[first] != second:
            after[first], before[second] = second, first
            head, tail = chain_head[first], chain_tail[second]
            chain_tail[head], chain_head[tail] = tail, head
    order = []
    for start in range(len(out)):
        if start not in before:
            node = start
            while node is not None:
                order.append(node)
                node = after.get(node)
    return order


class Ring:
    """The pictures in order as a cycle closed through a dummy node (arcs to and from it share nothing), improved by
    moving runs of one to three pictures where they share more bytes."""

    def __init__(self, order, out, follow):
        self.out, self.follow, self.dummy = out, follow, len(out)
        ring = [self.dummy] + order
        self.after, self.before = [0] * (self.dummy + 1), [0] * (self.dummy + 1)
        for position, node in enumerate(ring):
            successor = ring[(position + 1) % len(ring)]
            self.after[node], self.before[successor] = successor, node

    def shared(self, first, second):
        return 0 if self.dummy in (first, second) else self.out[first].get(second, 0)

    def order(self):
        order, node = [], self.after[self.dummy]
        while node != self.dummy:
            order.append(node)
            node = self.after[node]
        return order

    def total(self):
        order = self.order()
        return sum(self.shared(first, second) for first, second in zip(order, order[1:]))

    def run(self, node, length):
        run = [node]
        while len(run) < length:
            node = self.after[node]
            if node == self.dummy:
                return None
            run.append(node)
        return run

    def move(self, run, anchor):
        """Take `run` out and put it between `anchor` and the node after it."""
        after, before = self.after, self.before
        previous, following = before[run[0]], after[run[-1]]
        after[previous], before[following] = following, previous
        anchor_next = after[anchor]
        after[anchor], before[run[0]] = run[0], anchor
        after[run[-1]], before[anchor_next] = anchor_next, run[-1]

    def improve(self, node, length):
        """Apply the best move of the run of `length` pictures from `node`; the bytes it saves, 0 if none."""
        run = self.run(node, length)
        if run is None:
            return 0
        shared, after, before = self.shared, self.after, self.before
        first, last = run[0], run[-1]
        previous, following = before[first], after[last]
        if previous == last or following == first:
            return 0
        inside = set(run)
        gain_out = shared(previous, following) - shared(previous, first) - shared(last, following)
        best, where = 0, None
        for anchor in ([earlier for earlier in self.follow[first] if earlier not in inside]
                       + [before[later] for later in self.out[last] if later not in inside] + [self.dummy]):
            if anchor in inside or anchor == previous or after[anchor] in inside:
                continue
            gain = gain_out + shared(anchor, first) + shared(last, after[anchor]) - shared(anchor, after[anchor])
            if gain > best:
                best, where = gain, anchor
        if where is not None:
            self.move(run, where)
        return best

    def settle(self, queue):
        """Improve around the pictures of `queue` until no move gains."""
        waiting, queue = set(queue), list(queue)
        while queue:
            node = queue.pop()
            waiting.discard(node)
            if node == self.dummy:
                continue
            for length in range(1, LONGEST_RUN + 1):
                if self.improve(node, length):
                    for near in (node, self.before[node], self.after[node]):
                        if near != self.dummy and near not in waiting:
                            waiting.add(near)
                            queue.append(near)
                    break


def shake(ring, generator, count):
    """Move a few random runs of `ring` to random places; the pictures it touched."""
    touched = []
    for _ in range(2 + generator.below(5)):
        run = ring.run(generator.below(count), 1 + generator.below(8))
        if run is None or len(run) >= count or ring.before[run[0]] == run[-1] or ring.after[run[-1]] == run[0]:
            continue
        anchor = generator.below(count)
        while anchor in run:
            anchor = generator.below(count)
        touched += [ring.before[run[0]], ring.after[run[-1]], anchor, ring.after[anchor]] + run
        ring.move(run, anchor)
    return touched


def search(kept, thorough):
    """The order of `kept` that shares the most bytes found: a greedy chain, settled; `thorough` adds noisy chains and
    then shakes of the best settled again, kept when no worse (a minute for the 177 icons to save 2 B, seconds for a face)."""
    out, follow = overlaps(kept)
    count, generator, best = len(kept), Random(SEED), None
    for attempt in range(GREEDY_STARTS if thorough else 1):
        ring = Ring(greedy(out, 0.0 if attempt == 0 else 0.5 + 1.5 * generator.unit(), generator), out, follow)
        ring.settle(range(count))
        if best is None or ring.total() > best[0]:
            best = (ring.total(), ring.order())
    total, order = best
    for _ in range(ROUNDS_PER_PICTURE * count if thorough else 0):
        ring = Ring(order, out, follow)
        ring.settle(shake(ring, generator, count))
        if ring.total() >= total:
            total, order = ring.total(), ring.order()
    return order, out


def superstring(pictures, thorough):
    """One byte string holding every picture."""
    kept = uncontained(pictures)
    if not kept:
        return b""
    order, out = search(kept, thorough)
    pool = bytearray(kept[order[0]])
    for previous, node in zip(order, order[1:]):
        pool += kept[node][out[previous].get(node, 0):]
    return bytes(pool)


def layout(pictures, thorough=False):
    """(pool, starts): `pictures` (bytes, an empty one allowed) laid out by superstring(), and each one's start in the
    pool. The layout check: every picture is read back from its start and must equal itself, or ValueError."""
    pool = superstring([picture for picture in pictures if picture], thorough)
    starts = [pool.find(picture) if picture else 0 for picture in pictures]
    for number, (picture, start) in enumerate(zip(pictures, starts)):
        if pool[start:start + len(picture)] != picture:
            raise ValueError(f"pixelpool: picture {number} is not at its start {start} in the pool")
    return pool, starts
