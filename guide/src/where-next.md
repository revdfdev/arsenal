# Where BeRu Is Going

This guide covers the language as it works today. Much more is designed, and will be added here as it is built. The first release, `v0.1`, is planned to hold:

- **The foundation:** references checked by the compiler instead of while running, and an audit.
- **The core language:** `T?` for values that may be missing, errors with kinds, `enum` and `when`, generics, three kinds of list and slices, `for x in list` loops, more number types.
- **Colony:** the package manager and build tool (`colony new`, `build`, `run`, `test`), with imports by path.
- **Calling C and a standard library:** text, files, time, logging, JSON, HTTP, hashes, TLS and more.
- **Real programs,** including an HTTP server written in BeRu.

Some syntax in this guide will change on the way, such as `map[str]int` becoming `map<str, int>`. Every change that can break a program is listed in the [changelog](https://github.com/revdfdev/BeRu/blob/main/CHANGELOG.md).

- [DESIGN.md](https://github.com/revdfdev/BeRu/blob/main/DESIGN.md): the whole language as decided, and why.
- [ROADMAP.md](https://github.com/revdfdev/BeRu/blob/main/ROADMAP.md): the order of work.
- [CONTRIBUTING.md](https://github.com/revdfdev/BeRu/blob/main/CONTRIBUTING.md): how to help. Trying to break the promise is the most useful thing you can do.
