#!/usr/bin/env python3
"""Tests for tools/pkgserver.py: run with `make test-server` (needs the
package programs built, which that target does)."""
import gzip
import hashlib
import io
import os
import shutil
import sys
import tarfile
import tempfile
import threading
import unittest
import urllib.error
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mkrepo  # noqa: E402
import pkgserver  # noqa: E402

pkgserver.log = lambda msg: None  # keep the test output readable

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BINS = os.path.join(ROOT, "build", "pkgbin")
TOKEN = "s3cret"


def build(name, version, out):
    mkrepo.build(os.path.join(ROOT, "packages", name), BINS, out, version)
    return os.path.join(out, f"{name}-{version}.pkg")


def read(path):
    with open(path, "rb") as f:
        return f.read()


def parse_index(text):
    return {(e["name"], e["version"]): e for e in (mkrepo.parse_info(r) for r in text.split("\n\n")) if e}


def make_archive(files):
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w", format=tarfile.USTAR_FORMAT) as tar:
        for name, data in files.items():
            ti = tarfile.TarInfo(name)
            ti.size = len(data)
            tar.addfile(ti, io.BytesIO(data))
    return gzip.compress(raw.getvalue())


class ServerTest(unittest.TestCase):
    token = TOKEN

    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.scratch = tempfile.mkdtemp()
        build("hello", "1.0", self.dir)
        build("fortune-data", "1.0", self.dir)
        self.server = pkgserver.make_server(self.dir, "127.0.0.1", 0, self.token)
        self.url = f"http://127.0.0.1:{self.server.server_address[1]}"
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def tearDown(self):
        self.server.shutdown()
        self.server.server_close()
        shutil.rmtree(self.dir)
        shutil.rmtree(self.scratch)

    def request(self, path, data=None, method="GET", token=TOKEN):
        headers = {"Authorization": f"Bearer {token}"} if token else {}
        req = urllib.request.Request(self.url + path, data=data, method=method, headers=headers)
        try:
            with urllib.request.urlopen(req) as r:
                return r.status, r.read()
        except urllib.error.HTTPError as e:
            return e.code, e.read()

    def index(self):
        status, body = self.request("/INDEX")
        self.assertEqual(status, 200)
        return parse_index(body.decode())

    def test_index_lists_packages_with_checksums(self):
        idx = self.index()
        self.assertEqual(set(idx), {("hello", "1.0"), ("fortune-data", "1.0")})
        e = idx[("hello", "1.0")]
        data = read(os.path.join(self.dir, "hello-1.0.pkg"))
        self.assertEqual(e["sha256"], hashlib.sha256(data).hexdigest())
        self.assertEqual(e["file"], "hello-1.0.pkg")
        self.assertGreater(int(e["size"]), 0)
        # the same fields, in the same order, as the INDEX mkrepo writes
        first = self.request("/INDEX")[1].decode().split("\n\n")[0]
        self.assertEqual([line.split(":")[0] for line in first.splitlines()], list(mkrepo.INDEX_KEYS))

    def test_serves_package_files(self):
        status, body = self.request("/hello-1.0.pkg")
        self.assertEqual(status, 200)
        self.assertEqual(body, read(os.path.join(self.dir, "hello-1.0.pkg")))

    def test_listing_page(self):
        status, body = self.request("/")
        self.assertEqual(status, 200)
        self.assertIn(b"fortune-data", body)

    def test_unknown_and_unsafe_paths(self):
        for path in ("/nope.pkg", "/../Makefile", "/%2e%2e/Makefile", "/INDEX.tmp", "/hello-1.0.pkg/x"):
            self.assertEqual(self.request(path)[0], 404, path)

    def test_files_copied_in_appear_in_the_index(self):
        build("calc", "2.0", self.dir)
        self.assertIn(("calc", "2.0"), self.index())
        os.remove(os.path.join(self.dir, "calc-2.0.pkg"))
        self.assertNotIn(("calc", "2.0"), self.index())

    def test_publish(self):
        data = read(build("grep", "3.1", self.scratch))
        status, body = self.request("/whatever.pkg", data, "PUT")
        self.assertEqual(status, 201, body)
        self.assertTrue(os.path.exists(os.path.join(self.dir, "grep-3.1.pkg")))
        self.assertEqual(self.index()[("grep", "3.1")]["sha256"], hashlib.sha256(data).hexdigest())
        # a published version never changes
        status, body = self.request("/", data, "PUT")
        self.assertEqual(status, 409, body)

    def test_publish_needs_the_token(self):
        data = read(build("grep", "3.1", self.scratch))
        self.assertEqual(self.request("/", data, "PUT", token=None)[0], 401)
        self.assertEqual(self.request("/", data, "PUT", token="wrong")[0], 401)
        self.assertNotIn(("grep", "3.1"), self.index())

    def test_publish_rejects_bad_packages(self):
        bad = {
            "not gzip": b"hello",
            "no .PKGINFO": make_archive({"bin/x": b"x"}),
            "no version": make_archive({".PKGINFO": b"name: x\ndescription: y\n"}),
            "escapes /usr": make_archive({".PKGINFO": b"name: x\nversion: 1\ndescription: y\n", "../etc/passwd": b""}),
            "touches the database": make_archive(
                {".PKGINFO": b"name: x\nversion: 1\ndescription: y\n", "lib/pkg/installed/x": b""}),
            "bad name": make_archive({".PKGINFO": b"name: ../x\nversion: 1\ndescription: y\n"}),
        }
        for what, data in bad.items():
            status, body = self.request("/", data, "PUT")
            self.assertEqual(status, 400, f"{what}: {body}")
        self.assertEqual(sorted(f for f in os.listdir(self.dir) if f != "INDEX"),
                         ["fortune-data-1.0.pkg", "hello-1.0.pkg"])

    def test_delete(self):
        self.assertEqual(self.request("/hello-1.0.pkg", method="DELETE", token=None)[0], 401)
        self.assertEqual(self.request("/hello-1.0.pkg", method="DELETE")[0], 200)
        self.assertNotIn(("hello", "1.0"), self.index())
        self.assertEqual(self.request("/hello-1.0.pkg", method="DELETE")[0], 404)

    def test_versions_sort_numerically(self):
        for v in ("1.10", "1.9"):
            build("hello", v, self.dir)
        body = self.request("/INDEX")[1].decode()
        versions = [mkrepo.parse_info(r)["version"] for r in body.split("\n\n") if "name: hello" in r]
        self.assertEqual(versions, ["1.0", "1.9", "1.10"])


class ReadOnlyServerTest(ServerTest):
    token = None

    def test_publish(self):
        data = read(build("grep", "3.1", self.scratch))
        self.assertEqual(self.request("/", data, "PUT")[0], 403)

    test_publish_needs_the_token = test_publish_rejects_bad_packages = test_publish

    def test_delete(self):
        self.assertEqual(self.request("/hello-1.0.pkg", method="DELETE")[0], 403)


if __name__ == "__main__":
    unittest.main(verbosity=2)
