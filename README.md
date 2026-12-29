# Arsenal (`.ars`)

Arsenal is an experimental, statically typed systems programming language and compiler that targets ISO C11 (`v0.1` prototype).

## The Promise

> If an Arsenal program compiles, it never uses freed or out-of-bounds memory. Mistakes are caught by the compiler or stop the program with a clear error. No garbage collector, no lifetime annotations.

**`v0.1` does not keep this promise yet.** The known failing cases are in [BOUNDARIES.md](BOUNDARIES.md#where-v01-breaks-the-promise), and fixing them comes before any new feature ([ROADMAP.md](ROADMAP.md)).

> **Status:** Active `v0.1` prototype — not a release, announcement, or production-ready language. Semantics, runtime internals, and APIs are incomplete and subject to change.

## How It Works

- **Ownership:** `let` (immutable) and `var` (mutable) bindings own their values. `struct`, `arena`, `[]T`, `map[K]V`, `file`, and `sock` move on transfer.
- **References:** `read` and `write` parameters that do not escape become raw C pointers. References that are stored or returned carry a generation number (`ArsGenRef`) that is checked at runtime.
- **Bounds:** every `[]T` index is checked at runtime.
- **Errors:** fallible functions return `T!`, and callers must handle the error with `else err { ... }` ending in `return`.
- **Concurrency:** `spawn` runs a function on its own OS thread, reusing finished threads, and `pipe(T)` is a bounded channel. `read`/`write` references cannot cross threads.
- **Output:** the compiler emits readable ISO C11 and builds it with the host C compiler, linked against a small POSIX-threads runtime.

Arsenal does not claim to replace Rust, C, Zig, or Go.

## Progress

**The memory half of the promise:** no known way to break it today. Two were found and fixed on 2026-12-29. Calling a method on a result that could be an error, such as `rows().len()`, used the error as if it were a list. Naming one field twice in a struct value left another field broken, and pushing to it wrote outside its memory. There may be more.

**The mistakes half:** not kept yet. These still pass without an error; [BOUNDARIES.md](BOUNDARIES.md#where-v01-breaks-the-promise) has the details:

- one task waiting forever on a pipe while others keep running
- defining a function with the name of a built-in one, such as `print`: calls go to the built-in one, and some of these programs crash the compiler

**Speed against C**, with every check on. Measured on 2026-12-29 with GCC 13.3 on an Intel i5-4300M laptop, best of five runs. `make bench` repeats it, and the programs are in [bench/](bench/).

| Program | C `-O2` | C `-O3` | Arsenal | |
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

- [ROADMAP.md](ROADMAP.md) — what comes first, what waits, and explicit non-goals.
- [BOUNDARIES.md](BOUNDARIES.md) — the promise, where `v0.1` breaks it, frozen syntax, and compile-time vs runtime checks.
- [SECURITY.md](SECURITY.md) — compiler/runtime hardening flags, sanitizer verification status, and known open concerns.

### Compiler & Runtime Source

- Driver & directory compilation: [src/main.c](src/main.c)
- Tokenizer (26 keywords): [src/lexer.h](src/lexer.h), [src/lexer.c](src/lexer.c)
- AST & type definitions: [src/ast.h](src/ast.h)
- Recursive-descent parser (nesting cap 256): [src/parser.c](src/parser.c)
- Type, ownership, borrow, escape, error-union, and concurrency checker: [src/checker.c](src/checker.c)
- ISO C11 code generator: [src/codegen.c](src/codegen.c)
- C11 runtime (`arena`, generational slot pool, `[]T`, `map[K]V`, `pipe`, `spawn`, `str`, `file`, `sock`, checked arithmetic): [runtime/arsenal_rt.h](runtime/arsenal_rt.h), [runtime/arsenal_rt.c](runtime/arsenal_rt.c)

## Prerequisites, Build & Test

Tested on Linux (`x86-64`) with a C11 compiler (`cc`/`gcc`) and POSIX threads (`-pthread`).

```sh
make
make test
make sanitize  # the test programs under memory and thread checks
make fuzz      # broken programs; needs Python 3
make random    # random programs with known answers; needs Python 3
make bench     # speed against C; needs Python 3
```

## Your First Arsenal Program

Save as `hello.ars`:

```ars
fn greet(name: str) -> str! {
    if name.len() == 0 {
        return fail("name cannot be empty")
    }
    return "hello, " + name
}

fn main() {
    let msg = greet("systems") else err {
        print(err)
        return
    }
    print(msg)
}
```

Run it:

```sh
./arsenal run hello.ars
```

Other CLI modes:

```sh
./arsenal check main.ars         # parse and type/borrow check only (no main needed)
./arsenal emit  main.ars         # print generated ISO C11 to stdout
./arsenal build main.ars -o app  # compile native binary (needs a main without inputs)
```

Passing a directory compiles all regular `*.ars` files inside it (sorted alphabetically; symlinks and dotfiles ignored) as one unit:

```sh
./arsenal check tests/pkg_basic
./arsenal build tests/pkg_basic -o app
./arsenal run   tests/pkg_basic
```

## Runnable Examples (in `tests/`)

- Borrowing & `defer`: [tests/ok_borrow.ars](tests/ok_borrow.ars)
- Stored/returned generational references: [tests/ok_gen_ref.ars](tests/ok_gen_ref.ars)
- Error unions (`T!`) & propagation: [tests/ok_error_union.ars](tests/ok_error_union.ars)
- Bounds-checked lists & moves: [tests/ok_list.ars](tests/ok_list.ars), [tests/ok_move_list.ars](tests/ok_move_list.ars)
- Hash maps (`map[K]V`): [tests/ok_map.ars](tests/ok_map.ars)
- Fallible file handles: [tests/ok_file_handle.ars](tests/ok_file_handle.ars)
- Concurrency (`spawn` + `pipe`): [tests/ok_pipe_spawn.ars](tests/ok_pipe_spawn.ars)
- TCP sockets (`sock`): [tests/ok_tcp.ars](tests/ok_tcp.ars)
- Multi-file directory unit: [tests/pkg_basic/](tests/pkg_basic/)
- Runtime generational pool tests (C11): [tests/test_gen_pool.c](tests/test_gen_pool.c)

## Language Summary

### Types
- Primitives: `int` (`int64_t`), `bool`, `str` (NUL-terminated C string), `void`
- Structs: `struct Name { field: Type, ... }` (may store `read`/`write` generational references; by-value recursive cycles are rejected)
- Builtins: `arena`, `pipe T`, `[]T`, `map[K]V` (`K` is `int` or `str`), `file`, `sock`
- References: `read T` (read-only), `write T` (mutable; one call cannot borrow the same variable twice if either borrow is `write`)
- Error union return types: `-> T!` (`void!` is not supported yet)

### Control Flow & Statements
- Bindings: `let x = expr`, `let x: Type = expr`, `var x = expr`, `var x: Type = expr`, `let x = expr else err { ... }`
- Branching & loops: `if` / `else`, `while cond`, `for cond`, `for { ... }`, `break`, `continue`
- Functions: `fn name(params) -> Type { ... }` (return type optional, defaults to `void`)
- Scope exit: `defer call(...)` (runs on scope exit, `return`, `break`, and `continue`)
- Output & errors: `print(expr)` (`int`, `bool`, `str`), `fail(msg)` (inside `-> T!` functions only)

### Builtins & Methods
- **Lists (`[]T`):** `[]T()`, `[]T(cap)`, `.push(val)`, `.len()`, `xs[i]`, `xs[i] = val` (runtime bounds-checked)
- **Maps (`map[K]V`):** `map[K]V()`, `.set(k, v)`, `.get(k) -> V!`, `.has(k) -> bool`, `.del(k) -> bool`, `.len() -> int`
- **Strings (`str`):** freed when their last user is done; `+` (concat), `==`/`!=` (content comparison), `.len() -> int`
- **Files:** `read_file(path) -> str`, `write_file(path, text) -> bool`, `append_file(path, text) -> bool`, `file_exists(path) -> bool`, `remove_file(path) -> bool`; handles via `open_file(path, mode) -> file!` (`.read_line() -> str!`, `.read_all() -> str!`, `.write(text) -> bool`, `.close()`)
- **TCP Sockets:** `tcp_listen(host, port) -> sock!`, `tcp_connect(host, port) -> sock!` (`.accept() -> sock!`, `.read(max_bytes) -> str!`, `.write(text) -> bool`, `.close()`)
- **Concurrency & Arenas:** `pipe(T)`, `pipe(T, cap)` (`.send(val)`, `.take() -> T!`, `.close()`); `spawn fn(args...)`; `arena()`

### Operators
- Arithmetic: `+`, `-`, `*`, `/`, `%`, unary `-` (checked at runtime: dividing by zero, or a result that does not fit in an `int`, stops the program)
- Comparison: `<`, `<=`, `>`, `>=` on `int`; `==`, `!=` on `int`, `bool`, `str`, and pipes (references compare the values they refer to; pipes are equal when they are the same pipe)
- Logical: `&&`, `||`, `!`

## Current Limitations

Known gaps in `v0.1` (full details in [BOUNDARIES.md](BOUNDARIES.md) and [SECURITY.md](SECURITY.md)):
- Every task that is running or waiting holds an OS thread, so tens of thousands at once are not practical.
- No cross-folder `import` system, generics, TLS, IPv6/DNS, or byte-buffer type yet.
- Tested on Linux x86-64 only; not recommended for untrusted-facing services in `v0.1`.
