# BeRu Language Design

This is the whole language as it is decided so far: what each part looks like and why it was chosen. Most of it is not built yet. Every section says where it stands:

- **Built:** works in the compiler today, with tests.
- **Designed:** decided, not built yet.
- **Agreed:** the direction is decided, the details are not designed yet.

The safety rules behind all of it are in [BOUNDARIES.md](BOUNDARIES.md). The order of work is in [ROADMAP.md](ROADMAP.md).

## What Guides the Design

- **The promise comes first.** If a program compiles, it must not use freed or out-of-bounds memory. A feature that weakens this does not go in.
- **Safe, easy, fast, in that order.** Where safe and easy clash, safe wins. Fast comes last; matching Rust is enough.
- **One way to do each thing.** When two forms would do the same job, BeRu keeps one.
- **No garbage collector and no lifetime labels.** The compiler works out what is safe. When it cannot prove a program safe, it refuses it, even if that refuses some safe programs.
- **Borrow from languages people know.** Go's simplicity, Kotlin's syntax where it reads well, Rust's strictness.

## Variables and Ownership

**Built.** `let` makes a value that cannot change, `var` one that can. A variable owns its value. Lists, maps, structs, files and sockets move when passed on, and using a variable after it moved is a compile error.

```beru
let name = "ann"
var total = 0
total = 10
```

`read` and `write` pass a reference without moving the value, written at both the function and the call:

```beru
struct Counter {
    value: int
}

fn add_one(write counter: Counter) {
    counter.value = counter.value + 1
}

var visits = Counter { value: 0 }
add_one(write visits)
```

There are no `&`, `*` or lifetime labels. A reference always refers to a whole variable. Today a reference that is kept or returned carries a check that runs while the program runs. **Designed for v0.1:** the compiler proves these references safe instead, and refuses a program when it cannot. The run-time check stays as a backup until that passes an audit.

Go's `:=` is left out on purpose: `let` and `var` already say "new variable" and whether it can change, and they avoid Go's shadowing bugs.

## Numbers and Text

**Designed.** Five types cover everyday code:

| Type | What it is |
|---|---|
| `int` | A 64-bit whole number |
| `float` | A 64-bit decimal number |
| `byte` | One byte, for files and network data |
| `bool` | `true` or `false` |
| `str` | Text |

When the exact size matters (network protocols, binary files, calling C), the name says it: `i8` `i16` `i32` `i64`, `u8` `u16` `u32` `u64`, `f32`. There is no `double`, `long` or `short`, because those names do not say how big they are, and in C and Java `float` is the imprecise one. Here `float` is the precise default.

Types never mix silently: `int + float` is an error until you convert one side. A conversion that might not fit returns an error to handle.

```beru
let port: u16 = 8080
let small = u16(count) else err { return fail(err) }
```

Values go inside text with `${ }`, which takes any expression. **Built.**

```beru
say("hello ${name}, you have ${messages.len()} messages")
```

**Agreed:** text has runes, whole Unicode characters, like Go.

A duration is its own type, a whole number of nanoseconds like Go's, written `5s`, `200ms`, `2m`, `1h`. Adding a plain number to one is a compile error: `3` of what? **Designed.**

## Nothing: `T?`

**Designed.** A value that may be missing has the type `T?`, and the missing value is `none`. It must be handled before use. This is Kotlin's syntax with Rust's strictness:

```beru
let port = config.port ?: 8080           // a default
let user = find_user(id) ?: return       // leave when it is missing
say(user?.email ?: "no email")           // safe call
user?.let { say(it.name) }               // run only when it is there

if user != none {
    say(user.name)                       // smart cast: known to be there
}
```

There is no `!!` and no forced unwrap of any kind. "Nothing" is a normal answer, not an error: a missing map key, a closed pipe and the end of input all give `none`.

## Errors

**Built:** a function that can fail returns `T!`, fails with `fail(...)`, and the caller must handle it with `else err { }`. There are no exceptions, nothing unwinds the stack, and no error can be ignored.

```beru
fn read_config(path: str) -> Config! {
    var config_file = open_file(path, "r") else err { return fail(err) }
    ...
}
```

**Designed:** an error is a kind plus a message, so code can tell errors apart without comparing text:

```beru
fn find_user(id: int) -> User! {
    return fail(not_found, "no user ${id}")
}

let user = find_user(7) else err {
    if err.kind == not_found {
        return make_guest()
    }
    return fail(err)                     // passed on, kind and message intact
}
```

