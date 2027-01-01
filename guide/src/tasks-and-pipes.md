# Tasks and Pipes

## Tasks

`spawn` runs a function as a task, at the same time as the rest of the program. Today each task is an operating-system thread.

## Pipes

Tasks share no memory. They talk by sending values through a pipe. `pipe(int)` makes a pipe for `int` values; `pipe(int, 10)` one that holds up to 10 before `send` waits.

```beru
fn double_all(jobs: pipe int, results: pipe int) {
    for {
        let job = jobs.take() else err {
            results.close()
            return
        }
        results.send(job * 2)
    }
}

fn main() {
    let jobs = pipe(int, 10)
    let results = pipe(int, 10)
    spawn double_all(jobs, results)

    jobs.send(1)
    jobs.send(2)
    jobs.send(3)
    jobs.close()

    for {
        let result = results.take() else err {
            return
        }
        say(result)
    }
}
```

```text
2
4
6
```

- `send(value)` puts a value in. Owned values such as lists and structs move into the pipe.
- `take()` waits for a value. It can fail: once the pipe is closed and empty, it gives the error `pipe is closed`. That is how a task knows the work is done.
- `close()` closes the pipe. Sending on a closed pipe stops the program.

## What Cannot Cross

References cannot be sent to a task, so two tasks can never change the same value at once:

```beru,compile_fail
struct Counter {
    value: int
}

fn watch(read counter: Counter) {
    say(counter.value)
}

fn main() {
    let counter = Counter { value: 1 }
    spawn watch(read counter)
}
```

```text
cannot 'spawn' function 'watch' with borrowed parameter
```

Give the task its own value, or send it through a pipe.

## A Program That Waits Forever

If every task is waiting on a pipe that nothing will ever fill, BeRu stops the program instead of hanging:

```beru,should_stop
fn main() {
    let numbers = pipe(int)
    let first = numbers.take() else err {
        return
    }
    say(first)
}
```

```text
stuck: every task is waiting on a pipe
```
