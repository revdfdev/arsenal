#include "../runtime/arsenal_rt.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct Counter {
    ars_int val;
} Counter;

static void test_basic(void) {
    ArsGenPool pool = ars_gen_pool_new(sizeof(Counter), 2);
    ArsGenRef r1 = ars_gen_alloc(&pool);
    ArsGenRef r2 = ars_gen_alloc(&pool);
    ArsGenRef r3 = ars_gen_alloc(&pool); /* triggers second slab */

    Counter *c1 = (Counter *)ars_gen_deref(r1);
    Counter *c2 = (Counter *)ars_gen_deref(r2);
    Counter *c3 = (Counter *)ars_gen_deref(r3);
    c1->val = 10;
    c2->val = 20;
    c3->val = 30;

    /* Earlier refs must remain valid after slab growth */
    assert(((Counter *)ars_gen_deref(r1))->val == 10);
    assert(((Counter *)ars_gen_deref(r2))->val == 20);
    assert(((Counter *)ars_gen_deref(r3))->val == 30);

    ars_gen_free(&pool, r1);
    ArsGenRef r4 = ars_gen_alloc(&pool); /* reuses r1's slot with new gen */
    assert(r4.slot == r1.slot);
    assert(r4.gen != r1.gen);
    ((Counter *)ars_gen_deref(r4))->val = 40;
    assert(((Counter *)ars_gen_deref(r4))->val == 40);

    ars_gen_pool_free(&pool);
    printf("PASS basic\n");
}

static void test_stale_deref(void) {
    ArsGenPool pool = ars_gen_pool_new(sizeof(Counter), 2);
    ArsGenRef r = ars_gen_alloc(&pool);
    ars_gen_free(&pool, r);
    (void)ars_gen_deref(r); /* must exit non-zero */
    ars_gen_pool_free(&pool);
}

static void test_stale_after_reuse(void) {
    ArsGenPool pool = ars_gen_pool_new(sizeof(Counter), 1);
    ArsGenRef old_ref = ars_gen_alloc(&pool);
    ars_gen_free(&pool, old_ref);
    ArsGenRef new_ref = ars_gen_alloc(&pool);
    ((Counter *)ars_gen_deref(new_ref))->val = 99;
    (void)ars_gen_deref(old_ref); /* must exit non-zero */
    ars_gen_pool_free(&pool);
}

static void test_double_free(void) {
    ArsGenPool pool = ars_gen_pool_new(sizeof(Counter), 2);
    ArsGenRef r = ars_gen_alloc(&pool);
    ars_gen_free(&pool, r);
    ars_gen_free(&pool, r); /* must exit non-zero */
    ars_gen_pool_free(&pool);
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: %s <basic|stale_deref|stale_after_reuse|double_free>\n", argv[0]);
        return 2;
    }
    if (strcmp(argv[1], "basic") == 0) {
        test_basic();
    } else if (strcmp(argv[1], "stale_deref") == 0) {
        test_stale_deref();
    } else if (strcmp(argv[1], "stale_after_reuse") == 0) {
        test_stale_after_reuse();
    } else if (strcmp(argv[1], "double_free") == 0) {
        test_double_free();
    } else {
        fprintf(stderr, "unknown test: %s\n", argv[1]);
        return 2;
    }
    return 0;
}
