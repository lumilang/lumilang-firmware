# Waiting without standing still

This page needs newer firmware and an app that may use the network ([what runs](what-runs.md)). On older firmware use `lumilang.every()`
and short steps.

While a plain function waits for a server, every other tap and timer of the app waits too. A function written with `async` does not hold
them up: at each `await` the app goes on with its other work.

```python new taps="refresh 400" screen="status = Done"
import asyncio, lumilang

async def refresh():
    lumilang.set(status="Working")
    await asyncio.sleep_ms(200)          # a request would stand here
    lumilang.set(status="Done")

lumilang.on("refresh", refresh)
```

- `lumilang.on()` and `lumilang.every()` take `async` functions as they are.
- While such a function still waits, a second tap on the same button does nothing. So a button cannot start the same work twice.
- `asyncio.run()` is not needed: after the top level the panel goes on with every task.

## Work that goes on by itself

```python new taps="400" screen="turns = 3"
import asyncio, lumilang

async def watch():
    for turn in range(3):
        lumilang.set(turns=turn + 1)
        await asyncio.sleep_ms(50)

asyncio.create_task(watch())
```

## Give up after a time

```python new
import asyncio

async def slow():
    await asyncio.sleep(10)

async def main():
    try:
        await asyncio.wait_for_ms(slow(), 100)
    except asyncio.TimeoutError:
        print("too slow")

asyncio.run(main())
```
```text
too slow
```

## Cancel

`task.cancel()` ends a task at the place where it waits. Tidy up in `finally`: it runs in every case.

```python new taps="start 50 stop 50" screen="busy = 0 | status = Cancelled"
import asyncio, lumilang

task = None

async def work():
    global task
    task = asyncio.current_task()
    lumilang.set(busy=1, status="Working")
    try:
        await asyncio.sleep(60)
        lumilang.set(status="Done")
    except asyncio.CancelledError:
        lumilang.set(status="Cancelled")
    finally:
        task = None
        lumilang.set(busy=0)

def stop():
    if task:
        task.cancel()

lumilang.on("start", work)
lumilang.on("stop", stop)
```

## Good to know

- From one `await` to the next a task may calculate for ten seconds at most. The screen goes on meanwhile.
- An error that a task does not catch can end the app. Catch inside the task what can go wrong there.
- This is MicroPython's own `asyncio`, with `Event`, `Lock` and `gather()`. It has no streams and no sockets.
