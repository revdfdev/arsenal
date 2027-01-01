# Sockets

BeRu can open TCP connections. `tcp_listen` waits for connections on a port, and `tcp_connect` makes one. Both can fail, so both are handled with `else err`.

This example runs a tiny server and a client in one program, on port 7878:

```beru
fn serve(server: sock) {
    var client = server.accept() else err {
        say(err)
        return
    }
    let request = client.read(1024) else err {
        say(err)
        return
    }
    say("server got: ${request}")
    if !client.write("pong") {
        say("could not reply")
    }
}

fn main() {
    let server = tcp_listen("127.0.0.1", 7878) else err {
        say(err)
        return
    }
    spawn serve(server)

    var connection = tcp_connect("127.0.0.1", 7878) else err {
        say(err)
        return
    }
    if !connection.write("ping") {
        say("could not send")
        return
    }
    let reply = connection.read(1024) else err {
        say(err)
        return
    }
    say("client got: ${reply}")
}
```

```text
server got: ping
client got: pong
```

- `accept()` waits for the next connection, for up to 5 seconds.
- `read(max)` reads up to `max` bytes, between 1 and 65536.
- `write(text)` sends all of the text and returns whether it worked. Its result must be used.
- A socket closes by itself when its variable goes out of scope.

BeRu has no TLS, DNS or IPv6 yet, and text cannot hold a zero byte, so this is for simple text protocols for now.
