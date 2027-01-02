# The web

The app needs the network ([what runs](what-runs.md)). `fetch()` and `each()` need newer firmware; for older firmware see the end.

**Read an answer piece by piece.** A panel has little memory, and an answer from the web can have any size. Piece by piece, a page of
1 MB needs no more memory than one of 1 KB. Read a text whole only when you know that it is short.

## JSON, one thing at a time

`each(filter)` goes through an answer of any length and gives one result after the other. The filter is a small part of jq's language.

```python new
import asyncio, lumilang

async def main():
    async with lumilang.http.fetch("GET", "https://api.example.org/pulls.json") as answer:
        answer.raise_for_status()
        async for pull in answer.each(".items[] | {title, author: .user.login}"):
            print(pull["title"], "by", pull["author"])

asyncio.run(main())
```
```text
Brighter icons by mia
Fix the clock by jo
```

| Filter | Gives |
|---|---|
| `.count` | the value there, `None` when it is missing |
| `.items[]` or `.items[].id` | one result for each element |
| `.items[] \| {id, name: .user.login}` | a dict of each |

One result may have 16,384 bytes. A larger one raises an error that names the part of the filter.

## Any text, piece by piece

```python new
import asyncio, lumilang

async def main():
    answer = await lumilang.http.fetch("GET", "https://api.example.org/log.txt")
    lines = errors = 0
    rest = b""
    async for piece in answer:
        parts = (rest + piece).split(b"\n")
        rest = parts.pop()               # the line that is not whole yet
        for line in parts:
            lines += 1
            errors += line.startswith(b"ERROR")
    print(lines, "lines,", errors, "errors")

asyncio.run(main())
```
```text
2000 lines, 20 errors
```

A piece is bytes and can end anywhere, in the middle of a line or of an "ä". So join the rest of one piece to the next, as above, and
turn only whole lines into text: `str(line, "utf-8")`.

## A short answer, whole

```python new
import asyncio, lumilang

async def main():
    answer = await lumilang.http.fetch("GET", "https://api.example.org/weather.json")
    weather = await answer.json()
    print(weather["place"], weather["temperature"])

asyncio.run(main())
```
```text
Berlin 21.5
```

`await answer.text()` gives the text. Both take at most 16 KB and raise an error for more.

## Sending

```python new
import asyncio, json, lumilang

async def main():
    answer = await lumilang.http.fetch("POST", "https://api.example.org/echo", headers={"Content-Type": "application/json"},
                                       body=json.dumps({"light": "kitchen"}))
    print(answer.status, await answer.text())

asyncio.run(main())
```
```text
200 {"light": "kitchen"}
```

For a server that wants a sign-in, give `auth=("bearer", key)` or `auth=("basic", user, key)`. Get the key with `lumilang.secret()`
([what an app keeps](keeping.md)), never write it into the script.

## When it does not work

- No connection, an unknown name, a wrong certificate or a timeout raises `OSError`. Its text says which.
- An error from the server raises nothing by itself. Look at `answer.status`, or call `answer.raise_for_status()`: from 400 on it raises
  `lumilang.http.Error`, with the number in `.status`. This is an `OSError` too, so catch it first.
- A certificate is always checked. A device at home with a certificate it signed itself is reached only by `http://`, and then others in
  the same network can read along.

```python new
import asyncio, lumilang

async def load():
    try:
        async with lumilang.http.fetch("GET", "https://api.example.org/missing") as answer:
            answer.raise_for_status()
            print(await answer.text())
    except lumilang.http.Error as error:
        print("the server says", error.status)
    except OSError as error:
        print("no connection:", error)

asyncio.run(load())
```
```text
the server says 404
```

`async with` closes the answer however its block ends, also by an error.

Leave on the screen what was there before, say that it is old, and try again after a minute, then after five.

## On older firmware

`lumilang.http.request()` takes the same arguments and waits until the answer begins. Read it in pieces as well, and read one answer to
its end before the next request: a new request ends the one before.

```python
import lumilang

answer = lumilang.http.request("GET", "https://api.example.org/log.txt")
print("the server says", answer.status)
size = 0
while True:
    piece = answer.read(1024)
    if not piece:
        break
    size += len(piece)
answer.close()
print(size, "bytes")
```
```text
the server says 200
33980 bytes
```