Built-in kinds, so every library means the same thing by them: `not_found`, `exists`, `denied`, `invalid`, `timeout`, `closed`, `cancelled`, and `failed`, the kind of a plain `fail("message")`. Programs can add their own kinds later.

Also designed:
- `void!` for a function that returns nothing but can fail.
- `else err { }` may end in `break` or `continue` as well as `return`.

## `main`

**Designed.** `main` has two forms, and the first is preferred:

```beru
fn main() {
    let config = read_config("app.toml") else err {
        log.error(err)
        exit(1)
    }
    serve(config)
}
```

```beru
fn main() -> void! {
    let config = read_config("app.toml") else err { return fail(err) }
    serve(config)
}
```

Any other return type is a compile error. Either form may run for as long as it needs, such as a server that never returns.

**Why `fn main()` is preferred:** `main` is where a program meets the outside world, so what happens on failure should be in sight. Writing `log.error(err)` and `exit(1)` shows exactly what is logged, where it goes, and which exit code the program gives. A server usually wants more than one line anyway: log in its own format, close connections, then exit.

**Why `-> void!` is kept:** for a short tool it removes the same three lines from every error. A failing `main` prints `error: <message>` to standard error and exits with 1, which is what shells and CI expect.

**Why nothing else:** a returned number was where the confusion came from. Today `-> int` is accepted and its value silently ignored. Exit codes stay simple: 0 for success, and `exit(n)` when a program needs another one.

## Multiple Return Values

**Designed,** like Go:

```beru
fn split_name(full: str) -> (str, str) { ... }

let first, last = split_name("Ann Lee")
```

The values are unpacked on the spot. There is no tuple type to store or pass around.

## Structs, Enums and `when`

**Built:** structs hold data. **Designed:** enums, plain or with data, and `when` to handle them.

```beru
public enum Order {
    placed(id: int, items: []str)
    shipped(id: int, tracking: str)
    cancelled(id: int, reason: str)
}

fn Order.summary() -> str {
    return when this {
        placed    { "order ${this.id}: ${this.items.len()} items" }
        shipped   { "order ${this.id}: tracking ${this.tracking}" }
        cancelled { "order ${this.id}: cancelled (${this.reason})" }
    }
}

fn http_message(code: int) -> str {
    return when code {
        200      { "ok" }
        301, 302 { "moved" }
        404      { "not found" }
        else     { "status ${code}" }
    }
}
```

- Each branch has its own braces and never falls through. Commas group values.
- `when` gives a value.
- Over an enum, every case must be handled, so adding a case is a compile error everywhere it is missed. Over `int` or `str`, `else` is required.
- Inside a branch the value already is that case (`this.tracking`), with no cast.

There are no data classes. The struct is where data lives.

## Methods, Interfaces and Generics

**Designed:** methods are extension functions, as in Kotlin. It is one way to write a method, for your own types and for built-in ones:

```beru
fn User.greeting() -> str {
    return "hello, ${this.name}"
}

fn str.shout() -> str {
    return this.upper() + "!"
}
```

An extension is visible only where its package is imported, so two libraries cannot silently clash. There is no `inline` keyword, because the C compiler inlines and generic code is copied per type. There are no `infix` functions, because they are a second way to call a function.

**Designed:** generics use angle brackets and are worked out from the call:

```beru
fn first<T>(xs: []T) -> T? {
    if xs.len() == 0 { return none }
    return xs[0]
}

let n = first([1, 2, 3])                 // T is int
```

Each generic function is copied for each type it is used with, so generic code is as fast as plain code.

**Agreed:**
- Interfaces like Go's: a set of methods, met by any type that has them, with nothing to declare.
- Rules like "T can be compared", for `max`, `sort` and `contains`.

**No `any` type.** Generics, structs with `T?` fields, enums and reading JSON straight into a struct (`parse_json<User>(text)`) cover what `any` is used for. A value whose type is only known while running is where Go and Kotlin programs crash on a wrong cast, so BeRu does not have one.

## Closures

**Agreed:** closures and lambdas, with chaining like Kotlin and Java streams:

```beru
let big = prices.filter { it > 100 }.map { it * 2 }
```

Not designed yet: how a closure that outlives its function keeps what it captured. It must own it, or the promise breaks.

## Lists, Slices and Maps

**Built:** `[]T` lists and maps, with every index checked.

**Designed:** three kinds of list, written in the type:

