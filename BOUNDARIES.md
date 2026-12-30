# Language Boundaries

This document records what `arsenal` currently guarantees, where it falls short, what it enforces at compile time vs runtime, what syntax is frozen, and what is intentionally out of scope.

## The Promise

> If an Arsenal program compiles, it never uses freed or out-of-bounds memory. Mistakes are caught by the compiler or stop the program with a clear error. No garbage collector, no lifetime annotations.

This is the only promise Arsenal makes. A feature that weakens it does not go in.

## Where `v0.1` Breaks the Promise

These programs compile today and break the promise. Each one is being fixed; when a fix lands, its line goes.

**Uses freed memory**

- **A pipe passed to a function** while the function can reach its owner, such as `use(box.p, write box)`: the function can free the pipe and then use it.
- **A field of a returned struct**, such as `make().pos.x`: the struct is freed twice.
- **A method on an element picked by a call**, such as `files[pick(write t)].write(t.text)`: the text can be freed before it is written, and garbage goes into the file.
- **`push` of a pipe from an element picked by a call**, such as `b.push(a[first()])`.
- **A text or pipe argument to a method called through a reference**, where the call can change the owner.
- **Giving a new value to a `write` input** in some forms: the next use reads another variable or memory already freed.

**Mistakes that pass without an error**

- **Order of evaluation:** `rows[f()][n.i]`, `row[f()] = n.i` and methods on `list[f()]` give different answers with gcc and clang.
- **Reading a variable after it was given away** in some forms, such as `wrap(xs)[0] = show(xs.len())`.
- **Typos that run:** `let sum = a b` gives `a`, `12 500` gives `12`, and an unclosed `/*` hides the rest of the file.
- **`main -> int!` that fails** exits with 0 and no message.
- **A failed write can be ignored** with `!write_file(..)` or `write_file(..) && true`.
- **Some tasks waiting forever:** if a task waits on a pipe that nobody will use again while another task keeps running, nothing reports it.

**Outside the language**

- Every build reads a file named `arsenal_rt.h` in the system's temporary folder if one is there, so another user of the computer can put code into your program.
- `arsenal build a.ars -o a.ars` replaces the source with the program.
- Some programs that pass with gcc fail to build with clang (more than 255 nested `+` or `else if`).

## Frozen Syntax Decisions

- **Owned bindings:** `let` (immutable) and `var` (mutable).
- **References:** `read` (read-only) and `write` (mutable), written explicitly at both declaration and call site. No `&`, `*`, `&&`, `~`, or `<'a>` sigils.
- **Error handling:** `-> T!`, `fail("msg")`, and `let x = expr else err { ... }` where the handler must end with `return`. No exceptions, no `Ok`/`Err` wrappers, no trailing `?` operator.
- **Concurrency:** `spawn fn(...)` and bounded `pipe(T)` channels.
- **Multi-file layout:** all regular `*.ars` files in a directory compile as one unit.
- **Rejected proposals:**
  - `own` / `view` / `mut` / `share` / `copy` single-slot declaration vocabulary (`own` is redundant with `let`/`var`; `mut` conflates owned-mutable with borrowed-mutable; `share` and `copy` are unimplemented runtime models).
  - Rewriting surface syntax to Go's `func`/`type` just to drop `:`/`->`.

## Compile-Time Guarantees (`src/checker.c`, `src/parser.c`)

