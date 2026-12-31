#define _XOPEN_SOURCE 700 /* POSIX 2008 and signal stacks */

#include "beru_rt.h"

#include <errno.h>
#include <fcntl.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/random.h>
#endif

/* Running out of stack */

/* Calls inside each other use up the stack until one touches the guard page
 * below it. The system then sends SIGSEGV, which is handled on a small stack of
 * its own. Nothing is checked per call, so normal calls cost nothing extra. */

/* The current thread is inside printf, so its output cannot be flushed. */
static _Thread_local volatile sig_atomic_t beru_is_printing = 0;

#ifdef __linux__
#define BERU_SIGNAL_STACK_SIZE (32u * 1024u)
#define BERU_GUARD_REACH (64u * 1024u) /* how far from the end of the stack counts as running out */

/* Hidden by _XOPEN_SOURCE. */
extern int pthread_getattr_np(pthread_t thread, pthread_attr_t *attributes);

static _Thread_local uintptr_t beru_stack_end = 0;
static struct sigaction beru_previous_segv;

static void beru_on_segv(int signal_number, siginfo_t *info, void *context) {
    (void)signal_number;
    (void)context;
    uintptr_t address = (uintptr_t)info->si_addr;
    if (beru_stack_end == 0 || address > beru_stack_end + BERU_GUARD_REACH ||
        address < beru_stack_end - BERU_GUARD_REACH) {
        /* Something else: let it happen again without this handler. */
        sigaction(SIGSEGV, &beru_previous_segv, NULL);
        return;
    }
    if (!beru_is_printing) fflush(stdout);
    static const char message[] = "beru runtime error: out of stack: too many calls inside each other\n";
    ssize_t written = write(STDERR_FILENO, message, sizeof(message) - 1);
    (void)written;
    _exit(1);
}

/* Each thread needs its own signal stack. 'previous' gets the one it had. */
static void beru_watch_stack(void *signal_stack, stack_t *previous) {
    pthread_attr_t attributes;
    void *lowest = NULL;
    size_t size = 0;
    sigaltstack(NULL, previous);
    if (pthread_getattr_np(pthread_self(), &attributes) != 0) return;
    if (pthread_attr_getstack(&attributes, &lowest, &size) == 0) beru_stack_end = (uintptr_t)lowest;
    pthread_attr_destroy(&attributes);
    stack_t stack = { .ss_sp = signal_stack, .ss_size = BERU_SIGNAL_STACK_SIZE };
    sigaltstack(&stack, NULL);
}

__attribute__((constructor)) static void beru_watch_main_stack(void) {
    static unsigned char signal_stack[BERU_SIGNAL_STACK_SIZE];
    stack_t previous;
    beru_watch_stack(signal_stack, &previous);
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = beru_on_segv;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &action, &beru_previous_segv);
}
#endif

/* Arena allocator */

#define BERU_DEFAULT_BLOCK_SIZE (64u * 1024u)

struct BeruArenaBlock {
    struct BeruArenaBlock *next;
    size_t cap;
    size_t used;
    unsigned char data[];
};

static size_t beru_align_up(size_t val, size_t align) {
    if (align <= 1) return val;
    size_t rem = val % align;
    if (rem == 0) return val;
    size_t add = align - rem;
    if (val > SIZE_MAX - add) return SIZE_MAX;
    return val + add;
}

_Noreturn static void beru_fatal(const char *msg) {
    fprintf(stderr, "beru runtime error: %s\n", msg);
    exit(1);
}

size_t beru_size(beru_int size) {
    if (size < 0) beru_fatal("a list or pipe size cannot be negative");
    return (size_t)size;
}

void beru_main_failed(beru_str message) {
    fprintf(stderr, "error: %s\n", message);
}

static BeruArenaBlock *beru_block_new(size_t cap) {
    if (cap > SIZE_MAX - sizeof(BeruArenaBlock)) {
        beru_fatal("arena block size overflow");
    }
    BeruArenaBlock *b = malloc(sizeof(BeruArenaBlock) + cap);
    if (!b) beru_fatal("out of memory");
    b->next = NULL;
    b->cap = cap;
    b->used = 0;
    return b;
}

BeruArena beru_arena_new(size_t block_size) {
    BeruArena a;
    a.head = NULL;
    a.default_block_size = block_size > 0 ? block_size : BERU_DEFAULT_BLOCK_SIZE;
    return a;
}

void *beru_arena_alloc(BeruArena *a, size_t size, size_t align) {
    if (!a) beru_fatal("null arena");
    if (size == 0) size = 1;
    if (align == 0) align = sizeof(void *);

    if (a->head) {
        size_t offset = beru_align_up(a->head->used, align);
        if (offset != SIZE_MAX && size <= a->head->cap && offset <= a->head->cap - size) {
            void *ptr = a->head->data + offset;
            memset(ptr, 0, size);
            a->head->used = offset + size;
            return ptr;
        }
    }

    size_t cap = a->default_block_size;
    if (size > SIZE_MAX - align) beru_fatal("arena allocation overflow");
    size_t needed = size + align;
    if (needed > cap) cap = needed;

    BeruArenaBlock *b = beru_block_new(cap);
    b->next = a->head;
    a->head = b;

    size_t offset = beru_align_up(0, align);
    void *ptr = b->data + offset;
    memset(ptr, 0, size);
    b->used = offset + size;
    return ptr;
}

void beru_arena_free(BeruArena *a) {
    if (!a) return;
    BeruArenaBlock *b = a->head;
    while (b) {
        BeruArenaBlock *next = b->next;
        free(b);
        b = next;
    }
    a->head = NULL;
}

/* Generational slot pool */

#define BERU_DEFAULT_GEN_SLOTS 64u

/* Threads share the pools, so taking and returning a slot is locked. */
static pthread_mutex_t g_gen_mu = PTHREAD_MUTEX_INITIALIZER;

struct BeruGenSlab {
    struct BeruGenSlab *next;
    size_t count;
};

