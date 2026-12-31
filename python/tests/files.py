# standard input, files and directories
import os, sys, json

total = 0
names = []
for line in sys.stdin:
    line = line.strip()
    if not line:
        continue
    name, qty = line.split(",")
    names.append(name)
    total += int(qty)
print("read", len(names), "lines, total", total, "first", names[0])

here = os.path.dirname(os.path.abspath(__file__))
work = os.path.join(here, "files_work")
if os.path.isdir(work):
    for f in os.listdir(work):
        os.remove(os.path.join(work, f))
    os.rmdir(work)
os.mkdir(work)
path = os.path.join(work, "out.txt")
with open(path, "w") as f:
    for i, n in enumerate(names):
        f.write(f"{i}: {n}\n")
    print("lines:", len(names), file=f)
with open(path) as f:
    print(repr(f.readline()), f.readline().rstrip())
    rest = f.read()
print(rest.count("\n"), rest.splitlines()[-1])
with open(path, "a") as f:
    f.write("appended\n")
print(open(path).read().splitlines()[-1], os.path.getsize(path), os.path.exists(path), os.path.isfile(work))

data = {"names": names, "total": total, "ok": True}
with open(os.path.join(work, "data.json"), "w") as f:
    json.dump(data, f)
with open(os.path.join(work, "data.json")) as f:
    print(json.load(f) == data)

with open(os.path.join(work, "bin.dat"), "wb") as f:
    f.write(bytes(range(256)))
with open(os.path.join(work, "bin.dat"), "rb") as f:
    b = f.read()
print(len(b), b[:4], b[-1], sum(b))

print(sorted(os.listdir(work)))
os.rename(os.path.join(work, "out.txt"), os.path.join(work, "renamed.txt"))
print(sorted(os.listdir(work)))
for f in os.listdir(work):
    os.remove(os.path.join(work, f))
os.rmdir(work)
print(os.path.exists(work))
try:
    open(os.path.join(work, "missing.txt"))
except FileNotFoundError as e:
    print("FileNotFoundError", e.errno)
sys.stdout.write("done\n")
sys.exit(3)
