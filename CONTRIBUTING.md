# Contributing to BeRu

Thanks for looking. BeRu is young, and one person designs it. That makes outside help worth a lot, and it also means a few things work differently from a mature project. Read this first.

## What Helps Most Right Now

1. **Breaking the promise.** If you can write a program that compiles and then uses freed or out-of-bounds memory, gives different answers with gcc and clang, or goes wrong without a clear error, that is the most useful thing you can send. Breaks are fixed before anything else, and every fix comes with a test. The known ones are listed in [BOUNDARIES.md](BOUNDARIES.md#known-breaks).
2. **Trying it.** Write a small program in BeRu and tell us where it was hard or confusing, or where an error message did not say what to do.
3. **Reading the design.** [DESIGN.md](DESIGN.md) has the whole language as decided so far, most of it not built yet. If something there looks unsafe, too complicated, or like two ways to do one thing, say so.
4. **Tests.** A test program for a case the suite does not cover yet.

Bigger changes to the compiler are welcome too, but open an issue first (see below).

## Reporting

Open an [issue on GitHub](https://github.com/revdfdev/BeRu/issues). For a bug, include:

- the smallest `.beru` program that shows it;
- what you expected and what happened;
- your C compiler and its version (`cc --version`) and your system.

Breaks of the promise can be reported in public: BeRu lists its known breaks openly, and nothing built with it should be facing the internet yet ([SECURITY.md](SECURITY.md)).

## Building and Testing

You need Linux, a C11 compiler and POSIX threads. Python 3 is needed for the fuzz, random and bench targets.

```sh
make            # builds ./beru
make test       # the whole suite
make sanitize   # the test programs under AddressSanitizer, UBSan and ThreadSanitizer
make fuzz       # broken programs, which must fail cleanly
make random     # random programs with known answers
```

Every change must pass `make test` and `make sanitize`.

## Adding a Test

Tests are small programs in [tests/](tests/), registered in [tests/run_tests.sh](tests/run_tests.sh):

- `ok_*.beru` must compile and print the expected output:
  ```sh
  expect_run tests/ok_map.beru $'2\ntrue\n42'
  ```
- `err_*.beru` must be refused, with an error containing the given words:
  ```sh
  expect_err tests/err_break_outside_loop.beru "outside a loop"
  ```

A bug fix starts with a test that fails before the fix and passes after it.

## Changing the Language

The design is decided up front, and not every good idea goes in. Before you write code for new syntax or a new feature, open an issue that says what problem it solves and how it would look. These are the rules a proposal is held to:

- **The promise comes first.** A feature that weakens memory safety does not go in.
- **Safe, then easy, then fast.** Where safe and easy clash, safe wins.
- **One way to do each thing.** A second way to write something that already exists is refused.
- **No garbage collector and no lifetime labels.**
- **Claims need tests.** Nothing goes in the docs that a test or a measurement does not show.

[DESIGN.md](DESIGN.md) lists what is still open. Those are the best places to help shape the language.

## Pull Requests

- One change per pull request, with its tests.
- Follow the code around you: the compiler is plain C11 in [src/](src/), the runtime in [runtime/](runtime/).
- Error messages are plain English and say what to write instead where they can.
- Commit messages are a short subject saying what changed, in plain words, like the existing history. Add a body only when the reason is not obvious.
- If a change can break existing programs, add a line to [CHANGELOG.md](CHANGELOG.md) under "Unreleased".
