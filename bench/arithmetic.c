#include <stdio.h>

int main(void) {
    long long x = 1;
    for (long long i = 0; i < 500000000; i++) x = (x * 1103515 + 12345) % 2147483648LL;
    printf("%lld\n", x);
}