static size_t beru_gen_stride(size_t slot_size) {
    size_t align = _Alignof(max_align_t);
    size_t header = beru_align_up(sizeof(BeruGenSlot), align);
    if (header == SIZE_MAX || slot_size > SIZE_MAX - header) {
        beru_fatal("gen pool slot size overflow");
    }
    size_t stride = beru_align_up(header + slot_size, align);
    if (stride == SIZE_MAX) {
        beru_fatal("gen pool slot stride overflow");
    }
    return stride;
}

static unsigned char *beru_gen_slot_data(BeruGenSlot *slot) {
    size_t align = _Alignof(max_align_t);
    size_t header = beru_align_up(sizeof(BeruGenSlot), align);
    return (unsigned char *)slot + header;
}

static void beru_gen_grow(BeruGenPool *pool) {
    size_t align = _Alignof(max_align_t);
    size_t slab_hdr = beru_align_up(sizeof(BeruGenSlab), align);
    size_t stride = beru_gen_stride(pool->slot_size);
    if (pool->slots_per_slab > (SIZE_MAX - slab_hdr) / stride) {
        beru_fatal("gen pool slab size overflow");
    }
    size_t total = slab_hdr + pool->slots_per_slab * stride;
    BeruGenSlab *slab = malloc(total);
    if (!slab) beru_fatal("out of memory");
    slab->next = pool->slabs;
    slab->count = pool->slots_per_slab;
    pool->slabs = slab;

    unsigned char *base = (unsigned char *)slab + slab_hdr;
    for (size_t i = pool->slots_per_slab; i > 0; i--) {
        BeruGenSlot *slot = (BeruGenSlot *)(base + (i - 1) * stride);
        slot->gen = 0;
        slot->next_free = pool->free_head;
        pool->free_head = slot;
    }
}

BeruGenPool beru_gen_pool_new(size_t slot_size, size_t slots_per_slab) {
    if (slot_size == 0) {
        beru_fatal("gen pool slot size must be greater than zero");
    }
    BeruGenPool pool;
    pool.slabs = NULL;
    pool.free_head = NULL;
    pool.slot_size = slot_size;
    pool.slots_per_slab = slots_per_slab ? slots_per_slab : BERU_DEFAULT_GEN_SLOTS;
    return pool;
}

void beru_gen_pool_free(BeruGenPool *pool) {
    if (!pool) return;
    BeruGenSlab *s = pool->slabs;
    while (s) {
        BeruGenSlab *next = s->next;
        free(s);
        s = next;
    }
    pool->slabs = NULL;
    pool->free_head = NULL;
}

BeruGenRef beru_gen_alloc(BeruGenPool *pool) {
    if (!pool) beru_fatal("null gen pool");
    pthread_mutex_lock(&g_gen_mu);
    if (!pool->free_head) {
        beru_gen_grow(pool);
    }
    BeruGenSlot *slot = pool->free_head;
    pool->free_head = slot->next_free;
    slot->next_free = NULL;

    if (slot->gen >= UINT64_MAX - 1) {
        beru_fatal("generation counter exhausted");
    }
    slot->gen += 1; /* odd = alive */
    memset(beru_gen_slot_data(slot), 0, pool->slot_size);

    BeruGenRef ref;
    ref.slot = slot;
    ref.gen = slot->gen;
    pthread_mutex_unlock(&g_gen_mu);
    return ref;
}

void beru_gen_stale_panic(void) {
    beru_fatal("use after free: stale reference");
}

void beru_gen_free(BeruGenPool *pool, BeruGenRef ref) {
    if (!pool) beru_fatal("null gen pool");
    pthread_mutex_lock(&g_gen_mu);
    if (!ref.slot || (ref.gen & 1u) == 0 || ref.slot->gen != ref.gen) {
        beru_fatal("double free or stale reference");
    }
    ref.slot->gen += 1; /* even = freed */
    ref.slot->next_free = pool->free_head;
    pool->free_head = ref.slot;
    pthread_mutex_unlock(&g_gen_mu);
}

/* Bounds-checked dynamic list ([]T) */

BeruList beru_list_new(size_t elem_size, size_t init_cap) {
    if (elem_size == 0) {
        beru_fatal("list elem_size must be greater than zero");
    }
    BeruList l;
    l.data = NULL;
    l.len = 0;
    l.cap = 0;
    l.elem_size = elem_size;
    l.drop = NULL;
    if (init_cap > 0) {
        if (init_cap > SIZE_MAX / elem_size) {
            beru_fatal("list allocation overflow");
        }
        l.data = malloc(init_cap * elem_size);
        if (!l.data) beru_fatal("out of memory");
        l.cap = init_cap;
    }
    return l;
}

void beru_list_push(BeruList *l, const void *elem) {
    if (!l || !elem) beru_fatal("null list push");
    if (l->len == l->cap) {
        size_t new_cap = l->cap ? l->cap : 8u;
        if (l->cap) {
            if (l->cap > SIZE_MAX / 2u) beru_fatal("list capacity overflow");
            new_cap = l->cap * 2u;
        }
        if (new_cap > SIZE_MAX / l->elem_size) beru_fatal("list allocation overflow");
        unsigned char *nb = realloc(l->data, new_cap * l->elem_size);
        if (!nb) beru_fatal("out of memory");
        l->data = nb;
        l->cap = new_cap;
    }
    memcpy(l->data + l->len * l->elem_size, elem, l->elem_size);
    l->len++;
}

void beru_list_oob_panic(void) {
    beru_fatal("index out of bounds");
}

void beru_list_free(BeruList *l) {
    if (!l) return;
    if (l->drop) {
        for (size_t i = 0; i < l->len; i++) l->drop(l->data + i * l->elem_size);
    }
    free(l->data);
    l->data = NULL;
    l->len = 0;
    l->cap = 0;
}

/* Open-addressing hash map (map[K]V) */

