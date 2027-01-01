# Roadmap

Status: prototype, working toward the first release, `v0.1`. This is the plan, not a promise of dates. What each feature looks like is in [DESIGN.md](DESIGN.md).

## Implemented

These tests cover each feature on its own. What is known to fail is listed in [BOUNDARIES.md](BOUNDARIES.md#known-breaks).

| Milestone | Scope | Verification |
| :--- | :--- | :--- |
| Plain reference keywords | `read` / `write` (replacing `view` / `mut`) | `make test` |
| Generational slot pool | `BeruGenPool`, `BeruGenRef`, odd/even `uint64_t` generation parity, `static inline beru_gen_deref` | `tests/test_gen_pool.c` (basic, stale deref, stale-after-reuse, double-free) |
| Escape analysis for `read`/`write` | Non-escaping params → raw pointers (`0.00 s` vs C `0.00 s` in 50M-iter bench); escaping refs → `BeruGenRef` (`0.02 s` vs C `0.00 s`) | `ok_borrow`, `ok_gen_ref`, `err_gen_stale`, ASan/LSan/UBSan |
| Bounds-checked `[]T` lists | `[]T()`, `.push`, `.len`, `xs[i]` read/write, move-zeroing for plain variables on transfer/reassign/`spawn` | `ok_list`, `ok_move_list`, `ok_gen_list_ref`, `err_list_oob`, ASan/LSan/UBSan |
| Basic `str` ops | `s.len()`, `==`/`!=` content equality, `+` concat | `ok_str`, `ok_sec_fixes`, ASan/LSan/UBSan |
| File I/O builtins | `read_file`, `write_file`, `append_file`, `file_exists`, `remove_file` | `ok_file_io`, `err_file_read_missing`, ASan/LSan/UBSan |
| Error unions `T!` | `-> T!`, `fail(msg)`, mandatory `else err { ... }` ending in `return`, expression-level rejection of unhandled `T!` | `ok_error_union`, `err_unhandled_error`, `err_fail_outside_fallible`, `err_fallible_in_expr` |
| Fallible `file` handles | `open_file(path, mode) -> file!`, `.read_line`, `.read_all`, `.write`, `.close` (auto-close on exit) | `ok_file_handle`, `err_file_write_immut`, ASan/LSan/UBSan |
| `map[K]V` hash tables | Open addressing, per-map seeded hashes (`getrandom` / `/dev/urandom`), tombstone reuse, `.get -> V!` | `ok_map`, ASan/LSan/UBSan |
| Directory compilation | `beru check/emit/build/run <dir>` compiles regular `*.beru` files sorted alphabetically (`lstat`, ignores symlinks) | `tests/pkg_basic` |
| Moving owned values into structs | A list, map, file, socket, arena, or pipe moved into a struct literal is no longer freed by the original variable | `ok_struct_owns_list`, `ok_struct_owns_pipe`, ASan |
| Struct cleanup | Values owned by a struct in a variable are freed at scope exit, early `return`, `continue`, and reassignment of the variable or a field | `ok_struct_cleanup`, `ok_struct_closes_files`, `ok_struct_into_container`, ASan/LSan, TSan |
| Container cleanup | Structs in lists, maps, and pipes are freed with the container, on map replace and delete, and on send to a closed pipe; unused return values are freed | `ok_container_cleanup`, `ok_closed_pipe_struct`, ASan/LSan, TSan |
| Move tracking on every path | Moves are followed through `if`/`else`, loop rounds, `break`, `continue`, and error handlers; a non-void function must return on every path | `ok_move_paths`, `err_move_in_loop`, `err_move_before_continue`, `err_move_in_one_branch`, `err_move_before_break`, `err_missing_return`, `err_missing_return_loop`, `err_missing_return_after_loop`, `err_missing_return_second`, `ok_nested_loops` |
| Evaluation order | Arguments, struct fields, and operands run left to right; an assigned value runs before its target | `ok_eval_order`, `ok_eval_order_refs`, ASan |
| Moving owned values out | Rejected for struct fields, list elements, and map values; pipes are shared and retained | `err_move_field`, `err_return_field`, `err_move_element`, `err_map_get_owned`, `ok_owned_in_place`, `ok_pipe_shared_field`, ASan |
| Returning owned values | A returned map, file, socket, or pipe is no longer freed by the function that returns it | `ok_return_owned` (map, file, pipe), ASan |
| Taking from a closed pipe | Gives an empty value with working lists and maps, at any depth | `ok_closed_pipe_struct`, `ok_closed_pipe_fields`, ASan |
| Pipes through references | `send`, `take`, and `close` work through `read`, `write`, saved, and returned references; stale ones stop the program | `ok_pipe_references`, `ok_call_on_returned_reference`, `err_stale_pipe_*`, ASan, TSan |
| Equality through references | `==` and `!=` compare the values, not addresses; a stale reference stops the program; lists, maps, files, and sockets are rejected | `ok_reference_equality`, `ok_pipe_equality`, `err_stale_equality_*`, `err_equality_*`, ASan |
| Read-only values | `let` and `read` values cannot be changed through struct fields, list elements, or function results either | `ok_change_through_paths`, `err_read_only_*` |
| Values no variable holds | Methods, fields, and elements work straight on a function result or a new value (`make().len()`, `make()[0]`), which is freed right after | `ok_methods_on_results`, `ok_results_stay_small` (memory limit), ASan, TSan |
| Returning a referenced value | The slot is given back when its value is returned, so memory stays flat and old references are caught | `ok_return_referenced_value` (memory limit), `err_reference_after_return`, `err_reference_after_slot_reuse`, ASan, TSan |
| Nested containers | Lists hold lists, maps, files, sockets, and pipes; pipes carry lists, maps, and sockets | `ok_list_of_lists`, `ok_list_closes_files`, `ok_pipe_of_lists`, ASan, TSan |
| Passing saved references | Saved references work as arguments, to by-value parameters, and inside `else err` | `ok_pass_saved_reference`, `ok_save_input_reference`, `ok_reference_in_handler`, ASan |
| Loop control | `for { ... }`, `for cond { ... }`, `break`, `continue` with loop-depth cleanup | `ok_loops`, `err_break_outside_loop` |
| Thread reuse | A finished thread takes the next `spawn`; at most 64 wait idle, the rest exit | `ok_many_tasks`, `ok_threads_save_refs`, ASan, TSan |
| Secure TCP sockets (`sock`) | `tcp_listen`, `tcp_connect`, `.accept` (5s timeouts), `.read(1..65536)`, `.write` (`MSG_NOSIGNAL`), `.close` | `ok_tcp`, ASan/LSan/UBSan, TSan |

## Releases at a Glance

| Release | What it holds | Status |
| :--- | :--- | :--- |
| `v0.1` | The foundation, the core language, Colony basics, calling C, the standard library, and real programs including an HTTP server | In progress |
| After `v0.1` | Shared memory, crash recovery, routines, the package registry, editor tools | Planned |
| `1.0` | When BeRu is mature and people use it | Not dated |

The foundation comes before features. A feature that weakens the promise does not go in, at any stage.

## The Road to `v0.1`

Five stages, in this order. After each stage a preview goes on GitHub, clearly labelled as a preview and not a release, so people can try it and try to break it while problems are still cheap to fix.

### 1. The Foundation (in progress)

**Done:**
- Renamed from Arsenal to BeRu.
- Values inside text: `"age ${age}"`, with any expression inside `${ }`.
- Closing a file no longer stops a program for a failed write that `write` already reported.
- The random tester no longer expects an answer a program cannot give.
- The interrupted-network test has a time limit, so it fails instead of hanging.
- Generated C goes in `TMPDIR` when it is set.

**Left, in this order:**
1. A saved or returned reference that may outlive its value is a compile error, not a run-time stop. The checker rejects what it cannot prove, even if that rejects some safe programs. No lifetime labels. The run-time check stays as a backup until an audit passes.
2. A variable or input that is never used, and code after `return`, `break` or `continue`, are compile errors.
3. `void!`: a function that returns nothing but can fail. The call must handle it with `else err { }`.
4. `else err { }` may end in `break` or `continue`, not only `return`.
5. Tests that try to share memory between tasks, then an audit, before the promise says "no data races".
6. `main` is `fn main()` (preferred) or `fn main() -> void!`, and any other return type is a compile error. Today a returned value is ignored, so `-> int` always exits with 0.
7. Teach the random tester pipes, tasks and saved references.
8. The rest of the last review: `INT64_MIN % -1` stops with a true message.
9. Run clang and the memory checker on every change, not only gcc.
10. A fresh audit, since the last one found bugs after every test had passed.

**Done when:** every item has its tests, the full suite and the sanitizers pass, and the audit finds no new way to break the promise.

### 2. The Core Language

Each part has a design in [DESIGN.md](DESIGN.md) and is built with its tests:

- `T?` for a value that may be `none`, with no `!!`. `map.get` and `pipe.take` give `T?`, which breaks code that uses `else err` on them.
- Errors with kinds: `fail(not_found, "...")` and `err.kind`.
- Multiple return values.
- `enum` and `when`.
- Extension functions as methods, `public` names, and generics with angle brackets (`map<str, int>`, `fn first<T>`).
- The three kinds of list (`[]T`, `[+]T`, `[64]T`), slices (`xs[1:3]`), and one-line lists and maps (`[1, 2, 3]`, `["ann": 30]`).
- List methods: `push`, `insert`, `pop`, `remove_at`, `clear`, `contains`, `index_of`, `sort`, `reverse`, `reduce`.
- Loops with `range`, `for x in list`, and `++` as a statement; `while` is removed, since `for cond { }` already does its job.
- Numbers: `float`, `byte`, and the sized types such as `u16`. Durations like `5s`.

### 3. Colony Basics

- `colony new`, `build`, `run` and `test`, with `beru.toml` and `beru.lock`.
- Imports by full path, like Go's.
- Installing a package never runs its code, and every package is checked against its hash.
- `test "..." { }` blocks, run by `colony test` under the memory checks.

### 4. Calling C and the Standard Library

First, calling C libraries with `extern fn`, as described in [DESIGN.md](DESIGN.md#calling-c): only simple values cross, C objects are freed automatically, and the promise says plainly that it covers BeRu code, not the C libraries called.

Then the standard library: packages imported by path, like Go's, written in BeRu on a small C core:

| Package | What it holds |
| :--- | :--- |
| `std/text` | split, trim, find, replace, runes, text to numbers and back |
| `std/os` | files, command-line arguments, environment, exit |
| `std/io` | readers, writers and buffered reading, in one package |
| `std/path` | joining and splitting paths |
| `std/time` | the time now, durations, sleep, timers |
| `std/log` | logging, including structured logs |
| `std/math`, `std/random` | maths and random numbers |
| `std/args` | command-line options |
| `std/json` | JSON, read straight into a struct with `parse_json<T>` |
| `std/net`, `std/http` | TCP, UDP and DNS; an HTTP client and server |
| `std/hash`, `std/crypto` | SHA-256 and other hashes, random keys |
| `std/tls` | HTTPS, through OpenSSL |
| `std/encoding` | base64, hex, CSV |
| `std/compress` | gzip, through zlib |
| `std/regex` | patterns |
| `std/process` | running other programs |

Sorting and similar helpers are list and map methods, not a package, and tests are part of the language. Left out on purpose: Go's `context` and `sync` (covered by `wait` and `lock`), `reflect` and `unsafe` (they would break the promise), and databases, templates and images, which belong in packages.

### 5. Real Programs

- Write small programs in BeRu, such as command-line tools and file processors, to find where the language is hard to use, and close the gaps they hit first.
- The HTTP/1.1 server on `std/http`: strict request parsing with size limits, and proof under load with the sanitizers.
- Run coverage-guided fuzzing (AFL++ / libFuzzer) on the lexer, parser, and checker.
- Run the suite on ARM Linux and macOS.

**`v0.1` is done when** all five stages are done, the suite and sanitizers pass, and the syntax holds still between releases, with every change that may break code in [CHANGELOG.md](CHANGELOG.md).

## After `v0.1`

Roughly in this order:

1. The rest of concurrency: `shared(T)` with `lock read` and `lock write`, waiting for tasks with `wait`, waiting on several pipes with `wait for { }`, and cancellation.
2. Crash recovery, "let it crash": a crash stops only its task, and every crash is logged.
3. The Colony package registry, syntax highlighting, and a language server.
4. The compiler written in BeRu. The runtime stays in C.

Someone outside the project audits BeRu before `1.0`.

### Idea: Routines

Not started. It is built only if the HTTP server shows that threads are the limit.

- **What:** many small tasks share a few OS threads, like goroutines in Go. A task that waits on a `pipe` or a `sock` gives its thread to another task.
- **Syntax:** none. `spawn`, `send`, `take`, and socket calls stay as they are; only the runtime changes. No `async`/`await`.
- **Stacks:** Go moves a stack to grow it. Generated C cannot do that safely, so each task needs a fixed stack with a guard page, and overflow must stop the program with a clear error.
- **Open questions:** the stack size, file calls that block a thread, tasks that never wait, and running under ASan and TSan.
- **Done when:** 10,000 waiting connections use a few threads, and the full suite is clean under ASan and TSan.

## Explicit Non-Goals (For Now)

- Writing the compiler in BeRu before the core language and the standard library exist.
- Garbage collection.
- Rust-style `<'a>` lifetime annotations.
- Algebraic effects or multiple dispatch.
- General refcounting (`share` / `Arc`) or implicit deep cloning (`copy`).
- Calling anything before `1.0` production-ready.
