# Files

## Whole Files

For small files, read or write everything at once:

```beru
fn main() {
    let path = "notes.txt"
    say(write_file(path, "first line\n"))
    say(append_file(path, "second line\n"))
    say(file_exists(path))
    let text = read_file(path)
    say(text.len())
    say(remove_file(path))
    say(file_exists(path))
}
```

```text
true
true
true
23
true
false
```

`write_file`, `append_file` and `remove_file` return `true` when they worked. That result must be used: calling one on its own line, ignoring it, is a compile error.

`read_file` on a file that does not exist stops the program. Check with `file_exists` first, or use a file handle, below, which gives an error you can handle.

## File Handles

`open_file` opens a file to read (`"r"`), write (`"w"`) or add to (`"a"`). It can fail, so it is handled with `else err`:

```beru
fn main() {
    let path = "log.txt"
    var out = open_file(path, "w") else err {
        say(err)
        return
    }
    say(out.write("one\n"))
    say(out.write("two\n"))
    out.close()

    var input = open_file(path, "r") else err {
        say(err)
        return
    }
    defer input.close()
    let first = input.read_line() else err {
        say(err)
        return
    }
    say(first)
    say(remove_file(path))
}
```

```text
true
true
one
true
```

A file closes by itself when its variable goes out of scope, so `close()` is only needed to close it early.

Writes are buffered. If some text could not be written after all, closing the file stops the program with `could not write everything to a file`, so a lost write is never silent.
