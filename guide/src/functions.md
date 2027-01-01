# Functions

A function is written with `fn`. Inputs have a name and a type, and the type after `->` is what it returns:

```beru
fn area(width: int, height: int) -> int {
    return width * height
}

fn greet(name: str) {
    say("hello, ${name}")
}

fn main() {
    say(area(3, 4))
    greet("bob")
}
```

```text
12
hello, bob
```

A function with no `->` returns nothing. A function that returns a value must return one on every path:

```beru,compile_fail
fn sign(n: int) -> int {
    if n > 0 {
        return 1
    }
}

fn main() {
    say(sign(5))
}
```

```text
can end without returning a value
```

## `defer`

`defer` runs a call when the block ends, however it ends: at the closing brace, at `return`, `break` or `continue`.

```beru
fn work() {
    defer say("cleaned up")
    say("working")
    return
}

fn main() {
    work()
}
```

```text
working
cleaned up
```

It keeps cleanup next to the thing it cleans up.

## Statements End at a New Line

A statement ends at a new line, a `;`, or a `}`. Two values side by side are an error, not a surprise:

```beru,compile_fail
fn main() {
    let total = 12 500
}
```

```text
expected a new line or ';' before '500'
```
