#!/usr/bin/env python3
"""Runs the Java test programs in java/tests on exs's JVM (built for the host)
and on the JDK, and compares what they print, their exit status included.

Each java/tests/<Name>.java is compiled with javac --release 21 and run as
`java <Name>`, with java/tests/<Name>.in on standard input if there is one.
With --update, the JDK's output (without the exit status) is also written to
java/tests/<Name>.out, which the boot test compares exs's output against (no
JDK runs there).

Usage: java_test.py --jvm build/host/java --rt build/pkgbin/java/root/lib/java/rt.jar
                    --out build/java-test [--update] [Name...]
"""
import argparse
import glob
import os
import subprocess
import sys

TESTS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "java", "tests")


def run(cmd, stdin_path, env):
    """What the program prints, stdout and stderr together, and its exit status."""
    with open(stdin_path or os.devnull, "rb") as stdin:
        p = subprocess.run(cmd, stdin=stdin, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env, timeout=600)
    return p.stdout.decode("utf-8", "replace"), p.returncode


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--jvm", required=True)
    ap.add_argument("--rt", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--javac", default="javac")
    ap.add_argument("--java", default="java")
    ap.add_argument("--update", action="store_true")
    ap.add_argument("names", nargs="*")
    a = ap.parse_args()
    env = dict(os.environ)
    env.pop("JAVA_TOOL_OPTIONS", None)  # the JDK would announce it on stderr
    env.pop("CLASSPATH", None)
    classes = os.path.join(a.out, "classes")
    os.makedirs(classes, exist_ok=True)
    names = a.names or sorted(os.path.basename(p)[:-5] for p in glob.glob(os.path.join(TESTS, "*.java")))
    sources = [os.path.join(TESTS, n + ".java") for n in names]
    subprocess.run([a.javac, "--release", "21", "-d", classes] + sources, check=True, env=env)
    failed = []
    for n in names:
        stdin = os.path.join(TESTS, n + ".in")
        stdin = stdin if os.path.exists(stdin) else None
        jdk = run([a.java, "-Dstdout.encoding=UTF-8", "-Dstderr.encoding=UTF-8", "-cp", classes, n], stdin, env)
        exs = run([a.jvm, "-Xbootclasspath:" + a.rt, "-cp", classes, n], stdin, env)
        for kind, (text, status) in (("jdk", jdk), ("exs", exs)):
            with open(os.path.join(a.out, f"{n}.{kind}"), "w") as f:
                f.write(f"{text}[exit {status}]\n")
        if a.update:
            with open(os.path.join(TESTS, n + ".out"), "w") as f:
                f.write(jdk[0])
        if jdk == exs:
            print(f"PASS {n}")
        else:
            print(f"FAIL {n}: diff {a.out}/{n}.jdk {a.out}/{n}.exs")
            failed.append(n)
    print(f"{len(names) - len(failed)} of {len(names)} Java tests print what the JDK prints")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
