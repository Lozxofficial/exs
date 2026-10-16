#!/usr/bin/env python3
"""The exs package repository server.

Serves a directory of .pkg files over HTTP so `pkg` on exs can install from
it. The INDEX is generated from the packages themselves (their .PKGINFO and
SHA-256) and regenerated whenever the directory changes, so a repository can
be filled by copying files in, by `make serve`, or by uploading.

  GET  /INDEX                  the package list pkg reads
  GET  /<name>-<version>.pkg   a package
  GET  /                       a page listing the packages, for browsers
  PUT  /<anything>.pkg         publish a package (needs --token)
  DELETE /<name>-<version>.pkg remove one (needs --token)

Usage:
  pkgserver.py --repo build/server-repo [--port 8080] [--bind 0.0.0.0] [--token SECRET]

Publishing, with a token set (or $EXS_PKG_TOKEN):
  curl -T hello-1.2.pkg -H "Authorization: Bearer SECRET" http://host:8080/

An upload is checked like `pkg` checks an install (a gzip'd tar with a
.PKGINFO naming it, no paths outside /usr), stored as <name>-<version>.pkg
and refused if that version is already there: a published version never
changes, so cached indexes and checksums stay right.

In QEMU (`make run`) exs reaches the host at 10.0.2.2, which is what the
default /etc/pkg/repos points at. On a real network, add this machine's
address to /etc/pkg/repos on exs: http://192.168.1.20:8080
"""
import argparse
import hmac
import html
import os
import re
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mkrepo  # noqa: E402

SAFE_NAME = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._+-]*$")
MAX_UPLOAD = 256 * 1024 * 1024


class Repository:
    """A directory of packages and the INDEX describing them."""

    def __init__(self, path):
        self.path = path
        self.lock = threading.Lock()
        self.signature = None
        self.entries = []
        os.makedirs(path, exist_ok=True)

    def _scan(self):
        files = sorted(f for f in os.listdir(self.path) if f.endswith(".pkg"))
        sig = []
        for f in files:
            st = os.stat(os.path.join(self.path, f))
            sig.append((f, st.st_size, st.st_mtime_ns))
        return files, tuple(sig)

    def refresh(self):
        """Rebuilds the INDEX if any package was added, changed or removed."""
        with self.lock:
            files, sig = self._scan()
            if sig == self.signature and os.path.exists(os.path.join(self.path, "INDEX")):
                return
            entries = []
            for f in files:
                try:
                    entries.append(mkrepo.read_package(os.path.join(self.path, f)))
                except (ValueError, OSError) as e:
                    log(f"skipping {f}: {e}")
            entries.sort(key=lambda e: (e["name"], version_key(e["version"])))
            mkrepo.write_index(self.path, entries)
            self.entries = entries
            self.signature = sig
            log(f"INDEX: {len(entries)} packages")

    def publish(self, data):
        """Stores an uploaded package. Returns (status, message)."""
        with tempfile.NamedTemporaryFile(dir=self.path, suffix=".upload", delete=False) as tmp:
            tmp.write(data)
        try:
            try:
                info = mkrepo.read_package(tmp.name)
            except ValueError as e:
                return 400, f"rejected: {e}"
            name, version = info["name"], info["version"]
            fname = f"{name}-{version}.pkg"
            if not SAFE_NAME.match(fname):
                return 400, f"rejected: bad package name or version: {fname}"
            dest = os.path.join(self.path, fname)
            with self.lock:
                if os.path.exists(dest):
                    return 409, f"{fname} is already published; publish a new version instead"
                os.replace(tmp.name, dest)
            self.refresh()
            return 201, f"published {name} {version}"
        finally:
            if os.path.exists(tmp.name):
                os.remove(tmp.name)

    def remove(self, fname):
        path = os.path.join(self.path, fname)
        if not os.path.isfile(path):
            return 404, f"no {fname}"
        os.remove(path)
        self.refresh()
        return 200, f"removed {fname}"


def version_key(v):
    """Sort key matching pkg's version comparison: numbers numerically."""
    return [(0, int(p), "") if p.isdigit() else (1, 0, p) for p in re.split(r"[.-]", v)]


def log(msg):
    print(f"pkgserver: {msg}", file=sys.stderr, flush=True)


