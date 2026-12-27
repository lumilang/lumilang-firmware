"""transient.read - an HTTPS body, asked again while the server says it is busy.

A public runner shares its address with many others, so raw.githubusercontent.com answers 429 or 503 now and then. Only those,
500, 502, 504 and a dropped connection are asked again, four times over about half a minute; any other answer is raised at once.
"""
import http.client
import time
import urllib.error
import urllib.request

BUSY = {429, 500, 502, 503, 504}
WAITS = (2, 5, 10, 15)


def read(url, timeout=60, waits=WAITS):
    for wait in (*waits, None):
        try:
            with urllib.request.urlopen(url, timeout=timeout) as response:
                return response.read()
        except urllib.error.HTTPError as error:
            if error.code not in BUSY or wait is None:
                raise
        except (OSError, http.client.HTTPException):
            if wait is None:
                raise
        time.sleep(wait)
