# References

A reference lends a value to a function without moving it. There are two kinds, written at both the function and the call:

- `read`: the function can look at the value.
- `write`: the function can change it.

```beru
struct Counter {
    value: int
}

fn show(read counter: Counter) {
    say(counter.value)
}

fn bump(write counter: Counter) {
    counter.value = counter.value + 1
}

fn main() {
    var visits = Counter { value: 41 }
    bump(write visits)
    show(read visits)
    say(visits.value)
}
```

```text
42
42
```

Writing `read` and `write` at the call means you can always see, reading the caller, which values a function may change.

## The Rules

Changing a value through `read` is a compile error:

```beru,compile_fail
struct Counter {
    value: int
}

fn bump(read counter: Counter) {
    counter.value = counter.value + 1
}

fn main() {
    var visits = Counter { value: 0 }
    bump(read visits)
}
```

```text
cannot mutate field through read-only 'read' borrow 'counter'
```

One call cannot lend the same value twice if either loan is `write`, so a function never sees a value change under it:

```beru,compile_fail
struct Counter {
    value: int
}

fn add(write into: Counter, write from: Counter) {
    into.value = into.value + from.value
}

fn main() {
    var visits = Counter { value: 1 }
    add(write visits, write visits)
}
```

```text
cannot take two 'write' borrows of 'visits' in the same call
```

A reference always refers to a whole variable. `read box.field` lends `box` and gives a copy of the field.

## References That Outlive a Call

A reference can also be kept in a struct or returned. Then BeRu must be sure the value it refers to is still alive when it is used. Today that is checked while the program runs: using a reference to a value that is gone stops the program with `use after free: stale reference`. This check is being moved into the compiler, so such a program will not compile at all.
