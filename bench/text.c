#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void) {
    const char *words[] = {"alpha", "beta", "gamma", "delta"};
    long long total = 0;
    for (long long i = 0; i < 10000000; i++) {
        const char *a = words[i % 4], *b = words[(i + 1) % 4];
        size_t a_length = strlen(a), b_length = strlen(b);
        char *pair = malloc(a_length + b_length + 1);
        if (!pair) return 1;
        memcpy(pair, a, a_length);
        memcpy(pair + a_length, b, b_length + 1);
        total += (long long)strlen(pair);
        free(pair);
    }
    printf("%lld\n", total);
}
