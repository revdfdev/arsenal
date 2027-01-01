# Values and Text

## `let` and `var`

`let` makes a value that cannot change. `var` makes one that can.

```beru
fn main() {
    let name = "ann"
    var visits = 1
    visits = visits + 1
    say(name)
    say(visits)
}
```

```text
ann
2
```

Changing a `let` is a compile error:

```beru,compile_fail
fn main() {
    let limit = 10
    limit = 20
}
```

```text
cannot assign to immutable variable 'limit'
```

The type is worked out from the value, or you can write it:

```beru
fn main() {
    let count: int = 3
    let ready: bool = true
    let greeting: str = "hi"
    say(count)
    say(ready)
    say(greeting)
}
```

```text
3
true
hi
```

## The Types

| Type | What it holds |
|---|---|
| `int` | a 64-bit whole number |
| `bool` | `true` or `false` |
| `str` | text |

## Numbers

`+`, `-`, `*`, `/` and `%` work as usual, on whole numbers:

```beru
fn main() {
    say(7 + 3 * 2)
    say(17 / 5)
    say(17 % 5)
    say(-7 % 3)
}
```

```text
13
3
2
-1
```

Dividing by zero, or a result too big for an `int`, stops the program with a clear message instead of giving a wrong answer. [When a Program Stops](when-a-program-stops.md) shows how.

Comparisons give a `bool`: `<`, `<=`, `>`, `>=`, `==`, `!=`. Combine them with `&&`, `||` and `!`.

```beru
fn main() {
    let age = 30
    say(age >= 18 && age < 65)
    say(!(age == 30))
}
```

```text
true
false
```

## Text

Join text with `+`, compare it with `==`, and get its length with `len()`:

```beru
fn main() {
    let first = "ada"
    let full = first + " lovelace"
    say(full)
    say(full.len())
    say(full == "ada lovelace")
}
```

```text
ada lovelace
12
true
```

Put a value inside text with `${ }`. Any expression can go inside:

```beru
fn main() {
    let name = "ann"
    let messages = 3
    say("hello ${name}, you have ${messages + 1} messages")
}
```

```text
hello ann, you have 4 messages
```

Write `\$` for a plain dollar sign.
