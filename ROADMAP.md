# Roadmap

Status: early `v0.1` prototype. Not a release plan or commitment.

## Implemented & Verified (`36/36` tests passing)

| Milestone | Scope | Verification |
| :--- | :--- | :--- |
| Plain reference keywords | `read` / `write` (replacing `view` / `mut`) | `make test` |
| Generational slot pool | `ArsGenPool`, `ArsGenRef`, odd/even `uint64_t` generation parity, `static inline ars_gen_deref` | `tests/test_gen_pool.c` (basic, stale deref, stale-after-reuse, double-free) |
| Escape analysis for `read`/`write` | Non-escaping params → raw pointers (`0.00 s` vs C `0.00 s` in 50M-iter bench); escaping refs → `ArsGenRef` (`0.02 s` vs C `0.00 s`) | `ok_borrow`, `ok_gen_ref`, `err_gen_stale`, ASan/LSan/UBSan |
| Bounds-checked `[]T` lists | `[]T()`, `.push`, `.len`, `xs[i]` read/write, move-zeroing on transfer/reassign/`spawn` | `ok_list`, `ok_move_list`, `ok_gen_list_ref`, `err_list_oob`, ASan/LSan/UBSan |
| Basic `str` ops | `s.len()`, `==`/`!=` content equality, `+` concat | `ok_str`, `ok_sec_fixes`, ASan/LSan/UBSan |
| File I/O builtins | `read_file`, `write_file`, `append_file`, `file_exists`, `remove_file` | `ok_file_io`, `err_file_read_missing`, ASan/LSan/UBSan |
| Error unions `T!` | `-> T!`, `fail(msg)`, mandatory `else err { ... }` ending in `return`, expression-level rejection of unhandled `T!` | `ok_error_union`, `err_unhandled_error`, `err_fail_outside_fallible`, `err_fallible_in_expr` |
| Fallible `file` handles | `open_file(path, mode) -> file!`, `.read_line`, `.read_all`, `.write`, `.close` (auto-close on exit) | `ok_file_handle`, `err_file_write_immut`, ASan/LSan/UBSan |
| `map[K]V` hash tables | Open addressing, per-map seeded hashes (`getrandom` / `/dev/urandom`), tombstone reuse, `.get -> V!` | `ok_map`, ASan/LSan/UBSan |
| Directory compilation | `arsenal check/emit/build/run <dir>` compiles regular `*.ars` files sorted alphabetically (`lstat`, ignores symlinks) | `tests/pkg_basic` |
| Loop control | `for { ... }`, `for cond { ... }`, `break`, `continue` with loop-depth cleanup | `ok_loops`, `err_break_outside_loop` |
| Secure TCP sockets (`sock`) | `tcp_listen`, `tcp_connect`, `.accept` (5s timeouts), `.read(1..65536)`, `.write` (`MSG_NOSIGNAL`), `.close` | `ok_tcp`, ASan/LSan/UBSan, TSan |

## Next Steps (Immediate Target: Minimal HTTP/1.1 Server)

1. Retry `EINTR` in `ars_sock_read` (matching `ars_sock_write`).
2. Add minimal string helpers needed for HTTP parsing: `starts_with`, `find`, `slice` (bounds-clamped).
3. Build `examples/http_server/` (multi-file `.ars` directory project) with strict request validation, size caps, security headers, and end-to-end `curl` verification.
4. Add scoped/owned string buffer (`buf` or per-request arena) to address `CWE-400` retention from `g_strs_head` in long-running daemons.

## Later

- Cross-folder package imports and visibility rules (once multiple folders like `http/`, `router/`, `std/` exist).
- Remaining OS file/network operations (seek, stat, directory listing, IPv6/DNS).
- `void!` error unions and `else err { break / continue }` inside loops.
- Byte-buffer type for binary I/O (HTTP bodies, files containing NUL bytes).
- Standard library written in `.ars`.
- Fuzzing harness (AFL++ / libFuzzer) for `lexer.c`, `parser.c`, and `checker.c`.
- Generics (only if real `.ars` programs show concrete duplication).

## Explicit Non-Goals (For Now)

- Self-hosting the compiler.
- Garbage collection.
- Rust-style `<'a>` lifetime annotations.
- Algebraic effects or multiple dispatch.
- General refcounting (`share` / `Arc`) or implicit deep cloning (`copy`).
- Calling `v0.1` production-ready.
