# Coding Style

How code in this repository is written: the compiler and runtime in C, and programs in BeRu. When this file and the code around you disagree, follow the code around you and mention it in your pull request.

## Names

- Use full words: `condition`, `variable`, `element`, `line`, not `c`, `var`, `elem`, `ln`.
- Full words apply in loops too: `for line in lines`, not `for l in lines`.
- A list is plural and one item is singular: `lines` and `line`, `fields` and `field`.
- Keep the short names everyone expects: `i` for a plain counter, `err` for an error.
- Older code has short names such as `c` for the checker and `t` for a type. Do not rename existing code just to match this. Use full words in new code.

## Comments

- A comment says what the code cannot say: a reason, which field is set when, an example, a limit.
- No comment that repeats the function name or the next line.
- No banner comments (`/* --- Section --- */`) and no numbered steps inside a function (`/* 1. Check ... */`).
- Plain words. Write "and", not `&`.
- In C, comments use `/* */`, like the rest of the code.

## Prints

- Debug prints are fine while you work something out. Remove them before you commit.
- Output a program is meant to show is not debugging, so leave it.

## Formatting

- Four spaces, no tabs. Braces open on the same line.
- Do not hand-align code, and do not reformat lines you did not otherwise change.
- There is no formatter yet, so match the file you are in. When one exists, it decides.

## C: The Compiler and Runtime

- Plain ISO C11. The build uses `-std=c11 -Wall -Wextra -Werror -Wpedantic`, so a warning is a build failure.
- Functions and variables are `snake_case`, and types are `PascalCase`: `find_struct`, `VarEntry`.
- Runtime names start with `beru_` for functions and `Beru` for types (`beru_arena_new`, `BeruArena`), because they end up in the generated C next to the user's code.
- Helpers used in one file are `static`.
- Allocate with the helpers that stop on out of memory (`xcalloc`, `xrealloc`), never a bare `malloc` whose result is not checked.
- Every buffer has a known size. Use `snprintf` and similar, never `sprintf`, `strcpy` or `gets`.
- The compiler stops at the first error. Report it with the file's error helper (`fail_at` in the checker) and return.
- Generated C must stay readable. Someone debugging a BeRu program will read it.

## Error Messages

Error messages are part of the language, so they get the same care as code.

- Plain English: say what is wrong, not the compiler's internal name for it.
- Say what to write instead where you can: calling `print` tells you to use `say`.
- Give the line and column, and name the variable or function involved.
- Every message has a test (`expect_err`) that checks its words.

## BeRu Programs

This covers tests, examples and, later, the standard library.

- Names are full words in `snake_case` for functions and variables, and `PascalCase` for structs and enums.
- Output goes through `say`.
- Handle every error where it means something. `else err { return fail(err) }` passes it on. Do not swallow it.
- Keep a test program small: one idea per file, named for what it checks (`ok_move_paths.beru`, `err_move_in_loop.beru`).
