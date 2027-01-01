# Security Model & Open Concerns

`beru` is an experimental language, working toward its first release, `v0.1`. This document records what has been audited and hardened, and what remains open. Do not deploy untrusted-facing services built with BeRu until the open concerns below are resolved.

## Hardening Currently In Place

### Compiler & Codegen
- **No shell invocation (`CWE-78`):** `src/main.c` invokes the C compiler and compiled binaries directly with `fork` + `execvp` (no `system()` / `popen()`).
- **No banned unsafe libc calls:** zero uses of `system`, `popen`, `strcpy`, `strcat`, `sprintf`, `gets`, or `scanf` in `src/` or `runtime/`.
- **Target code escaping (`CWE-94`):** the parser rejects text escapes that C does not accept, and the generator escapes `?` (`\?`), `\r`, and `\0` in text to prevent C11 trigraph injection (e.g., `??/`).
- **Parser limits (`CWE-674`):** nesting is limited to 256 levels, one expression to a height of 10,000, and one `if` to 3,000 `else if` branches, so long or deeply nested input gives an error instead of overflowing the stack.
- **Runtime location (`CWE-427`):** the runtime is taken only from the folder next to the compiler's own file, never from the current folder.
- **Directory compilation (`CWE-59`):** `load_dir_program` uses `lstat` and ignores dotfiles and symlinks.
- **Temp files (`CWE-377`):** `beru build` and `beru run` write the generated C into a private `0700` `mkdtemp` folder, as a `0600` file opened with `O_EXCL`, and `beru run` builds its program in another such folder. Both are in `TMPDIR` when it is set, otherwise `/tmp`, and are removed afterwards.
- **Binary hardening flags:** both `Makefile` and `src/main.c`'s `build_binary` pass:
  `-std=c11 -fstack-protector-strong -D_FORTIFY_SOURCE=2 -fPIE -pie -Wl,-z,relro,-z,now -Wl,-z,noexecstack`
  (plus `-O2` for the compiler and `-O3` for programs, and, on generated code, `-fwrapv` for defined signed wrapping and `-fstack-clash-protection` so a large stack frame cannot skip the guard page; mismatched pointer types in it are an error, never a warning).
  Verified on `./beru`: PIE, Full RELRO (`BIND_NOW`), and stack canary (`__stack_chk_fail`).

### Runtime & Type/Borrow Safety
- **Cross-thread borrow isolation (`CWE-362`):** recursive, cycle-safe `type_contains_borrow` blocks `read`/`write` references (directly or inside structs/`[]T`/`map`) from crossing `spawn` or `pipe`. `arena` and `file` are blocked from `spawn` and `pipe` the same way.
- **Shared reference pools (`CWE-362`):** `g_gen_mu` is held while a slot is taken or returned, and slot generations are atomic, so threads can save references at the same time (`ok_threads_save_refs`).
- **Task lifetime (`CWE-362`, `CWE-400`):** `beru_runtime_join_all` waits for every task, including nested spawns, before cleanup. Finished threads are reused, and at most 64 wait idle, so short tasks do not pile up threads (`ok_many_tasks`).
- **Memory safety (`CWE-416`, `CWE-415`, `CWE-125`, `CWE-787`):**
  - Move zeroing (`beru_list_move`, `beru_arena_move`, `beru_file_move`, `beru_map_move`, `beru_sock_move`) prevents double-free when a plain variable is moved, reassigned, returned, or passed to `spawn`. Moving into a struct literal also empties the source variable. Moving an owned value out of a struct field, list element, or map value is a compile error.
  - Generational references (`uint64_t` odd/even parity, non-`realloc` slab list) catch stale dereference and double-free of generational slots.
  - `[]T` bounds checks reject negative and `>= len` indices.
- **Hash-flooding resistance (`CWE-407`, `CWE-338`):** `BeruMap` seeds hashes per map with a 64-bit random seed from Linux `getrandom()` (falling back to `/dev/urandom`).
- **Arithmetic (`CWE-369`, `CWE-190`):** `beru_add`, `beru_sub`, `beru_mul`, `beru_div`, and `beru_mod` stop the program on division by `0` and on any result that does not fit; allocators guard `SIZE_MAX` and multiplication overflow.
- **Sockets (`CWE-400`):** 5s `SO_RCVTIMEO`/`SO_SNDTIMEO`, `sock.read` capped at `1..65536` bytes, `sock.write` loops on short writes with `MSG_NOSIGNAL`.
- **Files:** `open_file` strictly allows only `"r"`, `"w"`, or `"a"`; `file.write` requires mutable `var`/`write`; `write_file` and `append_file` check both `fwrite` count and `fclose`, and closing a handle whose text could not all be written stops the program, unless `write` already returned `false` for it.

## Verification Status

- `make test` runs the test programs (`-Wall -Wextra -Werror -Wpedantic` + hardening flags).
- `make sanitize` runs the compiler on every test program, and every working program it builds, under **ASan + LSan + UBSan**. Programs that start tasks also run under **TSan**. `ok_nested_loops` is left out and long loops are shortened, because they are slow there.
- `make fuzz` feeds scrambled test programs and random bytes to an ASan + UBSan build of the compiler. It fails if the compiler crashes or hangs, or accepts a program that is not valid C.

All three passed in a fresh copy on 2026-12-31.

## Known Open Concerns

1. **Low — `beru_random_seed` fallback:**
   If both `getrandom()` and `/dev/urandom` fail, falls back to address + counter mixing (non-cryptographic).
2. **Low — Fuzzing is not coverage-guided:**
   `make fuzz` changes programs at random. AFL++/libFuzzer runs, which search for unvisited code, have not been performed.
3. **Low — No TLS, rate limiting, or concurrency cap on `spawn`:**
   Must be handled before exposing any BeRu HTTP server to untrusted networks.
4. **Low — Embedded NUL bytes:**
   `str` is NUL-terminated, so it cannot hold binary data. Text with `\0` is a compile error, and reading a file or socket that contains one gives an error. A byte-buffer type is not planned yet.