static uint64_t beru_random_seed(void) {
    static uint64_t counter = 0;
    uint64_t seed = 0;
#ifdef __linux__
    if (getrandom(&seed, sizeof(seed), 0) == (ssize_t)sizeof(seed) && seed != 0) {
        return seed;
    }
#endif
    FILE *f = fopen("/dev/urandom", "rb");
    if (f) {
        size_t got = fread(&seed, 1, sizeof(seed), f);
        fclose(f);
        if (got == sizeof(seed) && seed != 0) return seed;
    }
    seed = (uint64_t)(uintptr_t)&seed ^ (++counter * UINT64_C(0x9e3779b97f4a7c15));
    return seed ? seed : UINT64_C(0xdeadbeefcafebabe);
}

static uint64_t beru_hash_int(uint64_t seed, beru_int k) {
    uint64_t x = (uint64_t)k ^ seed;
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31);
}

static uint64_t beru_hash_str(uint64_t seed, beru_str s) {
    if (!s) s = "";
    uint64_t h = UINT64_C(14695981039346656037) ^ seed;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= (uint64_t)*p;
        h *= UINT64_C(1099511628211);
    }
    h ^= h >> 33;
    h *= UINT64_C(0xff51afd7ed558ccd);
    h ^= h >> 33;
    return h;
}

static bool beru_map_key_eq_str(beru_str a, beru_str b) {
    if (!a) a = "";
    if (!b) b = "";
    return strcmp(a, b) == 0;
}

static void beru_map_rehash(BeruMap *m, size_t new_cap) {
    if (new_cap == 0 || new_cap > SIZE_MAX / m->val_size) {
        beru_fatal("map allocation overflow");
    }
    size_t key_sz = (m->key_kind == BERU_KEY_INT) ? sizeof(beru_int) : sizeof(beru_str);
    if (new_cap > SIZE_MAX / key_sz) {
        beru_fatal("map key allocation overflow");
    }
    unsigned char *nstates = calloc(new_cap, 1);
    void *nkeys = calloc(new_cap, key_sz);
    unsigned char *nvals = calloc(new_cap, m->val_size);
    if (!nstates || !nkeys || !nvals) {
        free(nstates);
        free(nkeys);
        free(nvals);
        beru_fatal("out of memory");
    }

    size_t mask = new_cap - 1;
    for (size_t i = 0; i < m->cap; i++) {
        if (m->states[i] != 1) continue;
        uint64_t h = (m->key_kind == BERU_KEY_INT)
                         ? beru_hash_int(m->seed, ((beru_int *)m->keys)[i])
                         : beru_hash_str(m->seed, ((beru_str *)m->keys)[i]);
        size_t idx = (size_t)(h & mask);
        while (nstates[idx] == 1) {
            idx = (idx + 1) & mask;
        }
        nstates[idx] = 1;
        if (m->key_kind == BERU_KEY_INT) {
            ((beru_int *)nkeys)[idx] = ((beru_int *)m->keys)[i];
        } else {
            ((beru_str *)nkeys)[idx] = ((beru_str *)m->keys)[i];
        }
        memcpy(nvals + idx * m->val_size, m->vals + i * m->val_size, m->val_size);
    }

    free(m->states);
    free(m->keys);
    free(m->vals);
    m->states = nstates;
    m->keys = nkeys;
    m->vals = nvals;
    m->cap = new_cap;
    m->used = m->len;
}

static void beru_map_maybe_grow(BeruMap *m) {
    if (m->cap == 0) {
        beru_map_rehash(m, 16u);
        return;
    }
    if (m->used == SIZE_MAX || m->used + 1u > SIZE_MAX / 10u || m->cap > SIZE_MAX / 10u) {
        beru_fatal("map capacity overflow");
    }
    if ((m->used + 1u) * 10u >= m->cap * 7u) {
        size_t target = m->cap;
        if (m->len > SIZE_MAX / 2u || m->len * 2u >= m->cap) {
            if (m->cap > SIZE_MAX / 2u) beru_fatal("map capacity overflow");
            target = m->cap * 2u;
        }
        beru_map_rehash(m, target);
    }
}

BeruMap beru_map_new(int key_kind, size_t val_size) {
    if (val_size == 0) beru_fatal("map val_size must be greater than zero");
    if (key_kind != BERU_KEY_INT && key_kind != BERU_KEY_STR) {
        beru_fatal("map key kind must be int or str");
    }
    BeruMap m;
    memset(&m, 0, sizeof(m));
    m.key_kind = key_kind;
    m.val_size = val_size;
    m.seed = beru_random_seed();
    return m;
}

void beru_map_set_int(BeruMap *m, beru_int key, const void *val) {
    if (!m || !val) beru_fatal("null map set");
    beru_map_maybe_grow(m);
    size_t mask = m->cap - 1;
    size_t idx = (size_t)(beru_hash_int(m->seed, key) & mask);
    size_t first_tomb = m->cap;
    for (;;) {
        if (m->states[idx] == 0) {
            size_t dst = (first_tomb < m->cap) ? first_tomb : idx;
            if (m->states[dst] == 0) m->used++;
            m->states[dst] = 1;
            ((beru_int *)m->keys)[dst] = key;
            memcpy(m->vals + dst * m->val_size, val, m->val_size);
            m->len++;
            return;
        }
        if (m->states[idx] == 1 && ((beru_int *)m->keys)[idx] == key) {
            if (m->drop) m->drop(m->vals + idx * m->val_size);
            memcpy(m->vals + idx * m->val_size, val, m->val_size);
            return;
        }
        if (m->states[idx] == 2 && first_tomb == m->cap) {
            first_tomb = idx;
        }
        idx = (idx + 1) & mask;
    }
}

/* Takes over one use of the key. */
void beru_map_set_str(BeruMap *m, beru_str key, const void *val) {
    if (!m || !val) beru_fatal("null map set");
    if (!key) key = BERU_LIT("");
    beru_map_maybe_grow(m);
    size_t mask = m->cap - 1;
    size_t idx = (size_t)(beru_hash_str(m->seed, key) & mask);
    size_t first_tomb = m->cap;
    for (;;) {
        if (m->states[idx] == 0) {
            size_t dst = (first_tomb < m->cap) ? first_tomb : idx;
            if (m->states[dst] == 0) m->used++;
            m->states[dst] = 1;
            ((beru_str *)m->keys)[dst] = key;
            memcpy(m->vals + dst * m->val_size, val, m->val_size);
            m->len++;
            return;
        }
        if (m->states[idx] == 1 && beru_map_key_eq_str(((beru_str *)m->keys)[idx], key)) {
            if (m->drop) m->drop(m->vals + idx * m->val_size);
            memcpy(m->vals + idx * m->val_size, val, m->val_size);
            beru_str_release(key); /* the map keeps the key it has */
            return;
        }
        if (m->states[idx] == 2 && first_tomb == m->cap) {
            first_tomb = idx;
        }
        idx = (idx + 1) & mask;
    }
}

