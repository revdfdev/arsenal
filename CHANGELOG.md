# Changelog

## Unreleased

- The smallest `int` `% -1` now stops with `cannot take the remainder of the smallest int by -1` instead of the untrue `number too big: the result does not fit in an int`.
- `beru build` and `beru run` put their temporary files in `TMPDIR` when it is set, instead of always in `/tmp`. A `TMPDIR` folder that does not exist, or a path too long, is reported.
- Closing a file no longer stops a program for a failed write that `write` already reported, and every later `write` on that file returns `false`. Before, a program that handled the failure was still stopped at `close()`.
- Values inside text: `"age ${age}"`. Any expression can go inside `${ }` if it gives an `int`, `bool` or `str`. `\$` is a plain `$`. Text that already held `${` now reads a value there; write `\${` to keep it as text.
- The language is renamed BeRu. The command is `beru`, files end in `.beru`, and runtime errors start with `beru runtime error:`. Rename `.ars` files to `.beru`.

## 0.2 (2026-12-31)

The first numbered release. Everything before it was the `v0.1` prototype.

This was an internal milestone, never published as a release: its tag was withdrawn on 2027-01-01, and numbering starts again with the first public release, `v0.1`.

The promise: if an Arsenal program compiles, it never uses freed or out-of-bounds memory, and mistakes are caught by the compiler or stop the program with a clear error. We know of no way to break it today, except the limit listed below. That rests on our own tests and audit only; nobody else has checked it yet.

### Changes that can break your code

- `print` is now `say`. Calling `print` gives "undefined function 'print'; use 'say'".
- A statement ends at a new line or `;`. `let sum = a b` is an error, and so is a `/*` comment that never closes.
- A statement that is only a value, such as `count == 2`, is an error.
- The `true` or `false` from `write_file`, `append_file`, `remove_file`, and `write` on a file or socket must be used.
- A value that may be an error must be handled with `else` wherever it is used.
- `take` on a closed, empty pipe returns an error that must be handled.
- Moving an owned value out of a struct field, list element, or map value is an error, and so is `get` on a map whose values own something.
- A function cannot be named like a built-in one, such as `say`.
- A pipe cannot carry a value that can hold the same kind of pipe, nor a `file` or `arena`.
- `==` and `!=` compare values, never addresses. Comparing lists, maps, files, sockets, or structs is an error.
- `arsenal build` refuses an `-o` that names one of its source files, and every command refuses arguments it does not take.

### What now stops the program with an error instead of going wrong

- A number that does not fit in an `int`, and dividing by zero.
- Sending into a closed pipe.
- Every task waiting on a pipe at once.
- Text written to a file that could not all be written.
- Running out of stack, or of memory when starting a task.
- A negative list or pipe size.
- A `main` that fails prints `error: <message>` and exits with 1.

### Fixed

- Fourteen ways a program could compile and then use freed memory, found by an audit on 2026-12-30. Each has a test.
- Arguments, operands, and assignments run left to right with both gcc and clang.
- Strings, structs, and the values inside lists, maps, and pipes are freed once, when their last user is done.
- Finished threads are reused, so many short tasks no longer use more and more memory.

### Known limit

- A task waiting forever on a pipe while another task keeps running is not reported.

### Checked

- `make test`, `make sanitize` and `make fuzz` pass in a fresh copy (2026-12-31).
- `make random` reported one wrong answer. The fault is in the test's own simulator, not in Arsenal, and it is not fixed yet.
