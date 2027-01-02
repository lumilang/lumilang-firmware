# What an app keeps

| What | How long |
|---|---|
| variables of the script, values set with `lumilang.set()` | until the app closes or the panel restarts |
| a key for a service, stored by a person | until it is removed, or the app is |

An app cannot store anything itself yet. Write it so that it finds its state again when it opens: fetch what the web knows, and set a
first value for the rest.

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