bool beru_map_get_int(const BeruMap *m, beru_int key, void *out_val) {
    if (!m || m->cap == 0 || m->len == 0) return false;
    size_t mask = m->cap - 1;
    size_t idx = (size_t)(beru_hash_int(m->seed, key) & mask);
    for (;;) {
        if (m->states[idx] == 0) return false;
        if (m->states[idx] == 1 && ((beru_int *)m->keys)[idx] == key) {
            if (out_val) memcpy(out_val, m->vals + idx * m->val_size, m->val_size);
            return true;
        }
        idx = (idx + 1) & mask;
    }
}

bool beru_map_get_str(const BeruMap *m, beru_str key, void *out_val) {
    if (!m || m->cap == 0 || m->len == 0) return false;
    if (!key) key = "";
    size_t mask = m->cap - 1;
    size_t idx = (size_t)(beru_hash_str(m->seed, key) & mask);
    for (;;) {
        if (m->states[idx] == 0) return false;
        if (m->states[idx] == 1 && beru_map_key_eq_str(((beru_str *)m->keys)[idx], key)) {
            if (out_val) memcpy(out_val, m->vals + idx * m->val_size, m->val_size);
            return true;
        }
        idx = (idx + 1) & mask;
    }
}

bool beru_map_has_int(const BeruMap *m, beru_int key) {
    return beru_map_get_int(m, key, NULL);
}

bool beru_map_has_str(const BeruMap *m, beru_str key) {
    return beru_map_get_str(m, key, NULL);
}

bool beru_map_del_int(BeruMap *m, beru_int key) {
    if (!m || m->cap == 0 || m->len == 0) return false;
    size_t mask = m->cap - 1;
    size_t idx = (size_t)(beru_hash_int(m->seed, key) & mask);
    for (;;) {
        if (m->states[idx] == 0) return false;
        if (m->states[idx] == 1 && ((beru_int *)m->keys)[idx] == key) {
            if (m->drop) m->drop(m->vals + idx * m->val_size);
            m->states[idx] = 2;
            m->len--;
            return true;
        }
        idx = (idx + 1) & mask;
    }
}

bool beru_map_del_str(BeruMap *m, beru_str key) {
    if (!m || m->cap == 0 || m->len == 0) return false;
    if (!key) key = "";
    size_t mask = m->cap - 1;
    size_t idx = (size_t)(beru_hash_str(m->seed, key) & mask);
    for (;;) {
        if (m->states[idx] == 0) return false;
        if (m->states[idx] == 1 && beru_map_key_eq_str(((beru_str *)m->keys)[idx], key)) {
            if (m->drop) m->drop(m->vals + idx * m->val_size);
            beru_drop_str(&((beru_str *)m->keys)[idx]);
            m->states[idx] = 2;
            m->len--;
            return true;
        }
        idx = (idx + 1) & mask;
    }
}

void beru_map_free(BeruMap *m) {
    if (!m) return;
    for (size_t i = 0; i < m->cap; i++) {
        if (m->states[i] != 1) continue;
        if (m->drop) m->drop(m->vals + i * m->val_size);
        if (m->key_kind == BERU_KEY_STR) beru_str_release(((beru_str *)m->keys)[i]);
    }
    free(m->states);
    free(m->keys);
    free(m->vals);
    m->states = NULL;
    m->keys = NULL;
    m->vals = NULL;
    m->cap = 0;
    m->len = 0;
    m->used = 0;
}

/* Thread-safe bounded pipe */

/* Tasks, see "Task spawning". Lock order: a pipe's lock, then this one. */
static pthread_mutex_t g_tasks_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_task_ready = PTHREAD_COND_INITIALIZER;
static pthread_cond_t g_tasks_changed = PTHREAD_COND_INITIALIZER;
static struct BeruTask *g_tasks_head = NULL;    /* handed over, not started yet */
static size_t g_unfinished_tasks = 0;
static size_t g_live_threads = 0;
static size_t g_idle_threads = 0;       /* waiting, with no task handed over */
static bool g_tasks_stopping = false;
static bool g_main_finished = false;    /* 'main' has returned and waits for the tasks */

struct BeruPipe {
    pthread_mutex_t mu;
    pthread_cond_t not_empty;
    pthread_cond_t not_full;
    unsigned char *buf;
    size_t elem_size;
    size_t cap;
    size_t head;
    size_t tail;
    size_t count;
    size_t refs;
    bool closed;
    beru_drop_fn drop;
};

/* A task that is waiting on a pipe, for a value or for room. */
typedef struct BeruWaiter {
    const BeruPipe *pipe;
    bool for_value;
    struct BeruWaiter *next;
    struct BeruWaiter *previous;
} BeruWaiter;

static BeruWaiter *g_waiters = NULL;
static size_t g_waiter_count = 0;

static bool beru_pipe_must_wait(const BeruPipe *p, bool for_value) {
    return !p->closed && p->count == (for_value ? 0 : p->cap);
}

/* Stops the program if every task waits on a pipe, because then nothing can
 * wake them. A task leaves the list before it touches a pipe again, so while
 * all of them are on it no pipe changes and reading them is safe. One that was
 * just woken is still on the list, but no longer has to wait. Needs g_tasks_mu. */
static void beru_stop_if_stuck(void) {
    size_t running = g_unfinished_tasks + (g_main_finished ? 0 : 1);
    if (g_waiter_count == 0 || g_waiter_count < running) return;
    for (const BeruWaiter *waiter = g_waiters; waiter; waiter = waiter->next) {
        if (!beru_pipe_must_wait(waiter->pipe, waiter->for_value)) return;
    }
    beru_fatal("stuck: every task is waiting on a pipe, and none can go on");
}

