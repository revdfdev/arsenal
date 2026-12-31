/* Network calls must carry on after a signal, for example when a program is
 * paused and continued. */
#define _POSIX_C_SOURCE 200809L

#include "../runtime/beru_rt.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static pthread_t main_thread;
static struct sockaddr_in address;

static void on_signal(int signal_number) { (void)signal_number; }

static void pause_ms(long ms) {
    struct timespec time = { .tv_sec = 0, .tv_nsec = ms * 1000000L };
    nanosleep(&time, NULL);
}

/* Interrupts the main thread a few times, then connects and sends a word. */
static void *interrupt_then_send(void *unused) {
    (void)unused;
    for (int i = 0; i < 3; i++) {
        pause_ms(50);
        pthread_kill(main_thread, SIGUSR1);
    }
    pause_ms(50);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&address, sizeof(address)) != 0) return NULL;
    for (int i = 0; i < 3; i++) {
        pause_ms(50);
        pthread_kill(main_thread, SIGUSR1);
    }
    pause_ms(50);
    if (send(fd, "hello", 5, 0) != 5) perror("send");
    close(fd);
    return NULL;
}

int main(void) {
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = on_signal; /* without SA_RESTART */
    sigaction(SIGUSR1, &action, NULL);
    main_thread = pthread_self();

    BeruSock server = { .fd = socket(AF_INET, SOCK_STREAM, 0) };
    socklen_t length = sizeof(address);
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(server.fd, (struct sockaddr *)&address, sizeof(address)) != 0 || listen(server.fd, 1) != 0 ||
        getsockname(server.fd, (struct sockaddr *)&address, &length) != 0) {
        perror("listen");
        return 2;
    }
    pthread_t sender;
    if (pthread_create(&sender, NULL, interrupt_then_send, NULL) != 0) return 2;

    BeruResSock client = beru_sock_accept(&server);
    if (client.is_err) {
        fprintf(stderr, "accept: %s\n", client.as.err);
        return 1;
    }
    BeruResStr text = beru_sock_read(&client.as.ok, 16);
    if (text.is_err || strcmp(text.as.ok, "hello") != 0) {
        fprintf(stderr, "read: %s\n", text.is_err ? text.as.err : text.as.ok);
        return 1;
    }
    pthread_join(sender, NULL);
    beru_sock_close(&client.as.ok);
    beru_sock_close(&server);
    beru_temps_free();
    return 0;
}