class Handler(BaseHTTPRequestHandler):
    server_version = "exs-pkgserver/1.0"
    repo: Repository = None
    token: str = None

    def log_message(self, fmt, *args):
        log(f"{self.client_address[0]} {fmt % args}")

    def _send(self, status, body, ctype="text/plain; charset=utf-8", head=False):
        if isinstance(body, str):
            body = body.encode()
        self.send_response(status)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-cache")
        self.end_headers()
        if not head:
            self.wfile.write(body)

    def _file_name(self):
        name = self.path.split("?", 1)[0].lstrip("/")
        return name if SAFE_NAME.match(name) else None

    def _discard_body(self):
        """Reads an upload that is being refused, so the client gets the answer:
        closing with unread data makes the client's TCP see a reset instead."""
        try:
            length = int(self.headers.get("Content-Length") or 0)
        except ValueError:
            length = 0
        if length > MAX_UPLOAD:
            self.close_connection = True
            return
        while length > 0:
            chunk = self.rfile.read(min(length, 65536))
            if not chunk:
                break
            length -= len(chunk)

    def _authorized(self):
        given = self.headers.get("Authorization", "")
        if self.token and given.startswith("Bearer ") and hmac.compare_digest(given[7:].encode(), self.token.encode()):
            return True
        self._discard_body()
        if not self.token:
            self._send(403, "publishing is off: start the server with --token\n")
        else:
            self._send(401, "wrong or missing token (Authorization: Bearer ...)\n")
        return False

    def do_GET(self, head=False):
        self.repo.refresh()
        path = self.path.split("?", 1)[0]
        if path == "/":
            return self._send(200, self._listing(), "text/html; charset=utf-8", head)
        name = self._file_name()
        if name == "INDEX" or (name and name.endswith(".pkg")):
            full = os.path.join(self.repo.path, name)
            if os.path.isfile(full):
                with open(full, "rb") as f:
                    data = f.read()
                ctype = "text/plain; charset=utf-8" if name == "INDEX" else "application/octet-stream"
                return self._send(200, data, ctype, head)
        self._send(404, "not found\n", head=head)

    def do_HEAD(self):
        self.do_GET(head=True)

    def do_PUT(self):
        if not self._authorized():
            return
        length = int(self.headers.get("Content-Length") or 0)
        if length <= 0 or length > MAX_UPLOAD:
            return self._send(411 if length <= 0 else 413, "send the package as the request body\n")
        data = self.rfile.read(length)
        status, msg = self.repo.publish(data)
        log(msg)
        self._send(status, msg + "\n")

    do_POST = do_PUT

    def do_DELETE(self):
        if not self._authorized():
            return
        name = self._file_name()
        if not name or not name.endswith(".pkg"):
            return self._send(400, "name a .pkg file\n")
        status, msg = self.repo.remove(name)
        log(msg)
        self._send(status, msg + "\n")

    def _listing(self):
        rows = "".join(
            f"<tr><td><a href='/{html.escape(e['file'])}'>{html.escape(e['name'])}</a></td>"
            f"<td>{html.escape(e['version'])}</td><td>{html.escape(e['description'])}</td>"
            f"<td>{html.escape(e['depends'])}</td></tr>"
            for e in self.repo.entries
        )
        return (
            "<!doctype html><meta charset=utf-8><title>exs packages</title>"
            "<style>body{font:15px system-ui,sans-serif;margin:2em;max-width:60em}"
            "td,th{padding:.3em .8em;text-align:left}tr:nth-child(even){background:#8881}</style>"
            f"<h1>exs packages</h1><p>{len(self.repo.entries)} packages. "
            "On exs: <code>pkg update</code>, then <code>pkg install name</code>.</p>"
            "<table><tr><th>Name</th><th>Version</th><th>Description</th><th>Depends on</th></tr>"
            f"{rows}</table><p><a href='/INDEX'>INDEX</a></p>"
        )


def make_server(repo_path, bind, port, token):
    repo = Repository(repo_path)
    repo.refresh()
    handler = type("BoundHandler", (Handler,), {"repo": repo, "token": token})
    return ThreadingHTTPServer((bind, port), handler)


def main():
    ap = argparse.ArgumentParser(description="Serve an exs package repository over HTTP.")
    ap.add_argument("--repo", required=True, help="directory of .pkg files (created if missing)")
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--bind", default="0.0.0.0", help="address to listen on (default: all)")
    ap.add_argument("--token", default=os.environ.get("EXS_PKG_TOKEN"),
                    help="allow uploads with this token (default: $EXS_PKG_TOKEN; none: read-only)")
    args = ap.parse_args()
    server = make_server(args.repo, args.bind, args.port, args.token)
    log(f"serving {os.path.abspath(args.repo)} on http://{args.bind}:{server.server_address[1]}/"
        f" ({'uploads allowed' if args.token else 'read-only'})")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
