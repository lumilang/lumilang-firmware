# What an app keeps

| What | How long |
|---|---|
| variables of the script, values set with `lumilang.set()` | until the app closes or the panel restarts |
| values in `lumilang.storage` (network, newer firmware) | until the app removes them, or the app itself is removed |
| a key for a service, stored by a person | until it is removed, or the app is |

## Values for the next time

`lumilang.storage` is a dict that is still there after a restart. This app counts how often it was opened:

```python new stored screen="opened = 2"
import lumilang

opened = lumilang.storage.get("opened", 0) + 1
lumilang.storage["opened"] = opened
lumilang.set(opened=opened)
```

- A value can be all that JSON can hold: a number, a text, `True`, `None`, a list or a dict of these. `storage["plan"]` raises `KeyError`
  when there is none, `storage.get("plan", default)` does not, and `del storage["plan"]` removes it.
- To change a stored dict or list, change yours and store it again. Changing the one you got back stores nothing.
- An app has 4,000 bytes, names included. A name has 1 to 15 bytes.
- Store a value when it has changed, not on a timer. Storing the same value again writes nothing. When the store is full, or the apps
  write too often, it raises `OSError` and the value before it stays.
- Only an installed app has a store. Be ready for a value that is gone: one that was damaged reads as missing.

An app on older firmware, or without the network, stores nothing. Write it so that it finds its state again when it opens: fetch what the
web knows, and set a first value for the rest.

## Keys and passwords

A person stores a key at the panel, for one app, under one name and for one address. The script asks for it by name:

```python
import lumilang

try:
    key = lumilang.secret("weather")
except OSError:
    lumilang.set(status="No key stored yet")
else:
    answer = lumilang.http.request("GET", "https://api.example.org/weather.json", auth=("bearer", key))
    print(answer.status)
    answer.close()
print(lumilang.get("status"))
```
```text
No key stored yet
```

- The script never sees the characters. `print(key)` shows only its name.
- The key goes only to the address it was stored for. Any other is refused before anything is sent.
- So an app can be shown, copied and shared without giving a key away.
