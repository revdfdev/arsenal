# Roadmap

Status: `v0.2` prototype. This is the plan, not a promise of dates.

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

| Release | Theme | Status |
| :--- | :--- | :--- |
| 0.2 | The promise, kept | Released 2026-12-31 |
| 0.3 | The foundation: references checked at compile time | In progress |
| 0.4 | Small programs | Next |
| 0.5 | Out of the prototype stage | Planned |
| 0.6 | Features: `T?`, multiple returns, generics and functional features | Planned |
| After 0.6 | Standard library, the compiler in BeRu, the HTTP server | Planned |
| 0.9 | The compiler answers the agent | Before 1.0 |

The foundation comes before features. A feature that weakens the promise does not go in, at any stage.

## 0.2: The Promise, Kept (released 2026-12-31)

We know of no way to break the promise, except the limit in [BOUNDARIES.md](BOUNDARIES.md#known-breaks). What changed is in [CHANGELOG.md](CHANGELOG.md).

## 0.3: The Foundation (in progress)

**Done:**
- Renamed from Arsenal to BeRu.
- Values inside text: `"age ${age}"`, with any expression inside `${ }`.
- Closing a file no longer stops a program for a failed write that `write` already reported.

**Left, in this order:**
1. A saved or returned reference that may outlive its value is a compile error, not a run-time stop. The checker rejects what it cannot prove, even if that rejects some safe programs. No lifetime labels. The run-time check stays as a backup until an audit passes.
2. A variable or input that is never used, and code after `return`, `break` or `continue`, are compile errors.
3. `void!`: a function that returns nothing but can fail. The call must handle it with `else err { }`.
4. `else err { }` may end in `break` or `continue`, not only `return`.
5. Tests that try to share memory between tasks, then an audit, before the promise says "no data races".
6. Decide what a value returned from `main` means. Today it is ignored, so `-> int` always exits with 0.
7. Fix the random tester's simulator, which expected an answer the program cannot give, and teach the tester pipes, tasks and saved references.
8. The rest of the 0.2 review: `INT64_MIN % -1`, a time limit on the interrupted-network test, and `TMPDIR` for generated C.
9. Run clang and the memory checker on every change, not only gcc.
10. A fresh audit, since the last one found bugs after every test had passed.

**Done when:** every item has its tests, the full suite and the sanitizers pass, and the audit finds no new way to break the promise.

## 0.4: Small Programs

- Write small programs in BeRu, such as command-line tools and file processors, to find where the language is hard to use.
- Close the gaps they hit first: kinds of error, reading a struct that owns something back from a map, a byte type, imports across folders.
- Run coverage-guided fuzzing (AFL++ / libFuzzer) on the lexer, parser, and checker.
- Run the suite on ARM Linux and macOS.

## 0.5: Out of the Prototype Stage

**Done when:**
- No memory-safety check is left to run time, and the known breaks list only stated limits.
- Someone outside the project has audited it.
- The syntax holds still between releases, and every release has a changelog entry with what may break.

## 0.6: Features

Each with a design document first. Which Kotlin features come and which stay out is being decided.

1. `T?` for a value that may be `none`, as in Kotlin but with no `!!`: `user?.name`, `port ?: 8080`, `?: return`, `?.let { it }`, and smart casts after `if x != none`. A struct can hold its own kind as `next: Node?`. `map.get` and `pipe.take` give `T?` instead of an error, which breaks code that uses `else err` on them.
2. Multiple return values: `-> (int, str)` and `let count, name = f()`.
3. Generics and functional features: function values, lambdas, list methods such as `map` and `filter`, extension functions.
4. `when` as the switch: each value followed by a block in braces, like `if`, and `else { }` last. Several values share a branch with commas (`301, 302 { }`). Over an `int` or a `str`, `else { }` is required. No falling through to the next.

## After 0.6

In this order:

1. A standard library written in BeRu: text helpers (`starts_with`, `find`, `slice`), and the remaining file and network calls (seek, stat, directory listing, IPv6/DNS).
2. Write the compiler in BeRu. The runtime stays in C. It needs the features of 0.6 and the standard library first.
3. Bigger programs, including the HTTP/1.1 server: strict request parsing with size limits, and proof under load with the sanitizers.

### Idea: Routines

Not started. It is built only if the HTTP server shows that threads are the limit.

- **What:** many small tasks share a few OS threads, like goroutines in Go. A task that waits on a `pipe` or a `sock` gives its thread to another task.
- **Syntax:** none. `spawn`, `send`, `take`, and socket calls stay as they are; only the runtime changes. No `async`/`await`.
- **Stacks:** Go moves a stack to grow it. Generated C cannot do that safely, so each task needs a fixed stack with a guard page, and overflow must stop the program with a clear error.
- **Open questions:** the stack size, file calls that block a thread, tasks that never wait, and running under ASan and TSan.
- **Done when:** 10,000 waiting connections use a few threads, and the full suite is clean under ASan and TSan.

## 0.9: The Compiler Answers the Agent (before 1.0)

This comes with the compiler written in BeRu, not before.

An AI agent writing BeRu reads one `skill.md` file, then learns the rest from `beru check`. The compiler's errors are the docs, so each one has to say what to write instead.

- Write `skill.md`: the rules, the syntax, and the check, fix, run loop. A developer keeps it in the program's repo.
- Give every checker error a "do this instead" part, the way calling `print` already says to use `say`. Today roughly 7 of about 99 do. Each message already has a test.
- Measure it: give an agent only `skill.md` and the compiler, and count how many small programs it gets right on the first try. Publish the number, not the word "AI-native".
- No new commands and no new syntax.

## Explicit Non-Goals (For Now)

- Self-hosting the compiler before the features of `0.6` and the standard library.
- Garbage collection.
- Rust-style `<'a>` lifetime annotations.
- Algebraic effects or multiple dispatch.
- General refcounting (`share` / `Arc`) or implicit deep cloning (`copy`).
- Calling anything before `0.5` production-ready.