- Static typing for all bindings, fields, parameters, return values, and builtins.
- Move tracking on `struct`, `arena`, `[]T`, `map[K]V`, `file`, and `sock`; using a moved variable directly is rejected on every path: straight-line code, `if`/`else` branches, and later rounds of a loop. The same goes for a `defer` that runs after the move and for a saved reference used after it; a reference that is not used again, or a variable that is refilled first, is fine. Moving an owned value out of a struct field, list element, or map value is rejected: use it in place (`b.xs[0]`) or borrow the whole struct (`read b`). Pipes are shared, so they can be taken out. A struct that owns something can be stored in a map but not read back with `get` yet. A non-void function must return on every path.
- Saved references are tracked through variables, structs, and calls. The checker is careful where it cannot know: a reference returned by a function may refer to anything lent to that function, and assigning a reference field keeps what the field referred to before (build a new struct to replace it). So a few safe programs are rejected.
- Call-site aliasing rules: rejects two `write` borrows or mixed `write` + `read` borrows of the same variable in one call.
- `read box.field` borrows `box` and reads the field through it, so the result is a copy of the field, not a reference to it. A reference always refers to a whole variable.
- Equality: `==` and `!=` compare values, never addresses. `read` and `write` references to `int`, `bool`, and `str` compare what they refer to, in any mix and against plain values. Two pipes are equal when they are the same pipe. Comparing structs, arenas, lists, maps, files, or sockets is rejected, and so is comparing different types. No operator tells whether two references refer to the same variable.
- Immutability rules: rejects assigning to `let`, mutating through `read`, calling `list.push`, `map.set`/`del`, or `file.write` on `let` or `read`. The same goes for a value reached through a struct field, a list element, or a function result. The nearest reference decides: a `write` reference stored in a struct can be used even when the struct is `let` or lent with `read`.
- Results that must be used: rejects calling `write_file`, `append_file`, `remove_file`, or `write` on a file or socket without using the `true` or `false` it returns, also in `defer`.
- Concurrency isolation: rejects passing `read`/`write` references directly or nested inside `struct`/`[]T`/`map` into `spawn` or `pipe`. Rejects passing `arena` or `file` into `spawn` or `pipe`, also inside a list, map or struct: they stay in the task that made them.
- Error handling enforcement: a `T!` value can only be handled with `let`/`var` and `else`, or returned from a function that can fail itself; any other use is rejected; rejects `fail(...)` outside `-> T!`.
- Programs: `build` and `run` need a `main` function without inputs. `check` and `emit` accept code without one, so a file or folder can hold only helpers.
- Structural safety: rejects by-value recursive struct cycles (reference cycles via `read`/`write` are allowed); rejects `break`/`continue` outside loops; caps parser nesting depth at `256`, one expression at `10000` operations in a row, and `else if` at `3000` branches.

## Runtime Guarantees (`runtime/arsenal_rt.{h,c}`)

- Calls nested too deeply stop the program with `out of stack: too many calls inside each other`, in the main program and in tasks (Linux). The guard page below the stack catches it, so calls cost nothing extra.
- **Generational references:** stored/returned `read`/`write` references use `ArsGenRef` with `uint64_t` odd/even generation parity. Dereferencing after scope exit or slot reuse panics cleanly (`use after free: stale reference`).
- **Evaluation order:** call arguments, struct fields, and operands are evaluated left to right. In an assignment the value is evaluated before the target, and method arguments before the receiver.
- **Automatic cleanup:** `[]T`, `map[K]V`, `file`, `sock`, `arena`, and `pipe` values held in a local variable, directly or inside a struct, are freed/closed on scope exit (including on `return`, `break`, and `continue`), and a source variable is zeroed on move. Assigning a new value frees the old one. Lists, maps, and pipes free the structs they hold, and an unused return value is freed. A variable may reuse the name of one in an outer block; each is cleaned up on its own, and a `defer` keeps using the variable it was written for.
- **Closed pipes:** `send` on a closed pipe stops the program with `cannot send: the pipe is closed`, also when the pipe closes while `send` is waiting for room. `take` returns `T!`: what was sent before the close still arrives, then the error `pipe is closed`.
- **Stuck programs:** when every task waits on a pipe, nothing can wake them, and the program stops with `stuck: every task is waiting on a pipe, and none can go on`.
- **Bounds checking:** `[]T` indexing checks `idx < 0 || (size_t)idx >= len` and panics on out-of-bounds.
- **Arithmetic safety:** `/` and `%` check for a divisor of `0`, and every operator, unary `-` included, stops the program with `number too big` when the result does not fit in an `int`.
- **File writes:** written text is buffered, so `file.write` can return `true` before the text reaches the disk. If any of it could not be written, closing the file, by `close()` or at scope exit, stops the program with `could not write everything to a file`.
- **Socket safety:** ports validated `1..65535`; accepted/connected sockets have 5s `SO_RCVTIMEO`/`SO_SNDTIMEO`; `sock.read` caps `max_bytes` to `1..65536`; `sock.write` loops on short writes and passes `MSG_NOSIGNAL`.
- **String memory:** each string made while running counts its users and is freed with the last one. Strings a statement makes and does not store are freed when that statement ends.
- **Map safety:** open-addressing maps use a per-map 64-bit random seed (`getrandom()` on Linux, `/dev/urandom` fallback) and overflow-guarded resizing.

## Not Currently Guaranteed / Out of Scope

- Lightweight tasks: every running or waiting task holds an OS thread. Up to 64 finished threads are kept for reuse.
- Non-local alias tracking across separate local variables (e.g., two stored `write` refs to the same variable are accepted; both see every change).
- Binary data: `str` cannot hold a zero byte. One in the source is a compile error, and reading one from a file or socket is an error.
- TLS, DNS resolution, IPv6, HTTP/2, or async/epoll event loops.
- `void!` return types or `else err { break / continue }`.
- Non-Linux portability (primary test environment is Linux x86-64 with GCC).
- Production stability or ABI compatibility.
