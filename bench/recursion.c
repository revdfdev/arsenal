#include <stdio.h>

static long long count(long long n, long long depth) {
    if (depth == 0) return n % 7;
    long long a = count(n * 3 + 1, depth - 1);
    long long b = count(n + 5, depth - 1);
    if (a > b) return a - b;
    return b - a + 1;
}

int main(void) {
    printf("%lld\n", count(1, 28));
}
