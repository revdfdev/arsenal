# Ownership

BeRu has no garbage collector. Instead, every list, map, struct, file and socket has one owner: the variable that holds it. When the owner goes away, at the end of its block, the value is freed or closed. You never free anything by hand, and nothing is freed twice.

## Moving

Giving a value to another variable, or to a function, moves it. The old variable is then empty, and using it is a compile error:

```beru,compile_fail
fn main() {
    var names = []str()
    names.push("ann")
    let kept = names
    say(names.len())
}
```

```text
use of moved variable 'names' (moved at line 4)
```

This is how BeRu knows each value has exactly one owner. The compiler follows moves through `if` and `else`, through every round of a loop, and through `break` and `continue`:

```beru,compile_fail
fn keep(names: []str) {
    say(names.len())
}

fn main() {
    var names = []str()
    var round = 0
    for round < 2 {
        keep(names)
        round = round + 1
    }
}
```

```text
'names' was moved at line 9 in an earlier round of the loop
```

A function that takes a value owns it, and can give it back by returning it:

```beru
fn with_guest(names: []str) -> []str {
    var all = names
    all.push("guest")
    return all
}

fn main() {
    var names = []str()
    names.push("ann")
    let everyone = with_guest(names)
    say(everyone.len())
}
```

```text
2
```

`int`, `bool` and `str` are copied, not moved, so they can be used after passing them on.

## Lending Instead of Moving

Often a function only needs to look at a value, or change it, and the caller wants it back. That is what references are for, in the next chapter.
