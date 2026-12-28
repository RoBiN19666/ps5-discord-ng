#!/usr/bin/env python3
"""Live F12 concurrency probe for /api/watch/start.

Run while the console is online and a stream is currently live:

    python3 probes/watch_concurrency_test.py [base-url]

The probe starts two web-watch requests at the same time for the current
stream, verifies that the server serializes them (one starts, the other reports
busy/retry instead of both running), then stops the test watch.  It uses the
same no-password LAN policy as the panel: the CSRF header is sufficient.

Exit code 0 means at least one request started and neither request returned a
5xx/transport error; a second simultaneous start must be rejected or retried.
"""

import json
import sys
import threading
import urllib.error
import urllib.parse
import urllib.request

BASE = (sys.argv[1] if len(sys.argv) > 1 else "http://192.168.1.223:8099").rstrip("/")


def request(path, method="GET", body=None, timeout=15):
    req = urllib.request.Request(
        BASE + path,
        data=body,
        method=method,
        headers={
            "X-DNG-CSRF": "1",
            "Accept": "application/json",
        },
    )
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            raw = resp.read()
            try:
                data = json.loads(raw)
            except Exception:
                data = {"raw": raw.decode("utf-8", "replace")}
            return resp.status, data
    except urllib.error.HTTPError as e:
        raw = e.read()
        try:
            data = json.loads(raw)
        except Exception:
            data = {"raw": raw.decode("utf-8", "replace")}
        return e.code, data


def current_key():
    st, data = request("/api/watch/streams")
    if st != 200:
        raise RuntimeError("watch/streams HTTP %s: %r" % (st, data))
    for s in data.get("streams", []):
        if s.get("current") and s.get("key"):
            return s["key"]
    raise RuntimeError("no current stream; start a stream first")


def main():
    key = current_key()
    print("key:", key)
    results = [None, None]

    def worker(i):
        results[i] = request("/api/watch/start?key=" + urllib.parse.quote(key, safe="") +
                             "&native=0", method="POST")

    threads = [threading.Thread(target=worker, args=(i,)) for i in range(2)]
    for t in threads:
        t.start()
    for t in threads:
        t.join()

    for i, r in enumerate(results):
        print("start[%d]: %s %r" % (i, r[0], r[1]))

    ok = [r for r in results if r and r[0] == 200 and isinstance(r[1], dict) and r[1].get("ok")]
    rejected = [r for r in results if r and isinstance(r[1], dict) and
                (r[1].get("busy") or r[1].get("retry") or r[0] in (409, 423, 503))]
    if not ok:
        print("FAIL: no concurrent start succeeded")
        return 1
    if not rejected:
        print("FAIL: both concurrent starts were accepted (missing serialization)")
        return 1
    st, d = request("/api/watch/stop", method="POST")
    print("stop:", st, d)
    print("PASS: concurrent watch/start was serialized")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as e:
        print("ERROR:", e)
        sys.exit(2)
