# Lists and Maps

## Lists

`[]int()` makes an empty list of `int`. `push` adds to the end, `len()` gives the length, and `xs[i]` reads or changes an item, counting from 0:

```beru
fn main() {
    var scores = []int()
    scores.push(10)
    scores.push(20)
    scores.push(30)
    scores[1] = 25
    say(scores.len())
    say(scores[1])

    var total = 0
    var i = 0
    for i < scores.len() {
        total = total + scores[i]
        i = i + 1
    }
    say(total)
}
```

```text
3
25
65
```

Every index is checked. Reading past the end stops the program instead of reading memory it should not:

```beru,should_stop
fn main() {
    var scores = []int()
    scores.push(10)
    say(scores[3])
}
```

```text
index out of bounds
```

A list in a `let` cannot change:

```beru,compile_fail
fn main() {
    let names = []str()
    names.push("ann")
}
```

```text
cannot call 'push' on immutable 'let' list 'names'
```

Lists can hold any type, lists included: `[][]int()` is a list of lists.

## Maps

`map[str]int()` makes a map from `str` keys to `int` values. Keys are `int` or `str`.

```beru
fn main() {
    var ages = map[str]int()
    ages.set("ann", 30)
    ages.set("bob", 25)
    ages.set("ann", 31)
    say(ages.len())
    say(ages.has("bob"))
    say(ages.del("bob"))
    say(ages.has("bob"))
}
```

```text
2
true
true
false
```

`get` can fail, because the key may be missing, so it must be handled with `else err` ([Errors](errors.md) explains this):

```beru
fn main() {
    var ages = map[str]int()
    ages.set("ann", 31)
    let age = ages.get("ann") else err {
        say(err)
        return
    }
    say(age)
    let missing = ages.get("zoe") else err {
        say(err)
        return
    }
    say(missing)
}
```

```text
31
key not found
```

Lists and maps free their memory by themselves when they are no longer used. [Ownership](ownership.md) explains when.
