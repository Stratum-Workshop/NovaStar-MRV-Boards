"""MRV308_Rebuild - HTTP limits and slot recovery (test plan W-6, and the 503 part of W-3).

STATUS: written offline 2026-12-03, not run. Standard library only.

Each case opens its own TCP connection to the board, misbehaves, and records the status line
and how long the board took to close. After every case a normal GET /api/s must succeed
within --recover-s seconds ("slot freed"). Limits come from fw/http.c and fw/main.c:
  request line <= 63 chars -> 414; head <= 4096 bytes and <= 40 lines -> 431;
  POST body <= 256 -> 413; request not complete within 10 s -> 408 (slowloris);
  TCP idle close 30 s (FR_TCP_IDLE low half); 6 HTTP slots, a 7th connection -> FPGA 503.

  python http_abuse.py --board 192.168.1.57
"""
import argparse
import json
import socket
import time

from boardlib import evidence, stamp, write_json

PORT = 80


def connect(board, timeout=5):
    s = socket.create_connection((board, PORT), timeout=timeout)
    s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    return s


def read_response(s, timeout):
    """Status code, headers text, whether the peer closed, seconds until close (or None)."""
    s.settimeout(timeout)
    t0, buf, closed = time.monotonic(), b"", False
    while True:
        try:
            chunk = s.recv(4096)
        except socket.timeout:
            break
        except (ConnectionResetError, ConnectionAbortedError):
            return {"status": None, "reset": True, "closed_after_s": round(time.monotonic() - t0, 2)}
        if not chunk:
            closed = True
            break
        buf += chunk
        head, sep, body = buf.partition(b"\r\n\r\n")
        if sep:
            clen = next((int(l.split(b":", 1)[1]) for l in head.split(b"\r\n") if l.lower().startswith(b"content-length:")), None)
            if clen is not None and len(body) >= clen and b"connection: close" not in head.lower():
                break
    status = None
    if buf.startswith(b"HTTP/1."):
        try:
            status = int(buf.split(b" ", 2)[1])
        except ValueError:
            pass
    head = buf.partition(b"\r\n\r\n")[0].decode("latin-1")
    return {"status": status, "headers": head[:400], "closed": closed, "closed_after_s": round(time.monotonic() - t0, 2) if closed else None}


def wait_close(s, limit):
    s.settimeout(limit)
    t0 = time.monotonic()
    try:
        while s.recv(4096):
            pass
        return round(time.monotonic() - t0, 2)
    except socket.timeout:
        return None
    except OSError:
        return round(time.monotonic() - t0, 2)


