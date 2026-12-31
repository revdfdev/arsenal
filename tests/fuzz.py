#!/usr/bin/env python3
"""Feeds broken programs to the compiler.

Each one is a test program with a few words changed, or random bytes. The
compiler must not crash or hang, and any program it accepts must be valid C.

    python3 tests/fuzz.py [seconds] [seed]

A failing program is saved in tests/.tmp/fuzz.
"""
import collections
import glob
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile
import time
from multiprocessing import Pool

WORKERS = 4
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FOUND = "tests/.tmp/fuzz"
WORD = re.compile(r'"(?:\\.|[^"\\\n])*"|\w+|->|==|!=|<=|>=|&&|\|\||\s+|.', re.S)
TYPES = ["int", "bool", "str", "[]int", "[]str", "[][]int", "map[str]int", "pipe int",
         "file", "sock", "arena", "read int", "read str", "write []int", "void"]
VALUES = ["0", "1", "-1", '""', "true", "[]int()", "x", "read x", "write x", "arena()",
          "pipe(int, 1)", "map[int]str()", '"a" + "b"', "9223372036854775807"]

TEXT_PARTS = ["\\" + letter for letter in "abfnrtv0127?xuUqz'"] + ["\\xff", "\\x100", "\\u00e9", "??/", "%s", "é"]


def scramble(rng, programs):
    words = list(rng.choice(programs))
    places = [i for i, word in enumerate(words) if not word.isspace()]
    for _ in range(rng.choice([1, 1, 1, 2, 3])):
        i, j = rng.choice(places), rng.choice(places)
        change = rng.randrange(8)
        if change == 0:
            words[i] = ""
        elif change == 1:
            words[i] = words[j]
        elif change == 2:
            words[i] += " " + words[i]
        elif change == 3:
            words[i] = rng.choice(TYPES)
        elif change == 4:
            words[i] = rng.choice(VALUES)
        elif change == 5:
            words[i], words[j] = words[j], words[i]
        elif change == 6:
            texts = [place for place in places if words[place].startswith('"')]
            if texts:
                i = rng.choice(texts)
                cut = rng.randrange(1, max(2, len(words[i])))
                words[i] = words[i][:cut] + rng.choice(TEXT_PARTS) + words[i][cut:]
        else:
            other = rng.choice(programs)
            start = rng.randrange(len(other))
            words[i] = "".join(other[start:start + rng.randrange(1, 12)])
    return "".join(words).encode()


def damage(rng, programs):
    data = bytearray("".join(rng.choice(programs)).encode())
    for _ in range(rng.randrange(1, 6)):
        data[rng.randrange(len(data))] = rng.randrange(256)
    return bytes(data[:rng.randrange(1, len(data) + 1)])


def problem_with(compiler, path):
    """Returns (was accepted, problem or None)."""
    try:
        result = subprocess.run([compiler, "emit", path], capture_output=True, timeout=20,
                                env=dict(os.environ, ASAN_OPTIONS="detect_leaks=0"))
    except subprocess.TimeoutExpired:
        return False, "the compiler did not finish"
    errors = result.stderr.decode(errors="replace")
    if result.returncode < 0 or "Sanitizer" in errors or "runtime error:" in errors:
        return False, "the compiler crashed: " + errors[-1500:]
    if result.returncode != 0:
        return False, None
    c = subprocess.run(["cc", "-std=c11", "-fsyntax-only", "-Iruntime", "-x", "c", "-"],
                       input=result.stdout, capture_output=True)
    if c.returncode != 0 or b"warning:" in c.stderr:
        return True, "accepted, but the C is wrong: " + c.stderr.decode(errors="replace")[:1500]
    return True, None


def work(job):
    compiler, folder, seconds, seed = job
    rng = random.Random(seed)
    programs = []
    for name in sorted(glob.glob("tests/ok_*.beru")):
        with open(name, encoding="utf-8") as source:
            programs.append(WORD.findall(source.read()))
    path = os.path.join(folder, f"{seed}.beru")
    counts = collections.Counter()
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        make = scramble if rng.random() < 0.8 else damage
        with open(path, "wb") as target:
            target.write(make(rng, programs))
        accepted, problem = problem_with(compiler, path)
        counts["programs"] += 1
        counts["accepted"] += accepted
        if problem:
            counts["failed"] += 1
            saved = f"{FOUND}/{seed}-{counts['failed']}.beru"
            shutil.copy(path, saved)
            print(f"FAIL {saved}: {problem}", flush=True)
    return counts


def main():
    seconds = float(sys.argv[1]) if len(sys.argv) > 1 else 45
    seed = int(sys.argv[2]) if len(sys.argv) > 2 else random.randrange(10**6)
    os.chdir(ROOT)
    os.makedirs(FOUND, exist_ok=True)
    print(f"seed {seed}", flush=True)
    with tempfile.TemporaryDirectory() as folder:
        compiler = os.path.join(folder, "beru")
        subprocess.run(["cc", "-std=c11", "-g", "-O1", "-fsanitize=address,undefined",
                        *sorted(glob.glob("src/*.c")), "-o", compiler, "-pthread"], check=True)
        jobs = [(compiler, folder, seconds, seed * WORKERS + n) for n in range(WORKERS)]
        with Pool(WORKERS) as pool:
            total = sum(pool.map(work, jobs), collections.Counter())
    print(f"{total['programs']} programs, {total['accepted']} accepted, {total['failed']} failed")
    return 1 if total["failed"] else 0


if __name__ == "__main__":
    sys.exit(main())
