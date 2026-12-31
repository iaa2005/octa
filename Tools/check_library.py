"""Checks a downloaded library: every picture a recipe names exists and can be decoded completely.

    python Tools/check_library.py Library/ambientcg
"""
import collections
import concurrent.futures
import os
import re
import sys

from PIL import Image


def check(job):
    name, path = job
    try:
        with Image.open(path) as image:
            image.load()
            return name, path, image.size, None
    except Exception as error:
        return name, path, None, str(error)


if __name__ == "__main__":
    folder = sys.argv[1]
    jobs, names, categories, ports = [], [], collections.Counter(), collections.Counter()
    for line in open(os.path.join(folder, "materials.txt"), encoding="utf-8"):
        fields = line.rstrip("\n").split("\t")
        if len(fields) < 3:
            continue
        names.append(fields[1])
        categories[fields[0]] += 1
        ports.update(f.split("=")[0] for f in fields if re.match(r"\w+=#", f))
        jobs += [(fields[1], os.path.join(folder, p)) for p in re.findall(r"file=@([^;\t]+)", line)]
    with concurrent.futures.ProcessPoolExecutor(6) as pool:
        results = list(pool.map(check, jobs, chunksize=16))
    broken = [r for r in results if r[3]]
    print(len(names), "materials,", len(set(names)), "different names,", len(jobs), "pictures,", len(broken), "broken")
    for name, path, _, error in broken[:20]:
        print("  ", name, path, error)
    print("sizes:", collections.Counter(r[2] for r in results if r[2]).most_common(6))
    print("inputs:", dict(ports))
    print(len(categories), "categories:", categories.most_common(12))
    sys.exit(bool(broken) or len(set(names)) != len(names))
