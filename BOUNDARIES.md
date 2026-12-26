# Language Boundaries

This document records what `arsenal` currently guarantees, what it enforces at compile time vs runtime, what syntax is frozen, and what is intentionally out of scope.

## Frozen Syntax Decisions

- **Owned bindings:** `let` (immutable) and `var` (mutable).
- **References:** `read` (read-only) and `write` (exclusive mutable), written explicitly at both declaration and call site. No `&`, `*`, `&&`, `~`, or `<'a>` sigils.
- **Error handling:** `-> T!`, `fail("msg")`, and `let x = expr else err { ... }` where the handler must end with `return`. No exceptions, no `Ok`/`Err` wrappers, no trailing `?` operator.
- **Concurrency:** `spawn fn(...)` and bounded `pipe(T)` channels.
- **Multi-file layout:** all regular `*.ars` files in a directory compile as one unit.
- **Rejected proposals:**
  - `own` / `view` / `mut` / `share` / `copy` single-slot declaration vocabulary (`own` is redundant with `let`/`var`; `mut` conflates owned-mutable with borrowed-mutable; `share` and `copy` are unimplemented runtime models).
  - Rewriting surface syntax to Go's `func`/`type` just to drop `:`/`->`.

## Compile-Time Guarantees (`src/checker.c`, `src/parser.c`)

- Static typing for all bindings, fields, parameters, return values, and builtins.
- Move tracking on `struct`, `arena`, `[]T`, `map[K]V`, `file`, and `sock`; use-after-move is rejected.
- Call-site aliasing rules: rejects two `write` borrows or mixed `write` + `read` borrows of the same variable in one call.
- Immutability rules: rejects assigning to `let`, mutating through `read`, calling `list.push`, `map.set`/`del`, or `file.write` on `let` or `read`.
- Concurrency isolation: rejects passing `read`/`write` references directly or nested inside `struct`/`[]T`/`map` into `spawn` or `pipe`. Rejects passing `arena` or `file` into `spawn`.
- Error handling enforcement: rejects using a `T!` value in `let`/`var` (without `else`), expressions, `print`, `STMT_EXPR`, or returning it from a non-fallible function; rejects `fail(...)` outside `-> T!`.
- Structural safety: rejects by-value recursive struct cycles (reference cycles via `read`/`write` are allowed); rejects `break`/`continue` outside loops; caps parser nesting depth at `256`.

## Runtime Guarantees (`runtime/arsenal_rt.{h,c}`)

- **Generational references:** stored/returned `read`/`write` references use `ArsGenRef` with `uint64_t` odd/even generation parity. Dereferencing after scope exit or slot reuse panics cleanly (`use after free: stale reference`).
- **Automatic cleanup:** owned `[]T`, `map[K]V`, `file`, `sock`, `arena`, and `pipe` values are freed/closed on scope exit (including on `return`, `break`, and `continue`), and source handles are zeroed on move to prevent double-free.
- **Bounds checking:** `[]T` indexing checks `idx < 0 || (size_t)idx >= len` and panics on out-of-bounds.
- **Arithmetic safety:** `/` and `%` check divisor `0` and `INT64_MIN / -1`; `+`, `-`, `*` use `-fwrapv` (defined two's-complement wrapping).
- **Socket safety:** ports validated `1..65535`; accepted/connected sockets have 5s `SO_RCVTIMEO`/`SO_SNDTIMEO`; `sock.read` caps `max_bytes` to `1..65536`; `sock.write` loops on short writes and passes `MSG_NOSIGNAL`.
- **Map safety:** open-addressing maps use a per-map 64-bit random seed (`getrandom()` on Linux, `/dev/urandom` fallback) and overflow-guarded resizing.

## Not Currently Guaranteed / Out of Scope

- Non-local alias tracking across separate local variables (e.g., two stored `write` refs to the same variable).
- Automatic freeing of concatenated or file/socket-read strings prior to process exit (`g_strs_head`).
- Binary safety for strings containing embedded NUL bytes (`str` is NUL-terminated C string).
- TLS, DNS resolution, IPv6, HTTP/2, or async/epoll event loops.
- `void!` return types or `else err { break / continue }`.
- Non-Linux portability (primary test environment is Linux x86-64 with GCC).
- Production stability or ABI compatibility.
