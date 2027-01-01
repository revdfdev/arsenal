# Deciding and Repeating

## `if` and `else`

```beru
fn describe(age: int) -> str {
    if age < 13 {
        return "child"
    } else if age < 20 {
        return "teenager"
    } else {
        return "adult"
    }
}

fn main() {
    say(describe(8))
    say(describe(15))
    say(describe(40))
}
```

```text
child
teenager
adult
```

The condition must be a `bool`. There are no brackets around it, and the braces are always needed.

## Loops

BeRu has one loop keyword, `for`.

`for condition { }` repeats while the condition is true:

```beru
fn main() {
    var count = 1
    for count <= 3 {
        say(count)
        count = count + 1
    }
}
```

```text
1
2
3
```

`for { }` repeats until `break` leaves it. `continue` skips to the next round:

```beru
fn main() {
    var n = 0
    var total = 0
    for {
        n = n + 1
        if n > 5 {
            break
        }
        if n == 3 {
            continue
        }
        total = total + n
    }
    say(total)
}
```

```text
12
```

The compiler still accepts `while condition { }` today, but it is being removed: write `for condition { }`.
