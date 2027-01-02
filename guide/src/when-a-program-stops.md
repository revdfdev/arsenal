# When a Program Stops

Some mistakes can only be found while a program runs. BeRu never lets one quietly do damage: the program stops, prints what went wrong, and exits with 1. Each message starts with `beru runtime error:`.

Reading past the end of a list:

```beru,should_stop
fn main() {
    var items = []int()
    say(items[0])
}
```

```text
index out of bounds
```

A number too big for an `int`, instead of wrapping around to a wrong answer:

```beru,should_stop
fn main() {
    var big = 9223372036854775807
    big = big + 1
    say(big)
}
```

```text
number too big
```

Dividing by zero:

```beru,should_stop
fn main() {
    let none_left = 0
    say(10 / none_left)
}
```

```text
division by zero
```

Sending on a closed pipe:

```beru,should_stop
fn main() {
    let numbers = pipe(int)
    numbers.close()
    numbers.send(1)
}
```

```text
cannot send: the pipe is closed
```

Others you may meet:

- `use after free: stale reference`: a kept reference to a value that is gone. This one is moving into the compiler.
- `out of stack: too many calls inside each other`: calls nested too deeply.
- `stuck: every task is waiting on a pipe, and none can go on`.
- `could not write everything to a file`.
- `cannot take the remainder of the smallest int by -1`: the one remainder C cannot compute safely.

These stops are for bugs. Problems a program should expect, such as a missing file or a closed connection, are errors it handles with `else err`.
