# Errors

BeRu has no exceptions. A function that can fail says so in its type, with `!` after what it returns, and fails with `fail`:

```beru,ignore
fn divide(a: int, b: int) -> int! {
    if b == 0 {
        return fail("cannot divide by zero")
    }
    return a / b
}
```

## Handling an Error

The caller must handle the error with `else err { }`. Inside, `err` is the error's message, and the block must end in `return`.

```beru
fn divide(a: int, b: int) -> int! {
    if b == 0 {
        return fail("cannot divide by zero")
    }
    return a / b
}

fn show(a: int, b: int) {
    let answer = divide(a, b) else err {
        say(err)
        return
    }
    say(answer)
}

fn main() {
    show(20, 4)
    show(1, 0)
}
```

```text
5
cannot divide by zero
```

An error cannot be ignored. Using the result without `else err` is a compile error:

```beru,compile_fail
fn divide(a: int, b: int) -> int! {
    if b == 0 {
        return fail("cannot divide by zero")
    }
    return a / b
}

fn main() {
    let answer = divide(1, 0)
    say(answer)
}
```

```text
fallible expression requires 'else <err> { ... }'
```

The handler cannot fall through, or leave a loop with `break`, today:

```beru,compile_fail
fn divide(a: int, b: int) -> int! {
    if b == 0 {
        return fail("cannot divide by zero")
    }
    return a / b
}

fn main() {
    for {
        let answer = divide(1, 0) else err {
            break
        }
        say(answer)
    }
}
```

```text
'else' error handler must return
```

Allowing `break` and `continue` here is planned.

## Passing an Error On

A function that can fail itself can pass the error up with `return fail(err)`:

```beru
fn divide(a: int, b: int) -> int! {
    if b == 0 {
        return fail("cannot divide by zero")
    }
    return a / b
}

fn average(total: int, count: int) -> int! {
    let result = divide(total, count) else err {
        return fail(err)
    }
    return result
}

fn main() {
    let value = average(10, 0) else err {
        say("could not average: ${err}")
        return
    }
    say(value)
}
```

```text
could not average: cannot divide by zero
```

## Errors in `main`

When `main` itself fails, the program prints `error:` and the message, and exits with 1:

```beru,should_stop
fn main() -> int! {
    return fail("no config file")
}
```

```text
error: no config file
```

This way of writing `main` is changing. The [design](https://github.com/revdfdev/BeRu/blob/main/DESIGN.md#main) has what comes next.
