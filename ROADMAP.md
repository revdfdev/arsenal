# Roadmap

Status: early `v0.1` prototype. Not a release plan or commitment.

## Implemented

These tests cover each feature on its own. What is known to fail is listed in [BOUNDARIES.md](BOUNDARIES.md#known-breaks).

| Milestone | Scope | Verification |
| :--- | :--- | :--- |
| Plain reference keywords | `read` / `write` (replacing `view` / `mut`) | `make test` |
| Generational slot pool | `ArsGenPool`, `ArsGenRef`, odd/even `uint64_t` generation parity, `static inline ars_gen_deref` | `tests/test_gen_pool.c` (basic, stale deref, stale-after-reuse, double-free) |
| Escape analysis for `read`/`write` | Non-escaping params → raw pointers (`0.00 s` vs C `0.00 s` in 50M-iter bench); escaping refs → `ArsGenRef` (`0.02 s` vs C `0.00 s`) | `ok_borrow`, `ok_gen_ref`, `err_gen_stale`, ASan/LSan/UBSan |
| Bounds-checked `[]T` lists | `[]T()`, `.push`, `.len`, `xs[i]` read/write, move-zeroing for plain variables on transfer/reassign/`spawn` | `ok_list`, `ok_move_list`, `ok_gen_list_ref`, `err_list_oob`, ASan/LSan/UBSan |
| Basic `str` ops | `s.len()`, `==`/`!=` content equality, `+` concat | `ok_str`, `ok_sec_fixes`, ASan/LSan/UBSan |
| File I/O builtins | `read_file`, `write_file`, `append_file`, `file_exists`, `remove_file` | `ok_file_io`, `err_file_read_missing`, ASan/LSan/UBSan |
| Error unions `T!` | `-> T!`, `fail(msg)`, mandatory `else err { ... }` ending in `return`, expression-level rejection of unhandled `T!` | `ok_error_union`, `err_unhandled_error`, `err_fail_outside_fallible`, `err_fallible_in_expr` |
| Fallible `file` handles | `open_file(path, mode) -> file!`, `.read_line`, `.read_all`, `.write`, `.close` (auto-close on exit) | `ok_file_handle`, `err_file_write_immut`, ASan/LSan/UBSan |
| `map[K]V` hash tables | Open addressing, per-map seeded hashes (`getrandom` / `/dev/urandom`), tombstone reuse, `.get -> V!` | `ok_map`, ASan/LSan/UBSan |
| Directory compilation | `arsenal check/emit/build/run <dir>` compiles regular `*.ars` files sorted alphabetically (`lstat`, ignores symlinks) | `tests/pkg_basic` |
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

## 1. Now: Keep the Promise

> If an Arsenal program compiles, Arsenal is meant to make sure it never uses freed or out-of-bounds memory, and that mistakes are caught by the compiler or stop the program with a clear error. A program that breaks this is a bug in Arsenal, fixed before anything else.

- Fix the known cases in [BOUNDARIES.md](BOUNDARIES.md).
- Teach the random program tester pipes, tasks and saved references: most of the bugs the audit found were there, and the tester cannot write them yet.
- Give every error message a test, and run clang and the memory checker on every change, not only gcc.
- Run a fresh audit after the fixes, since the last one found bugs after every test had passed.

**Done when:** every case under "Known Breaks" in [BOUNDARIES.md](BOUNDARIES.md), except the limits listed there, is a passing test, and `make sanitize` passes.

## 2. Next: Keep It in Long-Running Programs

- **First:** move checks from run time to compile time where the compiler can prove them. Saved references and `defer` that outlive a move are done. The run-time check stays for the rest.
- Run coverage-guided fuzzing (AFL++ / libFuzzer) on `lexer.c`, `parser.c`, and `checker.c`; `make fuzz` only changes programs at random.

## 3. Then: Prove It with an HTTP/1.1 Server

- Add the string helpers it needs: `starts_with`, `find`, `slice` (bounds-clamped).
- Build `examples/http_server/` (multi-file `.ars` directory project) with strict request validation, size caps, security headers, and end-to-end `curl` verification.
- Run it under sustained load with sanitizers and show that memory and thread use stay flat.

## 4. Idea: Routines

Not started. It is built only if the HTTP server shows that threads are the limit.

- **What:** many small tasks share a few OS threads, like goroutines in Go. A task that waits on a `pipe` or a `sock` gives its thread to another task.
- **Syntax:** none. `spawn`, `send`, `take`, and socket calls stay as they are; only the runtime changes. No `async`/`await`.
- **Stacks:** Go moves a stack to grow it. Generated C cannot do that safely, so each task needs a fixed stack with a guard page, and overflow must stop the program with a clear error.
- **Open questions:** the stack size, file calls that block a thread, tasks that never wait, and running under ASan and TSan.
- **Done when:** 10,000 waiting connections use a few threads, and the full suite is clean under ASan and TSan.

## Not Until the First Three Are Done

- Cross-folder package imports and visibility rules.
- Remaining OS file/network operations (seek, stat, directory listing, IPv6/DNS).
- `void!` error unions and `else err { break / continue }` inside loops.
- Byte-buffer type for binary I/O.
- Standard library written in `.ars`.
- Generics (only if real `.ars` programs show concrete duplication).

A feature that weakens the promise does not go in, at any stage.

## Explicit Non-Goals (For Now)

- Self-hosting the compiler before `0.5`.
- Garbage collection.
- Rust-style `<'a>` lifetime annotations.
- Algebraic effects or multiple dispatch.
- General refcounting (`share` / `Arc`) or implicit deep cloning (`copy`).
- Calling `v0.1` production-ready.