| Type | Grows | Shrinks | A slice of it can be kept |
|---|---|---|---|
| `[]int` | Yes | Yes | Only in a local variable, and the list cannot shrink while the slice is used |
| `[+]int` | Yes | No | Anywhere |
| `[64]int` | No | No | Anywhere |

A slice is a view into part of a list, Go-style: `xs[1:3]`. It never grows, so it has none of Go's `append` surprises. The list kinds are what make slices safe without a garbage collector: a list that never shrinks can never leave a slice pointing at freed memory, and the compiler checks the rest. Everyday code uses plain `[]`; `[+]` is for keeping pieces of a big list, such as lines of a file or parts of a network buffer, without copying them.

Types of containers use angle brackets; lists keep square brackets. Lists and maps fill in one line:

```beru
let primes = [2, 3, 5, 7]                // []int
let ages = ["ann": 30, "bob": 25]        // map<str, int>
var cache = map<str, int>()              // an empty one names its type
var buffer = [64]int()                   // starts filled with zeros
```

Lists have `push`, `insert`, `pop`, `remove_at`, `clear`, `contains`, `index_of`, `sort`, `reverse` and `reduce`. The ones that shrink (`pop`, `remove_at`, `clear`) are refused on `[+]` and `[64]` lists, because those never shrink.

Maps keep `get` and `set`. `get` gives a view into the map as `T?`, checked at compile time like a slice, so nothing is copied behind your back. `take` removes an entry and gives it to you.

## Loops and Operators

**Built:** `for { }` runs forever and `for cond { }` runs while the condition holds. There is no `while`: `for` is the only loop keyword. **Designed:** the compiler still accepts `while` today, and it is removed.

**Designed,** following Go. The end of a range is never included, the same rule as slices:

```beru
for i in range 10 { }                    // 0 to 9
for i in range 2, 10 { }                 // 2 to 9
for i in range 10, 0, -1 { }             // 10 down to 1
for name in names { }                    // each item
for i, name in names { }                 // position and item
for name, age in ages { }                // key and value of a map
for job in jobs { }                      // messages from a pipe until it closes
```

`+=`, `-=`, `*=`, `/=` and `%=` work as usual. `count++` and `count--` are statements on their own line, never inside an expression, as in Go. That removes C's off-by-one and evaluation-order bugs.

## Concurrency

**Built:** `spawn` runs a function as a task, and pipes carry messages between tasks. References cannot cross from one task to another, only owned values, which move.

```beru
let results = pipe(int, 10)
spawn work(results)
let n = results.take() else err { return }
```

**Designed:** the rest of the set, with nothing that needs pairing up by hand:

```beru
fn main() {
    let counts = shared(map<str, int>())
    for path in args() {
        spawn count_words(path, counts)
    }
    wait                                  // wait for the tasks here
    lock read counts { say("${counts.len()} different words") }
}

fn count_words(path: str, counts: shared<map<str, int>>) {
    let text = read_file(path) else err { say(err); return }
    for word in text.words() {
        lock write counts { counts.set(word, (counts.get(word) ?: 0) + 1) }
    }
}
```

- **Waiting:** a function does not return until the tasks it spawned are done. `wait` on its own line waits earlier. There is no WaitGroup and no counter to get wrong.
- **Shared memory:** `shared(T)` can only be touched inside `lock read x { }` (many readers) or `lock write x { }` (one writer). The compiler checks three rules:
  - a reference made inside a lock block cannot leave it, so there are no data races;
  - lock blocks cannot nest, even through a call, so lock order cannot deadlock;
  - a lock block cannot wait on a pipe or socket, so a lock is never held while a task sleeps.
- **Waiting on several pipes**, like Go's `select`, runs the first that is ready and picks fairly:
  ```beru
  wait for {
      jobs.take() as job { handle(job) }
      stop.take()        { return }
      after 30s          { say("idle") }
  }
  ```
- **Cancellation**, without `async` or `await`:
  ```beru
  spawn fetch("https://mirror-eu.example.com/${path}")
  spawn fetch("https://mirror-us.example.com/${path}")
  let data = wait first 10s else err { return fail(err) }
  ```
  The first answer wins and the other tasks are cancelled. A task is cancelled only where it waits (on a pipe, socket or timer), which gives it the error kind `cancelled`, so no task is stopped halfway through its work. `wait 10s` sets a time limit.

There is no Mutex, Unlock, Add or Done, no `async`, and no marked functions. Later, `spawn` becomes a cheap routine, like a goroutine, without any code changing.

