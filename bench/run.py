#!/usr/bin/env python3
"""Times each BeRu program here against the same program in C.

Prints the best of five runs. Both must print the same answer. The C is
built with -O2, the usual setting, and with -O3, which BeRu uses.
"""
import glob
import os
import subprocess
import sys
import tempfile
import time

RUNS = 5
HERE = os.path.dirname(os.path.abspath(__file__))
BERU = os.path.join(HERE, "..", "beru")


def build(name, folder):
    source = os.path.join(HERE, name)
    programs = [os.path.join(folder, name + end) for end in ("-O2", "-O3", "-beru")]
    for program, level in zip(programs, ("-O2", "-O3")):
        subprocess.run(["cc", "-std=c11", level, source + ".c", "-o", program], check=True)
    subprocess.run([BERU, "build", source + ".beru", "-o", programs[2]], check=True, stdout=subprocess.DEVNULL)
    return programs


def measure(programs):
    best = [float("inf")] * len(programs)
    answers = set()
    for _ in range(RUNS):
        for i, program in enumerate(programs):
            start = time.perf_counter()
            result = subprocess.run([program], capture_output=True, check=True)
            best[i] = min(best[i], time.perf_counter() - start)
            answers.add(result.stdout)
    return best, len(answers) == 1


def main():
    names = sorted(os.path.basename(path)[:-5] for path in glob.glob(os.path.join(HERE, "*.beru")))
    print("| Program | C `-O2` | C `-O3` | BeRu |\n|---|---|---|---|")
    with tempfile.TemporaryDirectory() as folder:
        for name in names:
            best, same = measure(build(name, folder))
            if not same:
                sys.exit(f"{name}: the answers differ")
            print(f"| `{name}` | " + " | ".join(f"{seconds:.2f} s" for seconds in best) + " |", flush=True)


if __name__ == "__main__":
    main()