/* Waits until there is a value, or room. Needs the pipe's lock. */
static void beru_pipe_wait(BeruPipe *p, bool for_value) {
    if (!beru_pipe_must_wait(p, for_value)) return;
    BeruWaiter waiter = { .pipe = p, .for_value = for_value };
    pthread_mutex_lock(&g_tasks_mu);
    waiter.next = g_waiters;
    if (g_waiters) g_waiters->previous = &waiter;
    g_waiters = &waiter;
    g_waiter_count++;
    beru_stop_if_stuck();
    pthread_mutex_unlock(&g_tasks_mu);

    while (beru_pipe_must_wait(p, for_value)) {
        pthread_cond_wait(for_value ? &p->not_empty : &p->not_full, &p->mu);
    }

    pthread_mutex_lock(&g_tasks_mu);
    if (waiter.previous) waiter.previous->next = waiter.next;
    else g_waiters = waiter.next;
    if (waiter.next) waiter.next->previous = waiter.previous;
    g_waiter_count--;
    pthread_mutex_unlock(&g_tasks_mu);
}

BeruPipe *beru_pipe_new(size_t elem_size, size_t capacity) {
    if (elem_size == 0) beru_fatal("pipe element size cannot be zero");
    if (capacity == 0) capacity = 16;
    if (elem_size > SIZE_MAX / capacity) beru_fatal("pipe buffer size overflow");

    BeruPipe *p = calloc(1, sizeof(BeruPipe));
    if (!p) beru_fatal("out of memory");
    p->buf = calloc(capacity, elem_size);
    if (!p->buf) {
        free(p);
        beru_fatal("out of memory");
    }

    bool mu_ok = (pthread_mutex_init(&p->mu, NULL) == 0);
    bool ne_ok = mu_ok && (pthread_cond_init(&p->not_empty, NULL) == 0);
    bool nf_ok = ne_ok && (pthread_cond_init(&p->not_full, NULL) == 0);
    if (!nf_ok) {
        if (ne_ok) pthread_cond_destroy(&p->not_empty);
        if (mu_ok) pthread_mutex_destroy(&p->mu);
        free(p->buf);
        free(p);
        beru_fatal("failed to initialize pipe primitives");
    }

    p->elem_size = elem_size;
    p->cap = capacity;
    p->refs = 1;
    p->closed = false;
    return p;
}

BeruPipe *beru_pipe_owning(BeruPipe *p, beru_drop_fn drop) {
    p->drop = drop;
    return p;
}

BeruPipe *beru_pipe_retain(BeruPipe *p) {
    if (!p) return NULL;
    pthread_mutex_lock(&p->mu);
    p->refs++;
    pthread_mutex_unlock(&p->mu);
    return p;
}

void beru_pipe_release(BeruPipe *p) {
    if (!p) return;
    pthread_mutex_lock(&p->mu);
    bool destroy = false;
    if (p->refs > 0) {
        p->refs--;
        destroy = (p->refs == 0);
    }
    pthread_mutex_unlock(&p->mu);

    if (destroy) {
        pthread_cond_destroy(&p->not_empty);
        pthread_cond_destroy(&p->not_full);
        pthread_mutex_destroy(&p->mu);
        for (size_t i = 0; p->drop && i < p->count; i++) {
            p->drop(p->buf + ((p->head + i) % p->cap) * p->elem_size);
        }
        free(p->buf);
        free(p);
    }
}

void beru_pipe_send(BeruPipe *p, const void *elem) {
    if (!p) beru_fatal("cannot send: the pipe is closed");
    pthread_mutex_lock(&p->mu);
    beru_pipe_wait(p, false);
    if (p->closed) {
        pthread_mutex_unlock(&p->mu);
        beru_fatal("cannot send: the pipe is closed");
    }
    memcpy(p->buf + (p->tail * p->elem_size), elem, p->elem_size);
    p->tail = (p->tail + 1) % p->cap;
    p->count++;
    pthread_cond_signal(&p->not_empty);
    pthread_mutex_unlock(&p->mu);
}

bool beru_pipe_take(BeruPipe *p, void *out_elem) {
    if (!p || !out_elem) return false;
    pthread_mutex_lock(&p->mu);
    beru_pipe_wait(p, true);
    if (p->count == 0 && p->closed) {
        pthread_mutex_unlock(&p->mu);
        return false;
    }
    memcpy(out_elem, p->buf + (p->head * p->elem_size), p->elem_size);
    p->head = (p->head + 1) % p->cap;
    p->count--;
    pthread_cond_signal(&p->not_full);
    pthread_mutex_unlock(&p->mu);
    return true;
}

void beru_pipe_close(BeruPipe *p) {
    if (!p) return;
    pthread_mutex_lock(&p->mu);
    p->closed = true;
    pthread_cond_broadcast(&p->not_empty);
    pthread_cond_broadcast(&p->not_full);
    pthread_mutex_unlock(&p->mu);
}

/* Task spawning */

/* Each task runs on its own thread. A thread that finishes its task waits for
 * the next one, so short tasks reuse a few threads. A task is only handed to a
 * thread that is already waiting, so tasks that wait for each other cannot
 * block the ones behind them. */

#define BERU_MAX_IDLE_THREADS 64u

typedef struct BeruTask {
    beru_task_fn fn;
    void *arg;
    struct BeruTask *next;
} BeruTask;

