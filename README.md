<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/banner-dark.svg">
  <img alt="BeRu: Strong foundations. Safe software." src="assets/banner.svg">
</picture>

# BeRu (`.beru`)

BeRu is an experimental, statically typed systems programming language and compiler that targets ISO C11. It is a prototype, working toward its first release, `v0.1`. It was called Arsenal until the end of 2026. The name is two elements, beryllium (Be) and ruthenium (Ru), and a nod to Beru of Solo Leveling.

## The Promise

> If a BeRu program compiles, BeRu is meant to make sure it never uses freed or out-of-bounds memory, and that mistakes are caught by the compiler or stop the program with a clear error. No garbage collector, no lifetime annotations.
>
> A program that breaks this is a bug in BeRu, and fixing it comes before anything else. Every known case is listed in [BOUNDARIES.md](BOUNDARIES.md#known-breaks), and every fix comes with a test so the same break cannot come back.

> **Status:** prototype, working toward the first release, `v0.1`. Not production-ready. Semantics, runtime internals, and APIs are incomplete and subject to change.

**New here?** Start with [the BeRu Guide](https://revdfdev.github.io/BeRu/): the language as it works today, where every example is run by the test suite.

## What BeRu Can Do Today

BeRu is not a full language yet. Today it can build small programs with structs, lists, maps, text, files, TCP sockets, and tasks that talk through pipes, with every memory mistake caught by the compiler or stopped while running.

It does not have generics, imports across folders, a standard library, a package manager, floating-point numbers, or ways to call C libraries yet. Most of the language is designed but not built: [DESIGN.md](DESIGN.md) shows what is coming, and [ROADMAP.md](ROADMAP.md) the order.

## Why Another Language

I am a fan of both Rust and Go. I like the simplicity of Go but hate the garbage collector. I love that Rust has no garbage collector but hate its syntax. BeRu is my attempt at both: Go's simplicity, Rust's memory safety without a garbage collector, and none of the lifetime labels.

## What It Is For

BeRu is aimed at small network programs and tools where C is unsafe and Go is too heavy. This is an aim, not a result: no real program of that kind has been written in BeRu yet.

**Why not Zig, Go or Rust?** Each is a good choice today, and BeRu is years behind all of them. The gap BeRu aims at is between them: Zig and C give control but leave memory safety to you; Go is simple and safe but brings a garbage collector; Rust is safe without one but asks you to learn lifetimes. BeRu wants Go's simplicity and Rust's safety without a garbage collector or lifetime labels, and it turns into plain C, so it should build wherever a C compiler and POSIX threads are available; so far it is tested only on Linux x86-64. Whether that gap is worth a new language is what the next releases have to show.

## What We Want

Three goals, under the promise, in this order:

1. **Safe:** memory mistakes are caught by the compiler, or stop the program with a clear error. Not up for trade.
2. **Easy:** few keywords, one way to do each thing, plain-English errors. Not up for trade either; where it clashes with safe, safe wins.
3. **Fast:** last. Matching Rust is enough.

## What We Do Not Claim

- **Not faster than C or Rust.** BeRu turns into C, and gcc or clang turn that into machine code. Its speed is theirs minus the cost of its checks, as the table below shows.
- **Not a replacement** for Rust, C, Zig, or Go.
- **Not for production** before `1.0`, which comes when BeRu is mature and people use it.
- **Not checked by anyone else yet.** Every test and audit so far is our own.

## How BeRu Is Built

BeRu is built with agentic development, and I use AI tools while building it. The design and every decision are mine, and whether a line was typed by me or by an AI tool, I can answer for it myself. The full statement is in [HOW_BERU_IS_BUILT.md](HOW_BERU_IS_BUILT.md).

## How the Compiler Works

```mermaid
flowchart LR
    A[".beru files"] --> L["lexer"] --> P["parser"] --> C["checker"] --> G["C generator"] --> S["C11 source"]
    S --> CC["gcc / clang -O3"] --> B["program"]
    R["runtime"] --> CC
```

- **Lexer** ([src/lexer.c](src/lexer.c)) splits the text into words, 26 of them keywords.
- **Parser** ([src/parser.c](src/parser.c)) builds the program's tree ([src/ast.h](src/ast.h)).
- **Checker** ([src/checker.c](src/checker.c)) decides what is allowed: types, moves, borrows, error handling, and what may cross threads. It also finds which references outlive their function and need a run-time check.
- **C generator** ([src/codegen.c](src/codegen.c)) writes readable ISO C11.
- **gcc or clang** compile that C with `-O3`; all the optimizing happens here. [src/main.c](src/main.c) runs it and links the result with the runtime.
- **Runtime** ([runtime/beru_rt.c](runtime/beru_rt.c)) holds lists, maps, pipes, tasks, strings, files and sockets, and the checks that happen while the program runs.

## The Memory Model

- **Ownership:** `let` (immutable) and `var` (mutable) bindings own their values. `struct`, `arena`, `[]T`, `map[K]V`, `file`, and `sock` move on transfer.
- **References:** `read` and `write` parameters that do not escape become raw C pointers. References that are stored or returned carry a generation number (`BeruGenRef`) that is checked at runtime.
- **Bounds:** every `[]T` index is checked at runtime.
- **Errors:** fallible functions return `T!`, and callers must handle the error with `else err { ... }` ending in `return`.
- **Concurrency:** `spawn` runs a function on its own OS thread, reusing finished threads, and `pipe(T)` is a bounded channel. `read`/`write` references cannot cross threads.
- **Output:** the compiler emits readable ISO C11 and builds it with the host C compiler, linked against a small POSIX-threads runtime.

## Progress

**Known breaks: one.** An audit on 2026-12-30 found programs that compiled and then used freed memory, gave different answers with gcc and clang, or ran with a typo. All of them are fixed, each with a test. The one left is a known limit: a task waiting forever on a pipe while other tasks keep running is not reported ([BOUNDARIES.md](BOUNDARIES.md#known-breaks)).

**Speed against C**, with every check on. Measured on 2026-12-29 with GCC 13.3 on an Intel i5-4300M laptop, best of five runs. `make bench` repeats it, and the programs are in [bench/](bench/).

| Program | C `-O2` | C `-O3` | BeRu | |
|---|---|---|---|---|
| `arithmetic` | 1.42 s | 1.43 s | 1.43 s | same |
| `primes` | 0.61 s | 0.63 s | 0.68 s | slower |
| `recursion` | 1.14 s | 0.93 s | 0.80 s | faster |
| `text` | 0.28 s | 0.28 s | 0.36 s | slower |
| `list_sum` | 0.21 s | 0.16 s | 0.43 s | 2 to 3 times slower |
| `fib` | 0.70 s | 0.74 s | 0.00 s | not a real result |

- `list_sum` is slow because every list access and every addition is checked, so the C compiler cannot add several numbers at once.
- In `fib` the C compiler sees that the same calls repeat and skips them. The answer is right, but it says nothing about speed.
- These are six small programs on one laptop. They do not show how a real program would do.

## Documentation & Entry Points

- [The BeRu Guide](https://revdfdev.github.io/BeRu/) ([source](guide/src/)) — learn the language as it works today; every example is run by the test suite.
- [DESIGN.md](DESIGN.md) — the whole language as decided so far, built or not, and why.
- [ROADMAP.md](ROADMAP.md) — what comes first, what waits, and explicit non-goals.
- [BOUNDARIES.md](BOUNDARIES.md) — the promise, its known breaks, frozen syntax, and compile-time vs runtime checks.
- [SECURITY.md](SECURITY.md) — compiler/runtime hardening flags, sanitizer verification status, and known open concerns.
- [CHANGELOG.md](CHANGELOG.md) — what each release changed, and what may break your code.
- [CONTRIBUTING.md](CONTRIBUTING.md) — how to report a break, run the tests and propose a change.
- [CODING_STYLE.md](CODING_STYLE.md) — how code in the compiler, the runtime and BeRu programs is written.

## Prerequisites, Build & Test

Tested on Linux (`x86-64`) with a C11 compiler (`cc`/`gcc`) and POSIX threads (`-pthread`).

```sh
make
make test
make sanitize  # the test programs under memory and thread checks
make fuzz      # broken programs; needs Python 3
make random    # random programs with known answers; needs Python 3
make bench     # speed against C; needs Python 3
make guide     # every example in the guide; needs Python 3
```

## Your First BeRu Program

Save as `hello.beru`:

```beru
fn greet(name: str) -> str! {
    if name.len() == 0 {
        return fail("name cannot be empty")
    }
    return "hello, " + name
}

fn main() {
    let msg = greet("systems") else err {
        say(err)
        return
    }
    say(msg)
}
```

Run it:

```sh
./beru run hello.beru
```

Other CLI modes:

```sh
./beru check main.beru         # parse and type/borrow check only (no main needed)
./beru emit  main.beru         # print generated ISO C11 to stdout
./beru build main.beru -o app  # compile native binary (needs a main without inputs)
```

Passing a directory compiles all regular `*.beru` files inside it (sorted alphabetically; symlinks and dotfiles ignored) as one unit:

```sh
./beru check tests/pkg_basic
./beru build tests/pkg_basic -o app
./beru run   tests/pkg_basic
```

## Runnable Examples (in `tests/`)

- Borrowing & `defer`: [tests/ok_borrow.beru](tests/ok_borrow.beru)
- Stored/returned generational references: [tests/ok_gen_ref.beru](tests/ok_gen_ref.beru)
- Error unions (`T!`) & propagation: [tests/ok_error_union.beru](tests/ok_error_union.beru)
- Bounds-checked lists & moves: [tests/ok_list.beru](tests/ok_list.beru), [tests/ok_move_list.beru](tests/ok_move_list.beru)
- Hash maps (`map[K]V`): [tests/ok_map.beru](tests/ok_map.beru)
- Fallible file handles: [tests/ok_file_handle.beru](tests/ok_file_handle.beru)
- Concurrency (`spawn` + `pipe`): [tests/ok_pipe_spawn.beru](tests/ok_pipe_spawn.beru)
- TCP sockets (`sock`): [tests/ok_tcp.beru](tests/ok_tcp.beru)
- Multi-file directory unit: [tests/pkg_basic/](tests/pkg_basic/)
- Runtime generational pool tests (C11): [tests/test_gen_pool.c](tests/test_gen_pool.c)

## Language Summary

This is the language as it works today. Much of it changes on the way to `v0.1`, such as `map[K]V` becoming `map<K, V>`: [DESIGN.md](DESIGN.md) has the design.

### Types
- Primitives: `int` (`int64_t`), `bool`, `str` (NUL-terminated C string), `void`
- Structs: `struct Name { field: Type, ... }` (may store `read`/`write` generational references; by-value recursive cycles are rejected)
- Builtins: `arena`, `pipe T`, `[]T`, `map[K]V` (`K` is `int` or `str`), `file`, `sock`
- References: `read T` (read-only), `write T` (mutable; one call cannot borrow the same variable twice if either borrow is `write`)
- Error union return types: `-> T!` (`void!` is not supported yet)

### Control Flow & Statements
- Statements end at a new line or `;`: `let sum = a b` and `12 500` are errors, and so is a `/*` comment that never closes
- Bindings: `let x = expr`, `let x: Type = expr`, `var x = expr`, `var x: Type = expr`, `let x = expr else err { ... }`
- Branching & loops: `if` / `else`, `for cond`, `for { ... }`, `break`, `continue` (`while cond` is still accepted but is being removed; write `for cond`)
- Functions: `fn name(params) -> Type { ... }` (return type optional, defaults to `void`)
- Scope exit: `defer call(...)` (runs on scope exit, `return`, `break`, and `continue`)
- Output & errors: `say(expr)` (`int`, `bool`, `str`), `fail(msg)` (inside `-> T!` functions only; a `main` that fails prints `error: <msg>` and exits with 1)

### Builtins & Methods
- **Lists (`[]T`):** `[]T()`, `[]T(cap)`, `.push(val)`, `.len()`, `xs[i]`, `xs[i] = val` (runtime bounds-checked)
- **Maps (`map[K]V`):** `map[K]V()`, `.set(k, v)`, `.get(k) -> V!`, `.has(k) -> bool`, `.del(k) -> bool`, `.len() -> int`
- **Strings (`str`):** freed when their last user is done; `+` (concat), `==`/`!=` (content comparison), `.len() -> int`
- **Values inside text:** `"age ${age}"` with any expression inside `${ }` that gives an `int`, `bool` or `str`; a value that may be an error must be handled first; `\$` is a plain `$`, so `\${` writes `${`
- **Files:** `read_file(path) -> str`, `write_file(path, text) -> bool`, `append_file(path, text) -> bool`, `file_exists(path) -> bool`, `remove_file(path) -> bool`; handles via `open_file(path, mode) -> file!` (`.read_line() -> str!`, `.read_all() -> str!`, `.write(text) -> bool`, `.close()`)
- **TCP Sockets:** `tcp_listen(host, port) -> sock!`, `tcp_connect(host, port) -> sock!` (`.accept() -> sock!`, `.read(max_bytes) -> str!`, `.write(text) -> bool`, `.close()`)
- **Concurrency & Arenas:** `pipe(T)`, `pipe(T, cap)` (`.send(val)`, `.take() -> T!`, `.close()`); `spawn fn(args...)`; `arena()`

### Operators
- Arithmetic: `+`, `-`, `*`, `/`, `%`, unary `-` (checked at runtime: dividing by zero, or a result that does not fit in an `int`, stops the program)
- Comparison: `<`, `<=`, `>`, `>=` on `int`; `==`, `!=` on `int`, `bool`, `str`, and pipes (references compare the values they refer to; pipes are equal when they are the same pipe)
- Logical: `&&`, `||`, `!`

## Current Limitations

Known gaps today (full details in [BOUNDARIES.md](BOUNDARIES.md) and [SECURITY.md](SECURITY.md)):
- Every task that is running or waiting holds an OS thread, so tens of thousands at once are not practical.
- No cross-folder `import` system, generics, TLS, IPv6/DNS, or byte-buffer type yet.
- Tested on Linux x86-64 only; not recommended for untrusted-facing services before `1.0`.

## License

BeRu is licensed under either of [Apache License 2.0](LICENSE-APACHE) or [MIT](LICENSE-MIT), at your option.
