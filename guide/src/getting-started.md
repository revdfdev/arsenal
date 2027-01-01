# Getting Started

## Building BeRu

You need Linux, a C11 compiler (gcc or clang) and POSIX threads.

```sh
git clone https://github.com/revdfdev/BeRu.git
cd BeRu
make
```

This builds the compiler, `./beru`. Keep it next to the `runtime/` folder: programs are linked with the runtime in it.

## Your First Program

Save this as `hello.beru`:

```beru
fn main() {
    say("hello, world")
}
```

```text
hello, world
```

Run it:

```sh
./beru run hello.beru
```

`say` prints a value on its own line. Every program starts at `main`.

## The Commands

```sh
./beru run hello.beru           # compile and run
./beru build hello.beru -o hello # compile to a program called hello
./beru check hello.beru         # only check it, fast
./beru emit hello.beru          # print the C it turns into
```

Give a folder instead of a file and every `.beru` file in it is compiled together as one program.

## Comments

```beru
fn main() {
    // a comment to the end of the line
    say(1) /* or one inside a line */
}
```

```text
1
```