static void *beru_task_thread(void *raw) {
    BeruTask *task = raw;
    pthread_detach(pthread_self());
#ifdef __linux__
    unsigned char signal_stack[BERU_SIGNAL_STACK_SIZE];
    stack_t previous_signal_stack;
    beru_watch_stack(signal_stack, &previous_signal_stack);
#endif
    while (task) {
        task->fn(task->arg);
        free(task);
        task = NULL;

        pthread_mutex_lock(&g_tasks_mu);
        g_unfinished_tasks--;
        if (g_unfinished_tasks == 0) pthread_cond_signal(&g_tasks_changed);
        beru_stop_if_stuck();
        if (!g_tasks_stopping && g_idle_threads < BERU_MAX_IDLE_THREADS) {
            g_idle_threads++;
            while (!g_tasks_head && !g_tasks_stopping) {
                pthread_cond_wait(&g_task_ready, &g_tasks_mu);
            }
            task = g_tasks_head; /* beru_spawn already lowered the idle count */
            if (task) g_tasks_head = task->next;
        }
        if (!task) {
            beru_temps_free();
            g_live_threads--;
            if (g_live_threads == 0) pthread_cond_signal(&g_tasks_changed);
        }
        pthread_mutex_unlock(&g_tasks_mu);
    }
#ifdef __linux__
    sigaltstack(&previous_signal_stack, NULL); /* ours ends with this function */
#endif
    return NULL;
}

/* Room for the values a task starts with. The task frees it. */
void *beru_task_inputs(size_t size) {
    void *inputs = calloc(1, size);
    if (!inputs) beru_fatal("out of memory");
    return inputs;
}

void beru_spawn(beru_task_fn fn, void *arg) {
    if (!fn) beru_fatal("spawn called with null function");
    BeruTask *task = malloc(sizeof(BeruTask));
    if (!task) beru_fatal("out of memory");
    task->fn = fn;
    task->arg = arg;
    task->next = NULL;

    pthread_mutex_lock(&g_tasks_mu);
    g_unfinished_tasks++;
    if (g_idle_threads > 0) {
        g_idle_threads--;
        task->next = g_tasks_head;
        g_tasks_head = task;
        pthread_cond_signal(&g_task_ready);
    } else {
        pthread_t thread;
        if (pthread_create(&thread, NULL, beru_task_thread, task) != 0) {
            pthread_mutex_unlock(&g_tasks_mu);
            free(task);
            beru_fatal("failed to spawn thread");
        }
        g_live_threads++;
    }
    pthread_mutex_unlock(&g_tasks_mu);
}

/* Waits for every task, including tasks started by other tasks. */
void beru_runtime_join_all(void) {
    pthread_mutex_lock(&g_tasks_mu);
    g_main_finished = true;
    beru_stop_if_stuck();
    while (g_unfinished_tasks > 0) {
        pthread_cond_wait(&g_tasks_changed, &g_tasks_mu);
    }
    g_tasks_stopping = true;
    pthread_cond_broadcast(&g_task_ready);
    while (g_live_threads > 0) {
        pthread_cond_wait(&g_tasks_changed, &g_tasks_mu);
    }
    pthread_mutex_unlock(&g_tasks_mu);
}

/* String helpers */

_Thread_local BeruTemps beru_temps;

void beru_temps_grow(void) {
    if (beru_temps.cap > SIZE_MAX / 2u / sizeof(beru_str)) beru_fatal("too many strings in one statement");
    size_t new_cap = beru_temps.cap ? beru_temps.cap * 2u : 16u;
    beru_str *items = realloc(beru_temps.items, new_cap * sizeof(beru_str));
    if (!items) beru_fatal("out of memory");
    beru_temps.items = items;
    beru_temps.cap = new_cap;
}

void beru_temps_free(void) {
    beru_temps_release(0);
    free(beru_temps.items);
    beru_temps = (BeruTemps){0};
}

/* Makes a filled node a string that belongs to the current statement. */
static beru_str beru_str_finish(BeruStrNode *node, size_t len) {
    atomic_init(&node->users, 1);
    node->kind = BERU_STR_COUNTED;
    node->data[len] = '\0';
    return beru_str_temp(node->data);
}

beru_int beru_str_len(beru_str s) {
    return s ? (beru_int)strlen(s) : 0;
}

bool beru_str_eq(beru_str a, beru_str b) {
    if (!a) a = "";
    if (!b) b = "";
    return strcmp(a, b) == 0;
}

beru_str beru_str_concat(beru_str a, beru_str b) {
    if (!a) a = "";
    if (!b) b = "";
    size_t la = strlen(a);
    size_t lb = strlen(b);
    if (lb == SIZE_MAX || la >= SIZE_MAX - lb || la + lb + 1 > SIZE_MAX - sizeof(BeruStrNode)) {
        beru_fatal("string concatenation overflow");
    }
    BeruStrNode *node = malloc(sizeof(BeruStrNode) + la + lb + 1);
    if (!node) beru_fatal("out of memory");
    memcpy(node->data, a, la);
    memcpy(node->data + la, b, lb);
    return beru_str_finish(node, la + lb);
}

beru_str beru_int_text(beru_int value) {
    char text[24];
    snprintf(text, sizeof(text), "%lld", (long long)value);
    return beru_str_concat("", text);
}

void beru_runtime_cleanup(void) {
    beru_temps_free();
    /* Printed text is buffered, so a full disk may only show now. */
    if (fflush(stdout) != 0 || ferror(stdout)) beru_fatal("could not write the program's output");
}

/* File I/O */

static beru_str beru_str_dup_c(const char *s) {
    return beru_str_concat("", s ? s : "unknown error");
}

/* The system's text for an error. Unlike strerror, safe to call from any task. */
static beru_str beru_str_errno(int error) {
    char text[256];
    if (strerror_r(error, text, sizeof(text)) != 0) return BERU_LIT("unknown error");
    return beru_str_dup_c(text);
}

/* A text ends at its first zero byte, so input with one would lose the rest. */
static BeruResStr beru_input_text(BeruStrNode *node, size_t len) {
    if (memchr(node->data, '\0', len)) {
        free(node);
        return (BeruResStr){ .is_err = true, .as.err = BERU_LIT("input has a zero byte, which text cannot hold") };
    }
    return (BeruResStr){ .is_err = false, .as.ok = beru_str_finish(node, len) };
}

