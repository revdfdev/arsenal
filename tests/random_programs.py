#!/usr/bin/env python3
"""Random programs whose output is known.

random_programs.py [seconds] [seed]

Writes programs that mix text, lists, maps, structs, references, blocks and
functions, and runs each statement in Python while writing it, in the order
BOUNDARIES.md promises. Every program must be accepted, print the same, and be
clean under ASan, LSan and UBSan.
"""
import copy
import os
import random
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FLAGS = "-std=c11 -g -O0 -w -fwrapv -fsanitize=address,undefined -fno-sanitize-recover=all".split()

HELPERS = '''struct Item { name: str, tags: []str, size: int }
struct Shelf { label: str, items: []Item, counts: []int }

fn item(name: str, size: int) -> Item {
    var tags = []str()
    tags.push(name + "#")
    return Item { name: name, tags: tags, size: size }
}

fn shelf(label: str, first: Item) -> Shelf {
    var items = []Item()
    items.push(first)
    return Shelf { label: label, items: items, counts: []int() }
}

fn eat_item(value: Item) -> str {
    return value.name + value.tags[0]
}

fn eat_texts(values: []str) -> int {
    return values.len()
}

fn eat_shelf(value: Shelf) -> int {
    return value.items.len() * 10 + value.counts.len()
}

fn rename(value: write Item, name: str) -> str {
    let old = value.name
    value.name = name + old
    value.tags.push(old)
    return old
}

fn reset(values: write []str) -> int {
    let count = values.len()
    values = values
    values.push("r" + "s")
    return count
}

fn add_item(value: write Shelf, added: Item) -> int {
    value.items.push(added)
    value.counts.push(value.items.len())
    return value.items.len()
}

fn label_of(value: read Shelf) -> str {
    return value.label
}

fn same(value: write Shelf) -> write Shelf {
    return value
}

fn join(a: str, b: str, c: str) -> str {
    return a + "(" + b + ")" + c
}

fn sum(a: int, b: int, c: int) -> int {
    return a * 100 + b * 10 + c
}

fn small(value: int) -> int! {
    if value % 3 == 0 {
        return fail("three" + "!")
    }
    return value
}
'''.replace("    values = values\n", "")

KINDS = ["int", "str", "texts", "item", "shelf", "map"]


