#include <stdio.h>
#include <stdlib.h>

int main(void) {
    long long n = 20000000, capacity = 8, length = 0, count = 0;
    long long *flags = malloc((size_t)capacity * sizeof(*flags));
    if (!flags) return 1;
    for (long long i = 0; i <= n; i++) {
        if (length == capacity) {
            capacity *= 2;
            long long *grown = realloc(flags, (size_t)capacity * sizeof(*flags));
            if (!grown) return 1;
            flags = grown;
        }
        flags[length++] = 1;
    }
    for (long long i = 2; i <= n; i++) {
        if (flags[i] != 1) continue;
        count++;
        for (long long j = i * 2; j <= n; j += i) flags[j] = 0;
    }
    printf("%lld\n", count);
    free(flags);
}