static BeruResStr beru_read_stream_to_str(FILE *f) {
    size_t cap = 4096;
    size_t len = 0;
    BeruStrNode *node = malloc(sizeof(BeruStrNode) + cap);
    if (!node) {
        return (BeruResStr){ .is_err = true, .as.err = BERU_LIT("out of memory") };
    }
    for (;;) {
        if (len + 1 >= cap) {
            if (cap > SIZE_MAX / 2u || cap * 2u > SIZE_MAX - sizeof(BeruStrNode)) {
                free(node);
                return (BeruResStr){ .is_err = true, .as.err = BERU_LIT("file too large") };
            }
            size_t new_cap = cap * 2u;
            BeruStrNode *next_node = realloc(node, sizeof(BeruStrNode) + new_cap);
            if (!next_node) {
                free(node);
                return (BeruResStr){ .is_err = true, .as.err = BERU_LIT("out of memory") };
            }
            node = next_node;
            cap = new_cap;
        }
        size_t avail = cap - len - 1;
        size_t got = fread(node->data + len, 1, avail, f);
        len += got;
        if (got < avail) {
            if (ferror(f)) {
                free(node);
                return (BeruResStr){ .is_err = true, .as.err = BERU_LIT("read error") };
            }
            break;
        }
    }
    return beru_input_text(node, len);
}

BeruResFile beru_file_open(beru_str path, beru_str mode) {
    if (!path || !mode) {
        return (BeruResFile){ .is_err = true, .as.err = BERU_LIT("open_file: null path or mode") };
    }
    const char *cmode = NULL;
    if (strcmp(mode, "r") == 0) cmode = "rb";
    else if (strcmp(mode, "w") == 0) cmode = "wb";
    else if (strcmp(mode, "a") == 0) cmode = "ab";
    else {
        return (BeruResFile){ .is_err = true, .as.err = BERU_LIT("open_file: mode must be 'r', 'w', or 'a'") };
    }
    FILE *fp = fopen(path, cmode);
    if (!fp) {
        return (BeruResFile){ .is_err = true, .as.err = beru_str_errno(errno) };
    }
    BeruFile out = { .fp = fp };
    return (BeruResFile){ .is_err = false, .as.ok = out };
}

BeruResStr beru_file_read_line(BeruFile *f) {
    if (!f || !f->fp) {
        return (BeruResStr){ .is_err = true, .as.err = BERU_LIT("file is closed") };
    }
    FILE *fp = (FILE *)f->fp;
    size_t cap = 256;
    size_t len = 0;
    BeruStrNode *node = malloc(sizeof(BeruStrNode) + cap);
    if (!node) {
        return (BeruResStr){ .is_err = true, .as.err = BERU_LIT("out of memory") };
    }
    int ch = 0;
    while ((ch = fgetc(fp)) != EOF) {
        if (ch == '\n') break;
        if (len + 1 >= cap) {
            if (cap > SIZE_MAX / 2u || cap * 2u > SIZE_MAX - sizeof(BeruStrNode)) {
                free(node);
                return (BeruResStr){ .is_err = true, .as.err = BERU_LIT("line too long") };
            }
            size_t new_cap = cap * 2u;
            BeruStrNode *next_node = realloc(node, sizeof(BeruStrNode) + new_cap);
            if (!next_node) {
                free(node);
                return (BeruResStr){ .is_err = true, .as.err = BERU_LIT("out of memory") };
            }
            node = next_node;
            cap = new_cap;
        }
        node->data[len++] = (char)ch;
    }
    if (len == 0 && ch == EOF) {
        free(node);
        if (ferror(fp)) {
            return (BeruResStr){ .is_err = true, .as.err = BERU_LIT("read error") };
        }
        return (BeruResStr){ .is_err = true, .as.err = BERU_LIT("eof") };
    }
    if (len > 0 && node->data[len - 1] == '\r') {
        len--;
    }
    return beru_input_text(node, len);
}

BeruResStr beru_file_read_all(BeruFile *f) {
    if (!f || !f->fp) {
        return (BeruResStr){ .is_err = true, .as.err = BERU_LIT("file is closed") };
    }
    return beru_read_stream_to_str((FILE *)f->fp);
}

bool beru_file_write_handle(BeruFile *f, beru_str text) {
    if (!f || !f->fp || f->write_failed) return false;
    if (!text) text = "";
    size_t n = strlen(text);
    if (n == 0) return true;
    if (fwrite(text, 1, n, (FILE *)f->fp) == n) return true;
    f->write_failed = true;
    return false;
}

void beru_file_close(BeruFile *f) {
    if (!f || !f->fp) return;
    FILE *fp = (FILE *)f->fp;
    bool reported = f->write_failed;
    f->fp = NULL;
    f->write_failed = false;
    /* A failed read was reported by the read itself; only lost text matters here. */
    bool can_write = (fcntl(fileno(fp), F_GETFL) & O_ACCMODE) != O_RDONLY;
    bool failed = ferror(fp) != 0;
    if (fclose(fp) != 0) failed = true;
    /* Written text is buffered, so a full disk may only show now. */
    if (can_write && failed && !reported) beru_fatal("could not write everything to a file");
}

beru_str beru_file_read(beru_str path) {
    if (!path) beru_fatal("read_file: null path");
    FILE *f = fopen(path, "rb");
    if (!f) beru_fatal("read_file: failed to open file");
    BeruResStr r = beru_read_stream_to_str(f);
    fclose(f);
    if (r.is_err) beru_fatal(r.as.err);
    return r.as.ok;
}

static bool beru_file_put(beru_str path, beru_str text, const char *mode) {
    if (!path) return false;
    if (!text) text = "";
    FILE *f = fopen(path, mode);
    if (!f) return false;
    size_t n = strlen(text);
    bool ok = (n == 0) || (fwrite(text, 1, n, f) == n);
    if (fclose(f) != 0) ok = false;
    return ok;
}

bool beru_file_write(beru_str path, beru_str text) {
    return beru_file_put(path, text, "wb");
}

bool beru_file_append(beru_str path, beru_str text) {
    return beru_file_put(path, text, "ab");
}

bool beru_file_exists(beru_str path) {
    if (!path) return false;
    return access(path, F_OK) == 0;
}

bool beru_file_remove(beru_str path) {
    if (!path) return false;
    return remove(path) == 0;
}

/* TCP sockets (sock) */

#define BERU_SOCK_TIMEOUT_SECS 5