class Maker:
    """Writes one function and keeps the value of each of its variables."""

    def __init__(self, rng):
        self.rng = rng
        self.names = 0
        self.scopes = [{}]      # name -> [kind, value, mutable, gone]
        self.lines = []
        self.output = []
        self.defers = [[]]

    # --- variables ---
    def find(self, kind, mutable=False):
        seen, found = set(), []
        for scope in reversed(self.scopes):
            for name, entry in scope.items():
                if name in seen:
                    continue
                seen.add(name)
                if entry[0] == kind and not entry[3] and (entry[2] or not mutable):
                    found.append(name)
        return self.rng.choice(sorted(found)) if found else None

    def entry(self, name):
        for scope in reversed(self.scopes):
            if name in scope:
                return scope[name]
        raise KeyError(name)

    def pinned(self):
        return {name for level in self.defers for (name, _) in level}

    def take(self, kind):
        """A variable to give away, or None."""
        name = self.find(kind)
        if not name or name in self.pinned():
            return None
        entry = self.entry(name)
        entry[3] = True
        return name, entry[1]

    # --- expressions: each returns (text, value) and has already happened ---
    def number(self, depth):
        rng = self.rng
        pick = rng.random()
        if depth <= 0 or pick < .2:
            name = self.find("int")
            if name and rng.random() < .7:
                return name, self.entry(name)[1]
            value = rng.randrange(1, 9)
            return str(value), value
        if pick < .3:
            left = self.number(depth - 1)
            right = self.number(depth - 1)
            if abs(left[1]) + abs(right[1]) < 10**9:
                return f"({left[0]} + {right[0]})", left[1] + right[1]
            return f"({left[0]} - {left[0]} + {right[0]})" if "(" not in left[0] else self.wrap(left, right)
        if pick < .4:
            parts = [self.number(depth - 1) for _ in range(3)]
            if all(abs(part[1]) < 10**6 for part in parts):
                return f"sum({', '.join(part[0] for part in parts)})", parts[0][1] * 100 + parts[1][1] * 10 + parts[2][1]
            return self.wrap(parts[0], self.wrap(parts[1], parts[2]))
        if pick < .5:
            text = self.text(depth - 1)
            return f"({text[0]}).len()", len(text[1])
        if pick < .6:
            name = self.find("texts")
            if name:
                return f"{name}.len()", len(self.entry(name)[1])
        if pick < .7:
            name = self.find("texts", True)
            if name and name not in self.pinned():
                values = self.entry(name)[1]
                values.append("rs")
                return f"reset(write {name})", len(values) - 1
        if pick < .8:
            taken = self.take("texts")
            if taken:
                return f"eat_texts({taken[0]})", len(taken[1])
        if pick < .9:
            name = self.find("shelf", True)
            if name and name not in self.pinned():
                added = self.item(depth - 1)
                if self.entry(name)[3]:
                    raise Retry
                return f"add_item(write {name}, {added[0]})", self.add_item(self.entry(name)[1], added[1])
        place = self.item_place(depth)
        if place:
            return f"{place[0]}.size", place[1]["size"]
        value = rng.randrange(1, 9)
        return str(value), value

    @staticmethod
    def wrap(left, right):
        """Uses both values without letting them grow."""
        return f"({left[0]} % 7 + {right[0]} % 7)", left[1] % 7 + right[1] % 7

    @staticmethod
    def add_item(shelf, added):
        shelf["items"].append(added)
        shelf["counts"].append(len(shelf["items"]))
        return len(shelf["items"])

    def item_place(self, depth):
        """An item that is stored somewhere: a variable or a list element."""
        if self.rng.random() < .5:
            name = self.find("item")
            if name:
                return name, self.entry(name)[1]
        name = self.find("shelf")
        if name:
            items = self.entry(name)[1]["items"]
            if items:
                index = self.rng.randrange(len(items))
                return f"{name}.items[{index}]", items[index]
        return None

    def text(self, depth):
        rng = self.rng
        pick = rng.random()
        if depth <= 0 or pick < .2:
            name = self.find("str")
            if name and rng.random() < .7:
                return name, self.entry(name)[1]
            value = rng.choice("abcdefg")
            return f'"{value}"', value
        if pick < .35:
            left = self.text(depth - 1)
            right = self.text(depth - 1)
            if len(left[1]) + len(right[1]) < 4000:
                return f"({left[0]} + {right[0]})", left[1] + right[1]
            raise Retry
        if pick < .5:
            parts = [self.text(depth - 1) for _ in range(3)]
            value = f"{parts[0][1]}({parts[1][1]}){parts[2][1]}"
            if len(value) > 4000:
                raise Retry
            return f"join({', '.join(part[0] for part in parts)})", value
        if pick < .6:
            taken = self.take("item")
            if taken:
                return f"eat_item({taken[0]})", taken[1]["name"] + taken[1]["tags"][0]
        if pick < .7:
            name = self.find("item", True)
            if name and name not in self.pinned():
                new = self.text(depth - 1)
                if self.entry(name)[3]:
                    raise Retry
                return f"rename(write {name}, {new[0]})", self.rename(self.entry(name)[1], new[1])
        if pick < .75:
            name = self.find("shelf")
            if name:
                return f"label_of(read {name})", self.entry(name)[1]["label"]
        if pick < .8:
            made = self.item(depth - 1)
            if made[0].startswith("item("):
                return f"{made[0]}.tags[0]", made[1]["tags"][0]
            return f"eat_item({made[0]})", made[1]["name"] + made[1]["tags"][0]
        if pick < .9:
            name = self.find("texts")
            if name and self.entry(name)[1]:
                values = self.entry(name)[1]
                index = rng.randrange(len(values))
                return f"{name}[{index}]", values[index]
        place = self.item_place(depth)
        if place:
            if rng.random() < .5:
                return f"{place[0]}.name", place[1]["name"]
            index = rng.randrange(len(place[1]["tags"]))
            return f"{place[0]}.tags[{index}]", place[1]["tags"][index]
        value = rng.choice("abcdefg")
        return f'"{value}"', value

    @staticmethod
    def rename(item, name):
        old = item["name"]
        if len(old) + len(name) > 4000:
            raise Retry
        item["name"] = name + old
        item["tags"].append(old)
        return old

    def texts(self, depth):
        if self.rng.random() < .3:
            taken = self.take("texts")
            if taken:
                return taken
        return "[]str()", []

    def item(self, depth):
        pick = self.rng.random()
        if pick < .35:
            taken = self.take("item")
            if taken:
                return taken
        name = self.text(depth - 1)
        if pick < .7:
            size = self.number(depth - 1)
            return f"item({name[0]}, {size[0]})", {"name": name[1], "tags": [name[1] + "#"], "size": size[1]}
        source = self.find("texts")
        if source and self.entry(source)[1] and source not in self.pinned():
            values = self.entry(source)[1]
            size = f"{source}.len()", len(values)
            self.entry(source)[3] = True
            return (f"Item {{ name: {name[0]}, size: {size[0]}, tags: {source} }}",
                    {"name": name[1], "tags": values, "size": size[1]})
        return f"item({name[0]}, 1)", {"name": name[1], "tags": [name[1] + "#"], "size": 1}

    def shelf(self, depth):
        if self.rng.random() < .3:
            taken = self.take("shelf")
            if taken:
                return taken
        place = self.find("item")
        if place and place not in self.pinned() and self.rng.random() < .5:
            value = self.entry(place)[1]
            self.entry(place)[3] = True
            return f"shelf({place}.name, {place})", {"label": value["name"], "items": [value], "counts": []}
        label = self.text(depth - 1)
        first = self.item(depth - 1)
        return f"shelf({label[0]}, {first[0]})", {"label": label[1], "items": [first[1]], "counts": []}

    def value(self, kind, depth):
        if kind == "map":
            taken = self.take("map") if self.rng.random() < .3 else None
            return taken or ("map[str]Item()", {})
        return {"int": self.number, "str": self.text, "texts": self.texts,
                "item": self.item, "shelf": self.shelf}[kind](depth)

    # --- statements ---
    def write(self, line):
        self.lines.append("    " * len(self.scopes) + line)

    def show(self, value):
        self.output.append("true" if value is True else "false" if value is False else str(value))

    def declare(self):
        kind = self.rng.choice(KINDS)
        text, value = self.value(kind, 3)
        mutable = self.rng.random() < .8
        name = None
        if self.rng.random() < .15:
            hidden = [n for scope in self.scopes[:-1] for n in scope if n not in self.scopes[-1]]
            if hidden:
                name = self.rng.choice(sorted(hidden))
        if not name:
            self.names += 1
            name = f"v{self.names}"
        self.write(f"{'var' if mutable else 'let'} {name} = {text}")
        self.scopes[-1][name] = [kind, value, mutable, False]

    def assign(self):
        kind = self.rng.choice(KINDS)
        choices = [n for scope in self.scopes for n, e in scope.items() if e[0] == kind and e[2]]
        choices = [n for n in choices if self.entry(n)[0] == kind and self.entry(n)[2] and n not in self.pinned()]
        if not choices:
            return
        name = self.rng.choice(sorted(choices))
        text, value = self.value(kind, 3)
        self.write(f"{name} = {text}")
        self.entry(name)[1] = value
        self.entry(name)[3] = False

    def change(self):
        """Changes something inside a variable."""
        pick = self.rng.randrange(7)
        if pick == 0:
            text, value = self.text(3)
            name = self.find("texts", True)
            if name and name not in self.pinned():
                self.write(f"{name}.push({text})")
                self.entry(name)[1].append(value)
                return
            self.write(f"say({text})")
            self.show(value)
        elif pick == 1:
            text, value = self.text(3)
            name = self.find("item", True)
            if name and name not in self.pinned():
                self.write(f"{name}.name = {text}")
                self.entry(name)[1]["name"] = value
                return
            self.write(f"say({text})")
            self.show(value)
        elif pick == 2:
            text, value = self.item(3)
            name = self.find("shelf", True)
            if name and name not in self.pinned():
                items = self.entry(name)[1]["items"]
                how = self.rng.randrange(3)
                if how == 0:
                    index = self.rng.randrange(len(items))
                    self.write(f"{name}.items[{index}] = {text}")
                    items[index] = value
                elif how == 1:
                    self.write(f"{name}.items.push({text})")
                    items.append(value)
                else:
                    self.write(f"same(write {name}).items.push({text})")
                    items.append(value)
                return
            self.write(f"say(eat_item({text}))")
            self.show(value["name"] + value["tags"][0])
        elif pick == 3:
            name = self.find("map", True)
            source = self.find("item")
            if name and source and not {name, source} & self.pinned():
                value = self.entry(source)[1]
                self.write(f"{name}.set({source}.name, {source})")
                self.entry(source)[3] = True
                self.entry(name)[1][value["name"]] = value
        elif pick == 4:
            name = self.find("map", True)
            if name and name not in self.pinned():
                values = self.entry(name)[1]
                # Pick the key first: building a key expression can already change
                # variables, such as a rename, so one must never be built and thrown away.
                if self.rng.random() < .5 and values:
                    known = self.rng.choice(sorted(values))
                    key = f'"{known}"', known
                else:
                    key = self.text(2)
                self.write(f"say({name}.del({key[0]}))")
                self.show(values.pop(key[1], None) is not None)
        elif pick == 5:
            name = self.find("texts", True)
            if name and self.entry(name)[1] and name not in self.pinned():
                text, value = self.text(3)
                if self.entry(name)[3]:
                    raise Retry
                values = self.entry(name)[1]
                index = self.rng.randrange(len(values))
                self.write(f"{name}[{index}] = {text}")
                values[index] = value
        else:
            place = self.item_place(2)
            if place:
                root = place[0].split(".")[0]
                if self.entry(root)[2] and root not in self.pinned():
                    self.write(f"{place[0]}.tags.push({place[0]}.name)")
                    place[1]["tags"].append(place[1]["name"])

    def print_value(self):
        text, value = self.rng.choice([self.number, self.text])(4)
        self.write(f"say({text})")
        self.show(value)

    def handle_error(self):
        text, value = self.number(2)
        self.names += 1
        name = f"v{self.names}"
        # The handler has to return, so only values that pass are used here.
        if value % 3 == 0:
            text, value = f"({text} + 1)", value + 1
        self.write(f"let {name} = small({text}) else err {{")
        self.write("    say(err)")
        self.write("    return")
        self.write("}")
        self.scopes[-1][name] = ["int", value, False, False]

    def later(self):
        name = self.find("str")
        if name:
            self.write(f"defer say({name})")
            self.defers[-1].append((name, self.entry(name)))

    def run_defers(self):
        for _, entry in reversed(self.defers.pop()):
            self.show(entry[1])

    def block(self, budget):
        """Runs one branch for real. The other one is written but never runs."""
        text, value = self.number(2)
        self.write(f"if {text} > 5 {{")
        before = copy.deepcopy((self.scopes, self.defers))
        gone = []
        for branch in (True, False):
            if not branch:
                self.write("} else {")
            runs = branch == (value > 5)
            saved = (self.scopes, self.defers, self.output)
            if not runs:
                self.scopes, self.defers = copy.deepcopy(before)
                self.output = []
            else:
                self.scopes, self.defers = copy.deepcopy(before)
            self.scopes.append({})
            self.defers.append([])
            self.statements(budget)
            self.run_defers()
            self.scopes.pop()
            gone.append({(i, n) for i, scope in enumerate(self.scopes) for n, e in scope.items() if e[3]})
            if runs:
                kept = (self.scopes, self.defers, self.output)
            self.scopes, self.defers, self.output = saved
        self.scopes, self.defers, self.output = kept
        for i, name in gone[0] | gone[1]:
            self.scopes[i][name][3] = True
        self.write("}")

    def statements(self, budget):
        for _ in range(budget):
            pick = self.rng.random()
            saved = copy.deepcopy((self.scopes, self.defers, self.names)), len(self.lines), len(self.output)
            try:
                if pick < .3:
                    self.declare()
                elif pick < .45:
                    self.assign()
                elif pick < .7:
                    self.change()
                elif pick < .85:
                    self.print_value()
                elif pick < .9:
                    self.handle_error()
                elif pick < .93:
                    self.later()
                elif len(self.scopes) < 4:
                    self.block(budget // 2)
            except Retry:
                self.scopes, self.defers, self.names = saved[0]
                del self.lines[saved[1]:]
                del self.output[saved[2]:]

    def finish(self):
        for name, (kind, value, _, gone) in self.scopes[0].items():
            if gone:
                continue
            if kind in ("int", "str"):
                self.write(f"say({name})")
                self.show(value)
            elif kind == "texts":
                for index, text in enumerate(value):
                    self.write(f"say({name}[{index}])")
                    self.show(text)
            elif kind == "item":
                self.write(f"say({name}.name + {name}.tags[{len(value['tags']) - 1}])")
                self.show(value["name"] + value["tags"][-1])
            elif kind == "shelf":
                self.write(f"say({name}.label + {name}.items[{len(value['items']) - 1}].name)")
                self.show(value["label"] + value["items"][-1]["name"])
            else:
                self.write(f"say({name}.len())")
                self.show(len(value))
        self.run_defers()


class Retry(Exception):
    """This statement cannot be written here."""


def make_program(seed):
    rng = random.Random(seed)
    source, output, calls = [HELPERS], [], []
    for number in range(12):
        maker = Maker(rng)
        maker.statements(25)
        maker.finish()
        source.append(f"fn test{number}() {{\n" + "\n".join(maker.lines) + "\n}\n")
        calls.append(f"    test{number}()")
        output += maker.output
    source.append("fn main() {\n" + "\n".join(calls) + "\n}\n")
    return "\n".join(source), "\n".join(output) + "\n"


def run_one(job):
    seed, folder, compiler, runtime = job
    source, expected = make_program(seed)
    path = os.path.join(folder, f"{seed}.beru")
    with open(path, "w") as file:
        file.write(source)
    made = subprocess.run([compiler, "emit", path], capture_output=True, text=True)
    if made.returncode:
        return f"{path}: refused: {made.stderr.strip()[:300]}"
    with open(path + ".c", "w") as file:
        file.write(made.stdout)
    program = path + ".run"
    built = subprocess.run(["cc", *FLAGS, "-I", os.path.join(ROOT, "runtime"), path + ".c", runtime,
                            "-o", program, "-pthread"], capture_output=True, text=True)
    if built.returncode:
        return f"{path}: does not build: {built.stderr.strip()[:300]}"
    ran = subprocess.run([program], capture_output=True, text=True)
    if ran.returncode or ran.stdout != expected:
        got, want = ran.stdout.split("\n"), expected.split("\n")
        line = next((i for i, pair in enumerate(zip(got, want)) if pair[0] != pair[1]), min(len(got), len(want)))
        return (f"{path}: line {line + 1}: expected {want[line:line + 1]}, got {got[line:line + 1]}, "
                f"exit {ran.returncode}: {ran.stderr.strip()[:500]}")
    for name in (path, path + ".c", program):
        os.remove(name)
    return None


def main():
    seconds = float(sys.argv[1]) if len(sys.argv) > 1 else 40
    seed = int(sys.argv[2]) if len(sys.argv) > 2 else random.randrange(10**6)
    folder = tempfile.mkdtemp(prefix="beru_random_")
    runtime = os.path.join(folder, "runtime.o")
    subprocess.run(["cc", *FLAGS, "-c", os.path.join(ROOT, "runtime", "beru_rt.c"), "-o", runtime], check=True)
    print(f"seed {seed}", flush=True)
    end = time.time() + seconds
    done, problems = 0, []
    with ThreadPoolExecutor(4) as pool:
        while time.time() < end and len(problems) < 5:
            jobs = [(seed * 10**6 + done + i, folder, os.path.join(ROOT, "beru"), runtime) for i in range(8)]
            problems += [problem for problem in pool.map(run_one, jobs) if problem]
            done += len(jobs)
    for problem in problems:
        print("FAIL", problem)
    print(f"{done} programs, {done * 12} functions, {len(problems)} failed")
    if not problems:
        subprocess.run(["rm", "-r", folder])
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