def recover(board, limit):
    t0 = time.monotonic()
    while time.monotonic() - t0 < limit:
        try:
            s = connect(board, 3)
            s.sendall(f"GET /api/s HTTP/1.1\r\nHost: {board}\r\nConnection: close\r\n\r\n".encode())
            r = read_response(s, 3)
            s.close()
            if r["status"] == 200:
                return round(time.monotonic() - t0, 2)
        except OSError:
            pass
        time.sleep(0.5)
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--board", required=True)
    ap.add_argument("--idle-s", type=float, default=30)
    ap.add_argument("--req-timeout-s", type=float, default=10)
    ap.add_argument("--slots", type=int, default=6)
    ap.add_argument("--tolerance-s", type=float, default=3)
    ap.add_argument("--recover-s", type=float, default=5)
    ap.add_argument("--only", help="comma list of case names")
    a = ap.parse_args()
    B, tol = a.board, a.tolerance_s
    host = f"Host: {B}\r\n"
    results = []

    def case(name, expect, fn):
        if a.only and name not in a.only.split(","):
            return
        print(f"--- {name}: expect {expect}", flush=True)
        try:
            obs = fn()
        except OSError as e:
            obs = {"error": repr(e)}
        obs["recovered_after_s"] = recover(B, a.recover_s)
        ok = obs.pop("_ok", False) and obs["recovered_after_s"] is not None
        results.append({"case": name, "expect": expect, "observed": obs, "pass": ok})
        print(json.dumps(results[-1], default=str), flush=True)

    def simple(raw, code, read_timeout=8):
        s = connect(B)
        s.sendall(raw)
        r = read_response(s, read_timeout)
        if r.get("status") == code and not r.get("closed"):
            r["closed_after_s"] = wait_close(s, 3)        # 4xx limits must also close
        s.close()
        r["_ok"] = r.get("status") == code and r.get("closed_after_s") is not None
        return r

    case("baseline", "200", lambda: simple(f"GET /api/s HTTP/1.1\r\n{host}Connection: close\r\n\r\n".encode(), 200))
    case("long_request_line", "414 + close",
         lambda: simple(f"GET /{'a' * 100} HTTP/1.1\r\n{host}\r\n".encode(), 414))
    case("too_many_header_lines", "431 + close",
         lambda: simple(("GET /api/s HTTP/1.1\r\n" + host + "".join(f"X-{i}: y\r\n" for i in range(45)) + "\r\n").encode(), 431))
    case("head_64k", "431 + close",
         lambda: simple(("GET /api/s HTTP/1.1\r\n" + host + "".join(f"X-Pad-{i}: {'z' * 1000}\r\n" for i in range(64)) + "\r\n").encode(), 431, 20))
    case("long_header_line_ok", "200 (a 300-char header line is truncated, not refused)",
         lambda: simple(f"GET /api/s HTTP/1.1\r\n{host}User-Agent: {'m' * 300}\r\nConnection: close\r\n\r\n".encode(), 200))
    case("body_too_large", "413 + close",
         lambda: simple(f"POST /api/job HTTP/1.1\r\n{host}Content-Type: application/json\r\nContent-Length: 1000\r\n\r\n".encode() + b"{" + b" " * 998 + b"}", 413))

    def slowloris():
        s = connect(B)
        s.sendall(b"GET /api/s HTTP/1.1\r\n")
        t0, status, closed_at = time.monotonic(), None, None
        s.settimeout(1.0)
        while time.monotonic() - t0 < a.req_timeout_s + tol + 5:
            try:
                s.send(b"X")                                  # 1 byte per second, never a complete line
            except OSError:
                closed_at = time.monotonic() - t0
                break
            try:
                data = s.recv(4096)
                if data.startswith(b"HTTP/1.") and status is None:
                    status = int(data.split(b" ", 2)[1])
                if not data:
                    closed_at = time.monotonic() - t0
                    break
            except socket.timeout:
                pass
            except OSError:
                closed_at = time.monotonic() - t0
                break
        s.close()
        return {"status": status, "closed_after_s": round(closed_at, 2) if closed_at else None,
                "_ok": closed_at is not None and closed_at <= a.req_timeout_s + tol and status in (408, None)}
    case("slowloris", f"408 and close within {a.req_timeout_s} s (+{tol})", slowloris)

    def idle_keepalive():
        s = connect(B)
        s.sendall(f"GET /api/s HTTP/1.1\r\n{host}\r\n".encode())
        r = read_response(s, 5)
        t = wait_close(s, a.idle_s + tol + 5)
        s.close()
        return {"first_status": r.get("status"), "closed_after_idle_s": t,
                "_ok": r.get("status") == 200 and t is not None and a.idle_s - tol <= t <= a.idle_s + tol}
    case("idle_keepalive", f"close after ~{a.idle_s} s idle", idle_keepalive)

    def silent_connect():
        s = connect(B)
        t = wait_close(s, a.idle_s + tol + 5)
        s.close()
        return {"closed_after_s": t, "_ok": t is not None and t <= a.idle_s + tol}
    case("connect_no_request", f"close within {a.idle_s} s", silent_connect)

    def seventh():
        held = []
        try:
            for _ in range(a.slots):                          # occupy every HTTP slot with an open keep-alive
                s = connect(B)
                s.sendall(f"GET /api/s HTTP/1.1\r\n{host}\r\n".encode())
                read_response(s, 3)
                held.append(s)
            extra = connect(B)
            extra.sendall(f"GET / HTTP/1.1\r\n{host}\r\n".encode())
            r = read_response(extra, 5)
            extra.close()
        finally:
            for s in held:
                s.close()
        retry = "retry-after:" in r.get("headers", "").lower()
        return {"status": r.get("status"), "retry_after": retry, "reset": r.get("reset", False),
                "_ok": r.get("status") == 503 and retry and not r.get("reset")}
    case("seventh_connection", "503 with Retry-After, no reset", seventh)

    ok = all(r["pass"] for r in results)
    write_json(evidence(f"http_abuse_{stamp()}.json"), {"board": B, "results": results, "pass": ok})
    print("PASS" if ok else "FAIL: " + ", ".join(r["case"] for r in results if not r["pass"]))
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
