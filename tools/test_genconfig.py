#!/usr/bin/env python3
"""Tests for tools/genconfig.py (the build configuration, exs.conf): run with
`make test-config`, which then boots a build with non-default settings."""
import os
import re
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import genconfig  # noqa: E402
from genconfig import ConfigError  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def render(**settings):
    return genconfig.render(dict(genconfig.DEFAULTS, **settings))


def lines(text):
    return [l for l in text.splitlines() if l and not l.startswith("#")]


class Defaults(unittest.TestCase):
    def test_exs_conf_matches_the_defaults(self):
        """exs.conf sets every setting, to the value genconfig documents."""
        conf = {}
        with open(os.path.join(ROOT, "exs.conf")) as f:
            for line in f:
                m = re.fullmatch(r"\s*([A-Z_]+)\s*=(.*)", line.rstrip("\n"))
                if m:
                    conf[m.group(1)] = m.group(2).strip()
        self.assertEqual(conf, genconfig.DEFAULTS)

    def test_default_files(self):
        f = render()
        self.assertEqual(f["etc/hostname"], "exs\n")
        self.assertEqual(lines(f["etc/hosts"]), ["127.0.0.1 localhost"])
        self.assertEqual(lines(f["etc/net.conf"]), ["mode = dhcp"])
        self.assertEqual(lines(f["etc/pkg/repos"]), ["http://10.0.2.2:8080"])


class Settings(unittest.TestCase):
    def test_hostname(self):
        self.assertEqual(render(HOSTNAME="build-box.lan")["etc/hostname"], "build-box.lan\n")

    def test_repositories_in_order(self):
        f = render(PKG_REPOS="http://192.168.1.20:8080  http://pkghost/repo/ /mnt/usb0/repo")
        self.assertEqual(lines(f["etc/pkg/repos"]),
                         ["http://192.168.1.20:8080", "http://pkghost/repo/", "/mnt/usb0/repo"])

    def test_no_repositories(self):
        self.assertEqual(lines(render(PKG_REPOS="")["etc/pkg/repos"]), [])

    def test_hosts(self):
        f = render(HOSTS="pkghost=192.168.1.20 nas.lan=192.168.1.5")
        self.assertEqual(lines(f["etc/hosts"]),
                         ["127.0.0.1 localhost", "192.168.1.20 pkghost", "192.168.1.5 nas.lan"])

    def test_static_network(self):
        f = render(NET_MODE="static", NET_ADDRESS="192.168.1.50/24", NET_GATEWAY="192.168.1.1",
                   NET_DNS="1.1.1.1")
        self.assertEqual(lines(f["etc/net.conf"]), ["mode = static", "address = 192.168.1.50/24",
                                                    "gateway = 192.168.1.1", "dns = 1.1.1.1"])

    def test_static_without_gateway_or_prefix(self):
        f = render(NET_MODE="static", NET_ADDRESS="10.0.0.9")
        self.assertEqual(lines(f["etc/net.conf"]), ["mode = static", "address = 10.0.0.9"])

    def test_command_line_form(self):
        s = genconfig.settings_from(["HOSTNAME=a", "PKG_REPOS= http://x:1  /r "])
        self.assertEqual(s["HOSTNAME"], "a")
        self.assertEqual(s["PKG_REPOS"], "http://x:1  /r")
        self.assertEqual(s["NET_MODE"], "dhcp")


