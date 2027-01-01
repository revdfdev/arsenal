#!/usr/bin/env python3
"""Runs every BeRu example in the guide, so the guide cannot drift from the compiler.

A ```beru block is a whole program. The ```text block right after it is what the
program must print. Other kinds of block:
  ```beru,ignore        a piece of a program, not run
  ```beru,compile_fail  must be refused; each line of the ```text block after it is part of the error
  ```beru,should_stop   must stop while running; each line of the ```text block is part of the message
"""

import pathlib
import re
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
COMPILER = ROOT / "beru"
BLOCK = re.compile(r"```([^\n]*)\n(.*?)```", re.DOTALL)
TIME_LIMIT = 60


def blocks_in(page):
    text = page.read_text()
    return [
        (match.group(1).strip(), match.group(2), text.count("\n", 0, match.start()) + 1)
        for match in BLOCK.finditer(text)
    ]


def check_example(kind, source, expected, folder):
    program = pathlib.Path(folder) / "example.beru"
    program.write_text(source)
    command = "check" if kind == "compile_fail" else "run"
    try:
        result = subprocess.run(
            [str(COMPILER), command, str(program)],
            cwd=folder, capture_output=True, text=True, timeout=TIME_LIMIT,
        )
    except subprocess.TimeoutExpired:
        return f"took longer than {TIME_LIMIT} seconds"
    output = result.stdout + result.stderr
    if kind == "beru":
        if result.returncode != 0:
            return f"exited with {result.returncode}: {output.strip()}"
        if output.rstrip("\n") != expected.rstrip("\n"):
            return f"expected:\n{expected}got:\n{output}"
        return None
    if result.returncode == 0:
        return "was expected to fail, but it did not"
    for wanted in expected.strip().splitlines():
        if wanted.strip() not in output:
            return f"expected the message to contain '{wanted.strip()}', got: {output.strip()}"
    return None


def main():
    if not COMPILER.exists():
        print(f"no compiler at {COMPILER}: run make first")
        return 1
    passed = failed = 0
    for page in sorted((ROOT / "guide" / "src").glob("*.md")):
        found = blocks_in(page)
        for position, (info, source, line) in enumerate(found):
            words = [word.strip() for word in info.split(",")]
            if words[0] != "beru" or "ignore" in words:
                continue
            kind = "beru"
            if "compile_fail" in words:
                kind = "compile_fail"
            elif "should_stop" in words:
                kind = "should_stop"
            name = f"{page.relative_to(ROOT)}:{line}"
            following = found[position + 1] if position + 1 < len(found) else None
            if following is None or following[0] != "text":
                print(f"FAIL {name}: no ```text block after the example")
                failed += 1
                continue
            with tempfile.TemporaryDirectory() as folder:
                problem = check_example(kind, source, following[1], folder)
            if problem:
                print(f"FAIL {name}: {problem}")
                failed += 1
            else:
                passed += 1
    print(f"guide examples: {passed} passed, {failed} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
