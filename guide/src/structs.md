# Structs

A struct groups values under one name:

```beru
struct Point {
    x: int,
    y: int
}

struct Line {
    from: Point,
    to: Point
}

fn main() {
    let line = Line { from: Point { x: 1, y: 2 }, to: Point { x: 4, y: 6 } }
    say(line.to.x - line.from.x)

    var corner = Point { x: 0, y: 0 }
    corner.x = 5
    say(corner.x)
}
```

```text
3
5
```

Every field is given when a struct is made. A field can be changed only when the struct is in a `var`.

Structs can be passed to and returned from functions:

```beru
struct Size {
    width: int,
    height: int
}

fn double(size: Size) -> Size {
    return Size { width: size.width * 2, height: size.height * 2 }
}

fn main() {
    let big = double(Size { width: 3, height: 4 })
    say("${big.width} by ${big.height}")
}
```

```text
6 by 8
```

Structs cannot be compared with `==`; compare their fields instead.

```beru,compile_fail
struct Point {
    x: int,
    y: int
}

fn main() {
    let a = Point { x: 1, y: 2 }
    say(a == a)
}
```

```text
incompatible operands for equality check
```
