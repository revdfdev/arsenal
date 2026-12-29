/* A zero byte from the network must be an error, not a shorter text. */
#include "../runtime/arsenal_rt.h"

#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int main(void) {
    int ends[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, ends) != 0 || write(ends[1], "ab\0cd", 5) != 5) {
        perror("socketpair");
        return 2;
    }
    ArsSock socket = { .fd = ends[0] };
    ArsResStr text = ars_sock_read(&socket, 100);
    int failed = !text.is_err || strstr(text.as.err, "zero byte") == NULL;
    if (failed) fprintf(stderr, "got '%s'\n", text.is_err ? text.as.err : text.as.ok);
    close(ends[1]);
    ars_sock_close(&socket);
    ars_runtime_cleanup();
    return failed;
}
