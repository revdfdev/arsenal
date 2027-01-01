# Introduction

BeRu is a statically typed systems language. It compiles to plain C11, which gcc or clang turn into a native program. It aims for Go's simplicity and Rust's memory safety, with no garbage collector and no lifetime labels.

This guide teaches the language as it works **today**, one small chapter at a time. Every example in it is compiled and run by BeRu's test suite, so what you read here is what the compiler does.

## The Promise

> If a BeRu program compiles, BeRu is meant to make sure it never uses freed or out-of-bounds memory, and that mistakes are caught by the compiler or stop the program with a clear error.

A program that breaks this is a bug in BeRu, fixed before anything else. The known ones are listed in [BOUNDARIES.md](https://github.com/revdfdev/BeRu/blob/main/BOUNDARIES.md#known-breaks).

## Where BeRu Stands

BeRu is a prototype, working toward its first release, `v0.1`. It is not ready for production. Much of the language is designed but not built yet; the last chapter, [Where BeRu Is Going](where-next.md), shows what is coming.

If something in this guide is unclear or wrong, [open an issue](https://github.com/revdfdev/BeRu/issues).
