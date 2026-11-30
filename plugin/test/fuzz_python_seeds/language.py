import lumilang


class Bird(object):
    def __init__(self, name):
        super().__init__()
        self.name = name

    def __repr__(self):
        return '{!r}:{}'.format(self.name, len(self.name))

    def __eq__(self, other):
        return self.name == other.name


def walk(limit):
    for step in range(limit):
        yield step, str(step) * 2


flock = [Bird(text) for _, text in walk(4)]
lumilang.set(n=len(repr(flock)), same=flock[0] == flock[1], j=', '.join(['a', 'b']))
try:
    {}['missing']
except KeyError as error:
    lumilang.set(e=str(error))
finally:
    flock.sort(key=lambda bird: bird.name)
    del flock[1:]