class Rejected(unittest.TestCase):
    """Bad settings stop the build with a message naming the setting."""

    def bad(self, needle, **settings):
        with self.assertRaises(ConfigError) as e:
            render(**settings)
        self.assertIn(needle, str(e.exception))

    def test_hostname(self):
        for name in ("", "has space", "semi;colon", "a" * 65, "it's", "ünï"):
            self.bad("HOSTNAME", HOSTNAME=name)
        render(HOSTNAME="a" * 64)

    def test_repositories(self):
        self.bad("plain HTTP", PKG_REPOS="https://example.com")
        self.bad("PKG_REPOS", PKG_REPOS="ftp://example.com")
        self.bad("PKG_REPOS", PKG_REPOS="relative/dir")
        self.bad("PKG_REPOS", PKG_REPOS="http://bad_host:80")
        self.bad("port", PKG_REPOS="http://host:0")
        self.bad("port", PKG_REPOS="http://host:65536")
        self.bad("port", PKG_REPOS="http://host:")
        self.bad("port", PKG_REPOS="http://host:80x")

    def test_hosts(self):
        self.bad("name=address", HOSTS="pkghost")
        self.bad("HOSTS: pkghost", HOSTS="pkghost=192.168.1")
        self.bad("HOSTS: pkghost", HOSTS="pkghost=1.2.3.256")
        self.bad("name=address", HOSTS="=1.2.3.4")

    def test_network(self):
        self.bad("NET_MODE", NET_MODE="auto")
        self.bad("needs NET_ADDRESS", NET_MODE="static")
        self.bad("NET_ADDRESS", NET_MODE="static", NET_ADDRESS="10.0.0.300")
        self.bad("prefix", NET_MODE="static", NET_ADDRESS="10.0.0.3/33")
        self.bad("prefix", NET_MODE="static", NET_ADDRESS="10.0.0.3/")
        self.bad("NET_GATEWAY", NET_MODE="static", NET_ADDRESS="10.0.0.3", NET_GATEWAY="router")
        self.bad("NET_DNS", NET_MODE="static", NET_ADDRESS="10.0.0.3", NET_DNS="1.1.1")
        self.bad("for NET_MODE = static", NET_ADDRESS="10.0.0.3/24")

    def test_server(self):
        self.bad("SERVE_PORT", SERVE_PORT="http")
        self.bad("SERVE_PORT", SERVE_PORT="70000")
        self.bad("SERVE_BIND", SERVE_BIND="localhost")

    def test_unknown_setting(self):
        with self.assertRaises(ConfigError):
            genconfig.settings_from(["HOSTNAMES=x"])
        with self.assertRaises(ConfigError):
            genconfig.settings_from(["HOSTNAME"])


class Files(unittest.TestCase):
    def test_written_only_when_changed(self):
        with tempfile.TemporaryDirectory() as out:
            stamp = os.path.join(out, "stamp")
            self.assertEqual(genconfig.main(["--out", out, "--stamp", stamp, "HOSTNAME=one"]), 0)
            with open(os.path.join(out, "etc/hostname")) as f:
                self.assertEqual(f.read(), "one\n")
            os.utime(stamp, (1, 1))
            genconfig.main(["--out", out, "--stamp", stamp, "HOSTNAME=one"])
            self.assertEqual(os.stat(stamp).st_mtime, 1, "same settings: stamp untouched")
            genconfig.main(["--out", out, "--stamp", stamp, "HOSTNAME=two"])
            self.assertNotEqual(os.stat(stamp).st_mtime, 1, "a changed setting touches the stamp")
            with open(stamp) as f:
                self.assertEqual(f.read().strip(), os.path.join(out, "etc/hostname"))

    def test_bad_setting_writes_nothing(self):
        with tempfile.TemporaryDirectory() as out:
            r = subprocess.run([sys.executable, os.path.join(ROOT, "tools/genconfig.py"), "--out", out,
                                "NET_MODE=static"], capture_output=True, text=True)
            self.assertEqual(r.returncode, 1)
            self.assertIn("exs.conf: NET_MODE = static needs NET_ADDRESS", r.stderr)
            self.assertEqual(os.listdir(out), [])

    def test_make_reads_local_conf_and_command_line(self):
        """make's order: exs.conf, then local.conf, then the command line."""
        with tempfile.TemporaryDirectory() as d:
            for f in ("Makefile", "exs.conf"):
                os.symlink(os.path.join(ROOT, f), os.path.join(d, f))
            os.symlink(os.path.join(ROOT, "tools"), os.path.join(d, "tools"))
            with open(os.path.join(d, "local.conf"), "w") as f:
                f.write("HOSTNAME = from-local\nPKG_REPOS = http://local:1\n")
            r = subprocess.run(["make", "-s", "-C", d, "config", "PKG_REPOS=http://cmdline:2 /x"],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertIn("==> /etc/hostname <==\nfrom-local\n", r.stdout)
            self.assertIn("\nhttp://cmdline:2\n/x\n", r.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
