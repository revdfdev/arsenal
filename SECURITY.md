# Security Model & Open Concerns

`arsenal` is an experimental `v0.1` language. This document records what has been audited and hardened, and what remains open. Do not deploy untrusted-facing services built with `v0.1` until the open concerns below are resolved.

## Hardening Currently In Place

### Compiler & Codegen
- **No shell invocation (`CWE-78`):** `src/main.c` invokes the C compiler and compiled binaries directly with `fork` + `execvp` (no `system()` / `popen()`).
- **No banned unsafe libc calls:** zero uses of `system`, `popen`, `strcpy`, `strcat`, `sprintf`, `gets`, or `scanf` in `src/` or `runtime/`.
- **Target code escaping (`CWE-94`):** `EXPR_STR` escapes `?` (`\?`), `\r`, and `\0` to prevent C11 trigraph injection (e.g., `??/`).
- **Parser recursion cap (`CWE-674`):** `ARS_MAX_PARSE_DEPTH = 256` prevents stack overflow on deeply nested input.
- **Directory compilation (`CWE-59`):** `load_dir_program` uses `lstat` and ignores dotfiles and symlinks.
- **Temp files (`CWE-377`):** `arsenal build` uses `mkstemp` (`0600`); `arsenal run` compiles into a private `0700` `mkdtemp` directory and removes it after exit.
- **Binary hardening flags:** both `Makefile` and `src/main.c`'s `build_binary` pass:
  `-std=c11 -O2 -fstack-protector-strong -D_FORTIFY_SOURCE=2 -fPIE -pie -Wl,-z,relro,-z,now -Wl,-z,noexecstack`
  (plus `-fwrapv` on generated code for defined signed wrapping).
  Verified on `./arsenal`: PIE, Full RELRO (`BIND_NOW`), and stack canary (`__stack_chk_fail`).

### Runtime & Type/Borrow Safety
- **Cross-thread borrow isolation (`CWE-362`):** recursive, cycle-safe `type_contains_borrow` blocks `read`/`write` references (directly or inside structs/`[]T`/`map`) from crossing `spawn` or `pipe`. `arena` and `file` are blocked from `spawn`.
- **Spawn/join synchronization (`CWE-362`):** `ars_spawn` holds `g_tasks_mu` across `pthread_create` and task list insertion so nested spawns cannot outlive `ars_runtime_join_all`.
- **Memory safety (`CWE-416`, `CWE-415`, `CWE-125`, `CWE-787`):**
  - Move zeroing (`ars_list_move`, `ars_arena_move`, `ars_file_move`, `ars_map_move`, `ars_sock_move`) prevents double-free when a plain variable is moved, reassigned, returned, or passed to `spawn`. It does not cover struct literals, struct fields, or map values (see open concern 1).
  - Generational references (`uint64_t` odd/even parity, non-`realloc` slab list) catch stale dereference and double-free of generational slots.
  - `[]T` bounds checks reject negative and `>= len` indices.
- **Hash-flooding resistance (`CWE-407`, `CWE-338`):** `ArsMap` seeds hashes per map with a 64-bit random seed from Linux `getrandom()` (falling back to `/dev/urandom`).
- **Arithmetic (`CWE-369`, `CWE-190`):** `ars_div` / `ars_mod` guard division/modulo by `0` and `INT64_MIN / -1`; allocators guard `SIZE_MAX` and multiplication overflow.
- **Sockets (`CWE-400`):** 5s `SO_RCVTIMEO`/`SO_SNDTIMEO`, `sock.read` capped at `1..65536` bytes, `sock.write` loops on short writes with `MSG_NOSIGNAL`.
- **Files:** `open_file` strictly allows only `"r"`, `"w"`, or `"a"`; `file.write` requires mutable `var`/`write`; write builtins check both `fwrite` count and `fclose`.

## Verification Status

- `make clean && make test` → **36/36 passed** (`-Wall -Wextra -Werror -Wpedantic` + hardening flags).
- **ASan + LSan + UBSan** (`-fsanitize=address,undefined`) → passed across positive tests, `err_gen_stale`, `ok_file_handle`, `ok_map`, `ok_tcp`, `ok_error_union`, `ok_sec_fixes`, 12 KB multi-`realloc` `read_file`, and malformed compiler inputs.
- **TSan** (`-fsanitize=thread`) → passed on concurrent `pipe`/`spawn` and `ok_tcp` with zero data races.

- **Not covered by the runs above:** separate ASan probes of structs that hold lists found use-after-free and double-free (open concern 1).

## Known Open Concerns

1. **High — `CWE-416` / `CWE-415` owned values inside structs:**
   Programs that compile can use freed memory or free it twice when a struct holds a list. Maps, files, sockets, and arenas use the same move code and should be treated as affected. Moving a variable into a struct literal does not empty the variable, and reading an owned field or map value copies the handle. Cases are listed in [BOUNDARIES.md](BOUNDARIES.md#where-v01-breaks-the-promise).
2. **Medium — `CWE-400` finished threads are not reclaimed until exit:**
   `ars_spawn` threads are only joined by `ars_runtime_join_all`. 3,000 short spawns held about 24 GB of address space (27 MB resident), so a server that spawns per connection will eventually fail.
3. **Medium — `CWE-400` unbounded string pool (`g_strs_head`):**
   Every `str + str`, `read_file`, `read_line`, `read_all`, and `sock.read` allocation stays alive until process exit. Safe for short-lived CLI tools; **will exhaust memory in a long-running HTTP server**. Requires scoped/owned string buffers or per-request arenas before daemon deployment.
4. **Low — `EINTR` handling in `ars_sock_read`:**
   `ars_sock_write` retries on `EINTR`, `ars_sock_read` does not yet.
5. **Low — `strerror(errno)` in spawned threads:**
   Used for error strings in file/socket helpers; `strerror_r` is preferred for strict POSIX thread safety.
6. **Low — `ars_random_seed` fallback:**
   If both `getrandom()` and `/dev/urandom` fail, falls back to address + counter mixing (non-cryptographic).
7. **Low — No fuzzing harness yet:**
   Only targeted malformed inputs have been tested under ASan/UBSan. Extended AFL++/libFuzzer runs against `lexer.c`, `parser.c`, and `checker.c` have not been performed.
8. **Low — `ars_file_exists` uses `fopen("rb")`:**
   Returns `false` on permission-denied files as well as missing files.
9. **Low — No TLS, rate limiting, or concurrency cap on `spawn`:**
   Must be handled before exposing any Arsenal HTTP server to untrusted networks.
10. **Low — Embedded NUL bytes:**
   `str` is NUL-terminated; binary payloads containing `\0` are truncated by string ops until a byte-buffer type is added.
