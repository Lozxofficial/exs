#!/usr/bin/env python3
"""Writes exs's /etc configuration files from the build settings (exs.conf).

  genconfig.py --out build/rootfs [--stamp FILE] NAME=value...
  genconfig.py --show NAME=value...       print the files instead

The Makefile reads exs.conf, then local.conf, then its command line, and
passes every setting here. Each setting is checked; a bad one stops the build
with a message naming it. Files are rewritten only when their contents
change, and the stamp is touched only then, so a build with the same
settings rebuilds nothing.

Files written (under --out):
  etc/hostname     HOSTNAME
  etc/hosts        localhost and HOSTS
  etc/net.conf     NET_MODE, NET_ADDRESS, NET_GATEWAY, NET_DNS (kernel/net/netconf.c reads it)
  etc/pkg/repos    PKG_REPOS
"""
import argparse
import os
import re
import sys

# every setting, with its default (exs.conf has the same values, documented)
DEFAULTS = {
    "HOSTNAME": "exs",
    "PKG_REPOS": "http://10.0.2.2:8080",
    "HOSTS": "",
    "NET_MODE": "dhcp",
    "NET_ADDRESS": "",
    "NET_GATEWAY": "",
    "NET_DNS": "",
    "SERVE_PORT": "8080",
    "SERVE_BIND": "0.0.0.0",
}

HOSTNAME_RE = re.compile(r"[A-Za-z0-9.-]{1,64}")
HOST_RE = re.compile(r"[A-Za-z0-9-]+(\.[A-Za-z0-9-]+)*")


class ConfigError(Exception):
    pass


def ipv4(text):
    parts = text.split(".")
    return len(parts) == 4 and all(re.fullmatch(r"[0-9]{1,3}", p) and int(p) <= 255 for p in parts)


def check_ip(name, value):
    if not ipv4(value):
        raise ConfigError(f"{name} = {value}: not an IPv4 address (a.b.c.d)")


def check_port(name, value):
    if not re.fullmatch(r"[0-9]{1,5}", value) or not 1 <= int(value) <= 65535:
        raise ConfigError(f"{name} = {value}: not a port number (1-65535)")


def check_repo(repo):
    if repo.startswith("/"):
        return
    m = re.fullmatch(r"http://([^/:]+)(?::([^/]*))?(/[^\s]*)?", repo)
    if not m:
        why = " (pkg speaks plain HTTP only)" if repo.startswith("https://") else ""
        raise ConfigError(f"PKG_REPOS: {repo}: not an http:// address or an absolute directory{why}")
    host, port = m.group(1), m.group(2)
    if not (ipv4(host) or HOST_RE.fullmatch(host)):
        raise ConfigError(f"PKG_REPOS: {repo}: {host} is not a host name or IPv4 address")
    if port is not None:
        check_port(f"PKG_REPOS: {repo}: port", port)


def settings_from(args):
    """NAME=value strings over the defaults."""
    s = dict(DEFAULTS)
    for a in args:
        name, eq, value = a.partition("=")
        name = name.strip()
        if not eq or name not in DEFAULTS:
            raise ConfigError(f"unknown setting {a!r} (known: {', '.join(DEFAULTS)})")
        s[name] = value.strip()
    return s