static void beru_sock_set_timeouts(int fd) {
    struct timeval tv;
    tv.tv_sec = BERU_SOCK_TIMEOUT_SECS;
    tv.tv_usec = 0;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

BeruResSock beru_tcp_listen(beru_str host, beru_int port) {
    if (!host) host = "127.0.0.1";
    if (port < 1 || port > 65535) {
        return (BeruResSock){ .is_err = true, .as.err = BERU_LIT("tcp_listen: port must be 1..65535") };
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return (BeruResSock){ .is_err = true, .as.err = beru_str_errno(errno) };
    }
    int yes = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        close(fd);
        return (BeruResSock){ .is_err = true, .as.err = BERU_LIT("tcp_listen: invalid IPv4 host") };
    }
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        beru_str msg = beru_str_errno(errno);
        close(fd);
        return (BeruResSock){ .is_err = true, .as.err = msg };
    }
    if (listen(fd, 64) != 0) {
        beru_str msg = beru_str_errno(errno);
        close(fd);
        return (BeruResSock){ .is_err = true, .as.err = msg };
    }
    BeruSock out = { .fd = fd };
    return (BeruResSock){ .is_err = false, .as.ok = out };
}

/* A connect that a signal interrupts goes on by itself: wait for its result. */
static bool beru_sock_connect(int fd, const struct sockaddr_in *addr) {
    if (connect(fd, (const struct sockaddr *)addr, sizeof(*addr)) == 0) return true;
    if (errno != EINTR) return false;
    struct pollfd ready = { .fd = fd, .events = POLLOUT };
    int count;
    do {
        count = poll(&ready, 1, BERU_SOCK_TIMEOUT_SECS * 1000);
    } while (count < 0 && errno == EINTR);
    if (count < 0) return false;
    if (count == 0) {
        errno = ETIMEDOUT;
        return false;
    }
    int error = 0;
    socklen_t length = sizeof(error);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) != 0) return false;
    errno = error;
    return error == 0;
}

BeruResSock beru_tcp_connect(beru_str host, beru_int port) {
    if (!host) host = "127.0.0.1";
    if (port < 1 || port > 65535) {
        return (BeruResSock){ .is_err = true, .as.err = BERU_LIT("tcp_connect: port must be 1..65535") };
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return (BeruResSock){ .is_err = true, .as.err = beru_str_errno(errno) };
    }
    beru_sock_set_timeouts(fd);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        close(fd);
        return (BeruResSock){ .is_err = true, .as.err = BERU_LIT("tcp_connect: invalid IPv4 host") };
    }
    if (!beru_sock_connect(fd, &addr)) {
        beru_str msg = beru_str_errno(errno);
        close(fd);
        return (BeruResSock){ .is_err = true, .as.err = msg };
    }
    BeruSock out = { .fd = fd };
    return (BeruResSock){ .is_err = false, .as.ok = out };
}

BeruResSock beru_sock_accept(BeruSock *s) {
    if (!s || s->fd < 0) {
        return (BeruResSock){ .is_err = true, .as.err = BERU_LIT("socket is closed") };
    }
    int cfd;
    do {
        cfd = accept(s->fd, NULL, NULL);
    } while (cfd < 0 && errno == EINTR);
    if (cfd < 0) {
        return (BeruResSock){ .is_err = true, .as.err = beru_str_errno(errno) };
    }
    beru_sock_set_timeouts(cfd);
    BeruSock out = { .fd = cfd };
    return (BeruResSock){ .is_err = false, .as.ok = out };
}

BeruResStr beru_sock_read(BeruSock *s, beru_int max_bytes) {
    if (!s || s->fd < 0) {
        return (BeruResStr){ .is_err = true, .as.err = BERU_LIT("socket is closed") };
    }
    if (max_bytes < 1 || max_bytes > 65536) {
        return (BeruResStr){ .is_err = true, .as.err = BERU_LIT("sock.read: max_bytes must be 1..65536") };
    }
    size_t cap = (size_t)max_bytes + 1u;
    BeruStrNode *node = malloc(sizeof(BeruStrNode) + cap);
    if (!node) {
        return (BeruResStr){ .is_err = true, .as.err = BERU_LIT("out of memory") };
    }
    ssize_t n;
    do {
        n = recv(s->fd, node->data, (size_t)max_bytes, 0);
    } while (n < 0 && errno == EINTR);
    if (n < 0) {
        int e = errno;
        free(node);
        if (e == EAGAIN || e == EWOULDBLOCK) {
            return (BeruResStr){ .is_err = true, .as.err = BERU_LIT("timeout") };
        }
        return (BeruResStr){ .is_err = true, .as.err = beru_str_errno(e) };
    }
    if (n == 0) {
        free(node);
        return (BeruResStr){ .is_err = true, .as.err = BERU_LIT("eof") };
    }
    return beru_input_text(node, (size_t)n);
}

bool beru_sock_write(BeruSock *s, beru_str text) {
    if (!s || s->fd < 0) return false;
    if (!text) text = "";
    size_t len = strlen(text);
    size_t sent = 0;
    while (sent < len) {
#ifdef MSG_NOSIGNAL
        ssize_t n = send(s->fd, text + sent, len - sent, MSG_NOSIGNAL);
#else
        ssize_t n = send(s->fd, text + sent, len - sent, 0);
#endif
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        sent += (size_t)n;
    }
    return true;
}

void beru_sock_close(BeruSock *s) {
    if (!s || s->fd < 0) return;
    close(s->fd);
    s->fd = -1;
}

void beru_arith_panic(const char *msg) {
    beru_fatal(msg ? msg : "arithmetic error");
}

/* Built-in printing */

void beru_print_int(beru_int v) {
    beru_is_printing = 1;
    printf("%lld\n", (long long)v);
    beru_is_printing = 0;
}

void beru_print_bool(bool v) {
    beru_is_printing = 1;
    printf("%s\n", v ? "true" : "false");
    beru_is_printing = 0;
}

void beru_print_str(beru_str v) {
    beru_is_printing = 1;
    printf("%s\n", v ? v : "");
    beru_is_printing = 0;
}
