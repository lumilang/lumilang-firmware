import lumilang
import math

def tap():
    lumilang.set(n=lumilang.get('n') + 1, word='hi', on=True, f=math.sin(1) * 3)
    lumilang.set('s.key', lumilang.get('s'))
    lumilang.emit('flapped', 2)

lumilang.on('tap', tap)
lumilang.on('a', lambda: lumilang.emit('a'))
lumilang.every(50, lambda: lumilang.set(t=lumilang.uptime(), h=lumilang.get('h'), q=lumilang.get('q'), u=lumilang.get('t')))
lumilang.on_frame(lambda ms: lumilang.set(ms=ms, n=lumilang.get('n')))
