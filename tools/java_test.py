#!/usr/bin/env python3
"""Runs the Java test programs in java/tests on exs's JVM (built for the host)
and on the JDK, and compares what they print, their exit status included.

Each java/tests/<Name>.java is compiled with javac --release N, N from a
`// release: N` first line (21 without one), and run as `java <Name>`, with
java/tests/<Name>.in on standard input if there is one. Programs for a newer
release than javac or the JDK supports are skipped. Java8.java is also compiled
for every later release up to javac's (25 with JDK 25), and each build of it
checked, so class files of every version from Java 8 to 25 are run.
With --update, the JDK's output (without the exit status) is also written to
java/tests/<Name>.out, which the boot test compares exs's output against (no
JDK runs there).

Usage: java_test.py --jvm build/host/java --rt build/pkgbin/java/root/lib/java/rt.jar
                    --out build/java-test [--update] [Name...]
       java_test.py --compile DIR [--javac javac]
                    (compiles the programs javac can into DIR, for the boot test)
"""
import argparse
import glob
import os
import re
import subprocess
import sys

TESTS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "java", "tests")


ALL_RELEASES = "Java8"  # compiled for every release from its own up to javac's


def release_of(name):
    """The release a test program is written for: its `// release: N` line."""
    with open(os.path.join(TESTS, name + ".java")) as f:
        m = re.match(r"//\s*release:\s*(\d+)", f.readline())
    return int(m.group(1)) if m else 21


def tool_version(cmd, env):
    """The feature release of javac or java (21 for "javac 21.0.13"), 0 if unknown."""
    try:
        p = subprocess.run([cmd, "-version"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env)
    except OSError:
        return 0
    m = re.search(r'(?:javac |version ")(1\.)?(\d+)', p.stdout.decode("utf-8", "replace"))
    return int(m.group(2)) if m else 0


def compile_tests(javac, names, out, max_release, env):
    """Compiles each program for its release into out; returns those compiled."""
    by_release = {}
    for n in names:
        r = release_of(n)
        if r <= max_release:
            by_release.setdefault(r, []).append(n)
    os.makedirs(out, exist_ok=True)
    for r, group in sorted(by_release.items()):
        sources = [os.path.join(TESTS, n + ".java") for n in group]
        subprocess.run([javac, "--release", str(r), "-nowarn", "-d", out] + sources, check=True, env=env)
    return [n for n in names if release_of(n) <= max_release]


def run(cmd, stdin_path, env):
    """What the program prints, stdout and stderr together, and its exit status."""
    with open(stdin_path or os.devnull, "rb") as stdin:
        p = subprocess.run(cmd, stdin=stdin, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env, timeout=600)
    return p.stdout.decode("utf-8", "replace"), p.returncode


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--jvm")
    ap.add_argument("--rt")
    ap.add_argument("--out")
    ap.add_argument("--javac", default="javac")
    ap.add_argument("--java", default="java")
    ap.add_argument("--update", action="store_true")
    ap.add_argument("names", nargs="*")
    ap.add_argument("--compile", metavar="DIR")
    a = ap.parse_args()
    env = dict(os.environ)
    env.pop("JAVA_TOOL_OPTIONS", None)  # the JDK would announce it on stderr
    env.pop("_JAVA_OPTIONS", None)
    env.pop("CLASSPATH", None)
    names = a.names or sorted(os.path.basename(p)[:-5] for p in glob.glob(os.path.join(TESTS, "*.java")))
    javac_release = tool_version(a.javac, env)
    if a.compile:
        compiled = compile_tests(a.javac, names, a.compile, javac_release, env)
        skipped = sorted(set(names) - set(compiled))
        if skipped:
            print(f"javac {javac_release} cannot compile {', '.join(skipped)}; left out of the boot test")
        return
    if a.jvm is None or a.rt is None or a.out is None:
        ap.error("--jvm, --rt and --out are needed to run the tests")
    max_release = min(javac_release, tool_version(a.java, env))
    compiled = compile_tests(a.javac, names, os.path.join(a.out, "classes"), max_release, env)
    # (program, class directory, label) for each run
    runs = [(n, os.path.join(a.out, "classes"), n) for n in compiled]
    if ALL_RELEASES in compiled and not a.update:
        for r in range(release_of(ALL_RELEASES) + 1, max_release + 1):
            d = os.path.join(a.out, f"classes-{r}")
            os.makedirs(d, exist_ok=True)
            subprocess.run([a.javac, "--release", str(r), "-nowarn", "-d", d,
                            os.path.join(TESTS, ALL_RELEASES + ".java")], check=True, env=env)
            runs.append((ALL_RELEASES, d, f"{ALL_RELEASES}-release-{r}"))
    failed = []
    for n, classes, label in runs:
        stdin = os.path.join(TESTS, n + ".in")
        stdin = stdin if os.path.exists(stdin) else None
        jdk = run([a.java, "-Dstdout.encoding=UTF-8", "-Dstderr.encoding=UTF-8", "-cp", classes, n], stdin, env)
        exs = run([a.jvm, "-Xbootclasspath:" + a.rt, "-cp", classes, n], stdin, env)
        for kind, (text, status) in (("jdk", jdk), ("exs", exs)):
            with open(os.path.join(a.out, f"{label}.{kind}"), "w") as f:
                f.write(f"{text}[exit {status}]\n")
        if a.update and label == n:
            with open(os.path.join(TESTS, n + ".out"), "w") as f:
                f.write(jdk[0])
        if jdk == exs:
            print(f"PASS {label}")
        else:
            print(f"FAIL {label}: diff {a.out}/{label}.jdk {a.out}/{label}.exs")
            failed.append(label)
    for n in sorted(set(names) - set(compiled)):
        print(f"SKIP {n}: needs Java {release_of(n)} (javac/java here: {max_release})")
    print(f"{len(runs) - len(failed)} of {len(runs)} Java tests print what the JDK prints")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
