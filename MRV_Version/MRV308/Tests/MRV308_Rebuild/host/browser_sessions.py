"""MRV308_Rebuild - five independent browser sessions (WEB-02/04, test plan W-2..W-4).

STATUS: written offline 2026-12-03, not run.

Starts N SEPARATE browser processes (not tabs, not contexts of one process),
alternating Chromium and Firefox, opens the board UI in each and samples once
per second what each page actually displays. Optionally opens one extra client
to check the busy response (W-3).

UI contract this script relies on (to be implemented by the web page):
    document.body.dataset.sampleAgeMs  age of the displayed telemetry sample
    document.body.dataset.jobId        current job id ("" if none)
    document.body.dataset.jobState     current job state

    pip install playwright && python -m playwright install chromium firefox
    python browser_sessions.py --board 192.168.1.60 --minutes 30 --sessions 5 --extra
"""
import argparse
import asyncio
import csv
import json
import time
import urllib.error
import urllib.request
from pathlib import Path

from playwright.async_api import async_playwright

READ_STATE = """() => ({
  age: Number(document.body.dataset.sampleAgeMs ?? NaN),
  job: document.body.dataset.jobId ?? null,
  state: document.body.dataset.jobState ?? null
})"""


async def session(pw, idx, url, stop_at, rows, engine):
    browser = await getattr(pw, engine).launch()          # separate process per session
    page = await browser.new_page()
    resp = await page.goto(url, wait_until="load")
    status = resp.status if resp else None
    try:
        while time.time() < stop_at:
            t = time.time()
            try:
                s = await page.evaluate(READ_STATE)
            except Exception as e:                       # page crashed / navigation
                s = {"age": None, "job": None, "state": f"error: {e}"}
            rows.append({"t_unix": round(t, 3), "session": idx, "engine": engine,
                         "http_status": status, **s})
            await asyncio.sleep(max(0.0, 1.0 - (time.time() - t)))
    finally:
        await browser.close()


def extra_client(url):
    """W-3: a client beyond the slot budget must get HTTP 503 + Retry-After, not a reset."""
    try:
        with urllib.request.urlopen(url, timeout=5) as r:
            return {"status": r.status, "retry_after": r.headers.get("Retry-After"), "note": "accepted"}
    except urllib.error.HTTPError as e:
        return {"status": e.code, "retry_after": e.headers.get("Retry-After"), "note": "http error"}
    except Exception as e:                               # reset / timeout = FAIL for W-3
        return {"status": None, "retry_after": None, "note": f"transport failure: {e!r}"}


async def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--board", required=True)
    ap.add_argument("--minutes", type=float, default=30)
    ap.add_argument("--sessions", type=int, default=5)
    ap.add_argument("--max-age-ms", type=int, default=2000)
    ap.add_argument("--extra", action="store_true", help="also try a sixth client after 60 s")
    ap.add_argument("--out", default=f"../evidence/{time.strftime('%Y-%m-%d_%H%M%S')}_web")
    a = ap.parse_args()

    url = f"http://{a.board}/"
    out = Path(a.out); out.mkdir(parents=True, exist_ok=True)
    stop_at = time.time() + a.minutes * 60
    rows = []
    extra = None
    async with async_playwright() as pw:
        tasks = [asyncio.create_task(session(pw, i, url, stop_at, rows,
                                             "chromium" if i % 2 == 0 else "firefox"))
                 for i in range(a.sessions)]
        if a.extra:
            await asyncio.sleep(60)
            extra = await asyncio.to_thread(extra_client, url)
        await asyncio.gather(*tasks)

    with open(out / "samples.csv", "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
        w.writeheader(); w.writerows(rows)

    report = {"url": url, "sessions": a.sessions, "minutes": a.minutes, "extra_client": extra, "per_session": {}}
    ok = True
    for i in range(a.sessions):
        r = [x for x in rows if x["session"] == i]
        ages = [x["age"] for x in r if isinstance(x["age"], (int, float)) and x["age"] == x["age"]]
        bad = [x for x in r if not (isinstance(x["age"], (int, float)) and x["age"] == x["age"])
               or x["age"] > a.max_age_ms]
        report["per_session"][i] = {"samples": len(r), "max_age_ms": max(ages) if ages else None,
                                     "violations": len(bad), "job_ids_seen": sorted({x["job"] for x in r if x["job"]})}
        ok &= not bad and len(r) > 0
    if extra is not None:
        ok &= extra["status"] == 503 and extra["retry_after"] is not None
    report["pass"] = ok
    (out / "report.json").write_text(json.dumps(report, indent=2))
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    asyncio.run(main())
