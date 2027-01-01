"""The order of functions in the program: what runs most lies together. The recompiled game is 88 MB of code, and the 1.9 MB
that do most of the work lay scattered over 660 pages. Reads the profile (build/forest.profdata, private like the generated
code), writes build/forest.order for the linker's -order_file.
    python3 -I tools/order.py build/forest.profdata build/forest.order"""
import math, re, subprocess, sys

text = subprocess.run(["xcrun", "llvm-profdata", "show", "--all-functions", "--counts", sys.argv[1]],
                      capture_output=True, text=True, errors="replace", check=True).stdout
seen, name = {}, None
for line in text.splitlines():
    if re.match(r"  \S.*:$", line):
        name = line.strip()[:-1].split(";")[-1]
    elif name and ("Block counts:" in line or "Function count:" in line):
        seen[name] = max([seen.get(name, 0)] + [int(x) for x in re.findall(r"\d+", line.split(":", 1)[1])])
# By tens; within one, as the name says: neighbours in the game's file are neighbours at work.
hot = sorted((n for n, c in seen.items() if c), key=lambda n: (-int(math.log10(seen[n])), n))
with open(sys.argv[2], "w") as f:
    f.writelines("_" + n + "\n" for n in hot)
print(f"order: {len(hot)} functions")