## Crashes

A crash means a bug: something that should never happen. Expected failures are errors. **Built:** an index out of bounds, an overflowing number, dividing by zero, a stale reference or sending on a closed pipe stops the program with a clear message.

**Designed:** `crash("message")` stops for a bug you find yourself, like Go's `panic`.

**Agreed:** crashes follow Erlang's "let it crash". A crash stops only the task it happens in, and programs recover by themselves instead of guarding every case. Every crash is logged, restarted or not, so a task that keeps crashing is never silent. How recovery is written is still open, and it is built after `v0.1`. Until then a crash stops the whole program.

## Constants and Statics

**Agreed:** `const` and `static` exist. A `static` that can change must stay free of data races, so it is either read-only or `shared`.

## Packages and Colony

**Built:** all `.beru` files in a folder compile together as one unit.

**Designed:** Colony is the package manager and build tool, like Rust's Cargo. Every program goes through it, and `beru` is the compiler it calls.

```sh
colony new shop          # a new program: beru.toml at the top, code in src/
colony add github.com/someone/http
colony build
colony run
colony test
```

- Imports are full paths, like Go's: `import "github.com/someone/http"`.
- What Colony handles are called packages.
- Dependencies work like Deno's and Bun's. The files are TOML: `beru.toml` and `beru.lock`.
- Installing a package never runs its code.
- `beru.lock` keeps a SHA-256 hash of every package, and a package whose content changed is refused.
- A name other packages can use is marked `public`. Everything else is private to its package.

## Calling C

**Designed:** BeRu uses C libraries (OpenSSL, SQLite, zlib) through `extern fn`, and keeps BeRu code safe while doing it:

- Only simple values cross: numbers, `bool`, `str` and bytes. BeRu code never sees a raw pointer.
- A C object is a handle (`extern type Db freed by sqlite3_close`) that moves, is never copied, and is freed automatically.
- A null pointer becomes `T?`. C error codes become BeRu error kinds.
- Who frees text returned by C is declared once.
- Declarations are checked against the library's real C header.
- Libraries are linked from `beru.toml`, and which packages call C is always visible.

The promise covers BeRu code, and says so: a bug inside a C library is that library's bug. Callbacks from C, blocking C calls and calling BeRu from C come when a real library needs them.

## The Standard Library

**Designed.** Packages imported by path, like Go's, written in BeRu on a small C core: `std/text`, `std/os`, `std/io`, `std/path`, `std/time`, `std/log`, `std/math`, `std/random`, `std/args`, `std/json`, `std/net`, `std/http`, `std/hash`, `std/crypto`, `std/tls`, `std/encoding`, `std/compress`, `std/regex` and `std/process`. What each holds is in [ROADMAP.md](ROADMAP.md#4-calling-c-and-the-standard-library).

```beru
import "std/text"
import "std/log"

let words = text.split(line, " ")
log.info("read ${words.len()} words")
```

- **One package per job.** Go split file helpers between `io`, `os` and `ioutil`, then had to deprecate `ioutil`. BeRu keeps one `std/io`.
- **Helpers are methods.** Sorting and searching are list and map methods, not a package.
- **Left out on purpose:** Go's `context` and `sync`, because `wait` and `lock` do their jobs; `reflect` and `unsafe`, because they would break the promise; databases, templates and images, which belong in packages.
- **Crash lines and `std/log` use the same format,** so a program's log and its crashes read as one stream.

## Written for Agents Too

**Agreed.** BeRu is made for AI agents to write well, as well as people. Much of it already points that way: one way to do each thing, no hidden behaviour, and compiler errors in plain English that say what to write instead. How agents learn BeRu, and when this work comes in the plan, is not designed yet.

## Tests

**Designed:** tests sit next to the code they test, and are left out of normal builds:

```beru
public fn with_tax(amount: int) -> int {
    return amount + amount * 18 / 100
}

test "adds 18 percent tax" {
    expect(with_tax(100) == 118)
}
```

`colony test` runs them under the memory checks, so a test that leaks or uses freed memory fails too.

## Still Open

These are known and not decided yet:

- **Agents:** how an agent learns BeRu, and when that work comes.
- **Crash recovery:** how restarting a crashed task is written. It is built after `v0.1`.
- **Closures:** how a closure that outlives its function owns what it captured.
- **Generics:** the rules for what `T` can do (`T: compare` and similar).
- **Interfaces, runes, `const` and `static`:** the details.
- **Structs:** field visibility and default values.
