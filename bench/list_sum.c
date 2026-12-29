#include <stdio.h>
#include <stdlib.h>

int main(void) {
    long long capacity = 8, length = 0;
    long long *xs = malloc((size_t)capacity * sizeof(*xs));
    if (!xs) return 1;
    for (long long i = 0; i < 10000; i++) {
        if (length == capacity) {
            capacity *= 2;
            long long *grown = realloc(xs, (size_t)capacity * sizeof(*xs));
            if (!grown) return 1;
            xs = grown;
        }
        xs[length++] = i;
    }
    long long sum = 0;
    for (long long round = 0; round < 100000; round++) {
        for (long long i = 0; i < length; i++) sum += xs[i];
    }
    printf("%lld\n", sum);
    free(xs);
}