def render(s):
    """The files for settings s, as {path under --out: contents}; ConfigError
    for the first setting that is not valid."""
    s = {k: " ".join(str(s.get(k, d)).split()) for k, d in DEFAULTS.items()}
    if not HOSTNAME_RE.fullmatch(s["HOSTNAME"]):
        raise ConfigError(f"HOSTNAME = {s['HOSTNAME']}: use 1 to 64 letters, digits, '-' and '.'")

    hosts = []
    for entry in s["HOSTS"].split():
        name, eq, addr = entry.partition("=")
        if not eq or not HOST_RE.fullmatch(name) or len(name) > 255:
            raise ConfigError(f"HOSTS: {entry}: write each entry as name=address")
        check_ip(f"HOSTS: {name}", addr)
        hosts.append((addr, name))

    repos = s["PKG_REPOS"].split()
    for r in repos:
        check_repo(r)

    mode = s["NET_MODE"]
    if mode not in ("dhcp", "static"):
        raise ConfigError(f"NET_MODE = {mode}: use dhcp or static")
    address = s["NET_ADDRESS"]
    if mode == "static" and not address:
        raise ConfigError("NET_MODE = static needs NET_ADDRESS (a.b.c.d/prefix)")
    if mode == "dhcp" and (address or s["NET_GATEWAY"] or s["NET_DNS"]):
        raise ConfigError("NET_ADDRESS, NET_GATEWAY and NET_DNS are for NET_MODE = static; "
                          "set NET_MODE = static or leave them empty")
    if address:
        ip, slash, prefix = address.partition("/")
        check_ip("NET_ADDRESS", ip)
        if slash and not (re.fullmatch(r"[0-9]{1,2}", prefix) and int(prefix) <= 32):
            raise ConfigError(f"NET_ADDRESS = {address}: the prefix after / must be 0 to 32")
    for name in ("NET_GATEWAY", "NET_DNS"):
        if s[name]:
            check_ip(name, s[name])
    check_port("SERVE_PORT", s["SERVE_PORT"])
    check_ip("SERVE_BIND", s["SERVE_BIND"])

    files = {}
    files["etc/hostname"] = s["HOSTNAME"] + "\n"
    files["etc/hosts"] = ("# host names and their addresses, looked up before DNS\n"
                          "# (written by the build from HOSTS in exs.conf)\n"
                          "127.0.0.1 localhost\n" + "".join(f"{a} {n}\n" for a, n in hosts))
    net = ["# how the network card gets its address (written by the build from exs.conf)",
           f"mode = {mode}"]
    if mode == "static":
        net.append(f"address = {address}")
        if s["NET_GATEWAY"]:
            net.append(f"gateway = {s['NET_GATEWAY']}")
        if s["NET_DNS"]:
            net.append(f"dns = {s['NET_DNS']}")
    files["etc/net.conf"] = "\n".join(net) + "\n"
    files["etc/pkg/repos"] = (
        "# Package repositories, one per line: a directory holding an INDEX file and\n"
        "# the .pkg files it lists, or an http:// address served by tools/pkgserver.py.\n"
        "# Besides these, pkg also uses /mnt/*/repo. Written by the build from\n"
        "# PKG_REPOS in exs.conf; edit this file to change them until the next boot.\n"
        + "".join(r + "\n" for r in repos))
    return files


def write(files, out):
    """Writes files under out that differ from what is there; returns the changed paths."""
    changed = []
    for rel, text in sorted(files.items()):
        path = os.path.join(out, rel)
        try:
            with open(path) as f:
                if f.read() == text:
                    continue
        except OSError:
            pass
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(text)
        changed.append(path)
    return changed


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out", help="the root to write etc/... under")
    ap.add_argument("--stamp", help="touched when any file changed (or is missing)")
    ap.add_argument("--show", action="store_true", help="print the files instead of writing them")
    ap.add_argument("settings", nargs="*", metavar="NAME=value")
    args = ap.parse_args(argv)
    try:
        files = render(settings_from(args.settings))
    except ConfigError as e:
        print(f"exs.conf: {e}", file=sys.stderr)
        return 1
    if args.show or not args.out:
        for rel, text in sorted(files.items()):
            print(f"==> /{rel} <==\n{text}")
        return 0
    changed = write(files, args.out)
    if args.stamp and (changed or not os.path.exists(args.stamp)):
        os.makedirs(os.path.dirname(args.stamp) or ".", exist_ok=True)
        with open(args.stamp, "w") as f:
            f.write("".join(p + "\n" for p in changed))
    return 0


if __name__ == "__main__":
    sys.exit(main())
