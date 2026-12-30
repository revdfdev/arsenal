#define _XOPEN_SOURCE 700 /* POSIX 2008 and signal stacks */

#include "arsenal_rt.h"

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

/* --- Running out of stack --- */

/* Calls inside each other use up the stack until one touches the guard page
 * below it. The system then sends SIGSEGV, which is handled on a small stack of
 * its own. Nothing is checked per call, so normal calls cost nothing extra. */

/* The current thread is inside printf, so its output cannot be flushed. */
static _Thread_local volatile sig_atomic_t ars_is_printing = 0;

#ifdef __linux__
#define ARS_SIGNAL_STACK_SIZE (32u * 1024u)
#define ARS_GUARD_REACH (64u * 1024u) /* how far from the end of the stack counts as running out */

/* Hidden by _XOPEN_SOURCE. */
extern int pthread_getattr_np(pthread_t thread, pthread_attr_t *attributes);

static _Thread_local uintptr_t ars_stack_end = 0;
static struct sigaction ars_previous_segv;

static void ars_on_segv(int signal_number, siginfo_t *info, void *context) {
    (void)signal_number;
    (void)context;
    uintptr_t address = (uintptr_t)info->si_addr;
    if (ars_stack_end == 0 || address > ars_stack_end + ARS_GUARD_REACH ||
        address < ars_stack_end - ARS_GUARD_REACH) {
        /* Something else: let it happen again without this handler. */
        sigaction(SIGSEGV, &ars_previous_segv, NULL);
        return;
    }
    if (!ars_is_printing) fflush(stdout);
    static const char message[] = "arsenal runtime error: out of stack: too many calls inside each other\n";
    ssize_t written = write(STDERR_FILENO, message, sizeof(message) - 1);
    (void)written;
    _exit(1);
}

/* Each thread needs its own signal stack. 'previous' gets the one it had. */
static void ars_watch_stack(void *signal_stack, stack_t *previous) {
    pthread_attr_t attributes;
    void *lowest = NULL;
    size_t size = 0;
    sigaltstack(NULL, previous);
    if (pthread_getattr_np(pthread_self(), &attributes) != 0) return;
    if (pthread_attr_getstack(&attributes, &lowest, &size) == 0) ars_stack_end = (uintptr_t)lowest;
    pthread_attr_destroy(&attributes);
    stack_t stack = { .ss_sp = signal_stack, .ss_size = ARS_SIGNAL_STACK_SIZE };
    sigaltstack(&stack, NULL);
}

__attribute__((constructor)) static void ars_watch_main_stack(void) {
    static unsigned char signal_stack[ARS_SIGNAL_STACK_SIZE];
    stack_t previous;
    ars_watch_stack(signal_stack, &previous);
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = ars_on_segv;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &action, &ars_previous_segv);
}
#endif

/* --- Arena allocator --- */

#define ARS_DEFAULT_BLOCK_SIZE (64u * 1024u)

struct ArsArenaBlock {
    struct ArsArenaBlock *next;
    size_t cap;
    size_t used;
    unsigned char data[];
};

static size_t ars_align_up(size_t val, size_t align) {
    if (align <= 1) return val;
    size_t rem = val % align;
    if (rem == 0) return val;
    size_t add = align - rem;
    if (val > SIZE_MAX - add) return SIZE_MAX;
    return val + add;
}

_Noreturn static void ars_fatal(const char *msg) {
    fprintf(stderr, "arsenal runtime error: %s\n", msg);
    exit(1);
}

size_t ars_size(ars_int size) {
    if (size < 0) ars_fatal("a list or pipe size cannot be negative");
    return (size_t)size;
}

void ars_main_failed(ars_str message) {
    fprintf(stderr, "error: %s\n", message);
}

static ArsArenaBlock *ars_block_new(size_t cap) {
    if (cap > SIZE_MAX - sizeof(ArsArenaBlock)) {
        ars_fatal("arena block size overflow");
    }
    ArsArenaBlock *b = malloc(sizeof(ArsArenaBlock) + cap);
    if (!b) ars_fatal("out of memory");
    b->next = NULL;
    b->cap = cap;
    b->used = 0;
    return b;
}

ArsArena ars_arena_new(size_t block_size) {
    ArsArena a;
    a.head = NULL;
    a.default_block_size = block_size > 0 ? block_size : ARS_DEFAULT_BLOCK_SIZE;
    return a;
}

void *ars_arena_alloc(ArsArena *a, size_t size, size_t align) {
    if (!a) ars_fatal("null arena");
    if (size == 0) size = 1;
    if (align == 0) align = sizeof(void *);

    if (a->head) {
        size_t offset = ars_align_up(a->head->used, align);
        if (offset != SIZE_MAX && size <= a->head->cap && offset <= a->head->cap - size) {
            void *ptr = a->head->data + offset;
            memset(ptr, 0, size);
            a->head->used = offset + size;
            return ptr;
        }
    }

    size_t cap = a->default_block_size;
    if (size > SIZE_MAX - align) ars_fatal("arena allocation overflow");
    size_t needed = size + align;
    if (needed > cap) cap = needed;

    ArsArenaBlock *b = ars_block_new(cap);
    b->next = a->head;
    a->head = b;

    size_t offset = ars_align_up(0, align);
    void *ptr = b->data + offset;
    memset(ptr, 0, size);
    b->used = offset + size;
    return ptr;
}

void ars_arena_free(ArsArena *a) {
    if (!a) return;
    ArsArenaBlock *b = a->head;
    while (b) {
        ArsArenaBlock *next = b->next;
        free(b);
        b = next;
    }
    a->head = NULL;
}

/* --- Generational slot pool --- */

#define ARS_DEFAULT_GEN_SLOTS 64u

/* Threads share the pools, so taking and returning a slot is locked. */
static pthread_mutex_t g_gen_mu = PTHREAD_MUTEX_INITIALIZER;

struct ArsGenSlab {
    struct ArsGenSlab *next;
    size_t count;
};

static size_t ars_gen_stride(size_t slot_size) {
    size_t align = _Alignof(max_align_t);
    size_t header = ars_align_up(sizeof(ArsGenSlot), align);
    if (header == SIZE_MAX || slot_size > SIZE_MAX - header) {
        ars_fatal("gen pool slot size overflow");
    }
    size_t stride = ars_align_up(header + slot_size, align);
    if (stride == SIZE_MAX) {
        ars_fatal("gen pool slot stride overflow");
    }
    return stride;
}

static unsigned char *ars_gen_slot_data(ArsGenSlot *slot) {
    size_t align = _Alignof(max_align_t);
    size_t header = ars_align_up(sizeof(ArsGenSlot), align);
    return (unsigned char *)slot + header;
}

static void ars_gen_grow(ArsGenPool *pool) {
    size_t align = _Alignof(max_align_t);
    size_t slab_hdr = ars_align_up(sizeof(ArsGenSlab), align);
    size_t stride = ars_gen_stride(pool->slot_size);
    if (pool->slots_per_slab > (SIZE_MAX - slab_hdr) / stride) {
        ars_fatal("gen pool slab size overflow");
    }
    size_t total = slab_hdr + pool->slots_per_slab * stride;
    ArsGenSlab *slab = malloc(total);
    if (!slab) ars_fatal("out of memory");
    slab->next = pool->slabs;
    slab->count = pool->slots_per_slab;
    pool->slabs = slab;

    unsigned char *base = (unsigned char *)slab + slab_hdr;
    for (size_t i = pool->slots_per_slab; i > 0; i--) {
        ArsGenSlot *slot = (ArsGenSlot *)(base + (i - 1) * stride);
        slot->gen = 0;
        slot->next_free = pool->free_head;
        pool->free_head = slot;
    }
}

ArsGenPool ars_gen_pool_new(size_t slot_size, size_t slots_per_slab) {
    if (slot_size == 0) {
        ars_fatal("gen pool slot size must be greater than zero");
    }
    ArsGenPool pool;
    pool.slabs = NULL;
    pool.free_head = NULL;
    pool.slot_size = slot_size;
    pool.slots_per_slab = slots_per_slab ? slots_per_slab : ARS_DEFAULT_GEN_SLOTS;
    return pool;
}

void ars_gen_pool_free(ArsGenPool *pool) {
    if (!pool) return;
    ArsGenSlab *s = pool->slabs;
    while (s) {
        ArsGenSlab *next = s->next;
        free(s);
        s = next;
    }
    pool->slabs = NULL;
    pool->free_head = NULL;
}

ArsGenRef ars_gen_alloc(ArsGenPool *pool) {
    if (!pool) ars_fatal("null gen pool");
    pthread_mutex_lock(&g_gen_mu);
    if (!pool->free_head) {
        ars_gen_grow(pool);
    }
    ArsGenSlot *slot = pool->free_head;
    pool->free_head = slot->next_free;
    slot->next_free = NULL;

    if (slot->gen >= UINT64_MAX - 1) {
        ars_fatal("generation counter exhausted");
    }
    slot->gen += 1; /* odd = alive */
    memset(ars_gen_slot_data(slot), 0, pool->slot_size);

    ArsGenRef ref;
    ref.slot = slot;
    ref.gen = slot->gen;
    pthread_mutex_unlock(&g_gen_mu);
    return ref;
}

void ars_gen_stale_panic(void) {
    ars_fatal("use after free: stale reference");
}

void ars_gen_free(ArsGenPool *pool, ArsGenRef ref) {
    if (!pool) ars_fatal("null gen pool");
    pthread_mutex_lock(&g_gen_mu);
    if (!ref.slot || (ref.gen & 1u) == 0 || ref.slot->gen != ref.gen) {
        ars_fatal("double free or stale reference");
    }
    ref.slot->gen += 1; /* even = freed */
    ref.slot->next_free = pool->free_head;
    pool->free_head = ref.slot;
    pthread_mutex_unlock(&g_gen_mu);
}

/* --- Bounds-checked dynamic list ([]T) --- */

ArsList ars_list_new(size_t elem_size, size_t init_cap) {
    if (elem_size == 0) {
        ars_fatal("list elem_size must be greater than zero");
    }
    ArsList l;
    l.data = NULL;
    l.len = 0;
    l.cap = 0;
    l.elem_size = elem_size;
    l.drop = NULL;
    if (init_cap > 0) {
        if (init_cap > SIZE_MAX / elem_size) {
            ars_fatal("list allocation overflow");
        }
        l.data = malloc(init_cap * elem_size);
        if (!l.data) ars_fatal("out of memory");
        l.cap = init_cap;
    }
    return l;
}

void ars_list_push(ArsList *l, const void *elem) {
    if (!l || !elem) ars_fatal("null list push");
    if (l->len == l->cap) {
        size_t new_cap = l->cap ? l->cap : 8u;
        if (l->cap) {
            if (l->cap > SIZE_MAX / 2u) ars_fatal("list capacity overflow");
            new_cap = l->cap * 2u;
        }
        if (new_cap > SIZE_MAX / l->elem_size) ars_fatal("list allocation overflow");
        unsigned char *nb = realloc(l->data, new_cap * l->elem_size);
        if (!nb) ars_fatal("out of memory");
        l->data = nb;
        l->cap = new_cap;
    }
    memcpy(l->data + l->len * l->elem_size, elem, l->elem_size);
    l->len++;
}

void ars_list_oob_panic(void) {
    ars_fatal("index out of bounds");
}

void ars_list_free(ArsList *l) {
    if (!l) return;
    if (l->drop) {
        for (size_t i = 0; i < l->len; i++) l->drop(l->data + i * l->elem_size);
    }
    free(l->data);
    l->data = NULL;
    l->len = 0;
    l->cap = 0;
}

/* --- Open-addressing hash map (map[K]V) --- */

static uint64_t ars_random_seed(void) {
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

static uint64_t ars_hash_int(uint64_t seed, ars_int k) {
    uint64_t x = (uint64_t)k ^ seed;
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31);
}

static uint64_t ars_hash_str(uint64_t seed, ars_str s) {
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

static bool ars_map_key_eq_str(ars_str a, ars_str b) {
    if (!a) a = "";
    if (!b) b = "";
    return strcmp(a, b) == 0;
}

static void ars_map_rehash(ArsMap *m, size_t new_cap) {
    if (new_cap == 0 || new_cap > SIZE_MAX / m->val_size) {
        ars_fatal("map allocation overflow");
    }
    size_t key_sz = (m->key_kind == ARS_KEY_INT) ? sizeof(ars_int) : sizeof(ars_str);
    if (new_cap > SIZE_MAX / key_sz) {
        ars_fatal("map key allocation overflow");
    }
    unsigned char *nstates = calloc(new_cap, 1);
    void *nkeys = calloc(new_cap, key_sz);
    unsigned char *nvals = calloc(new_cap, m->val_size);
    if (!nstates || !nkeys || !nvals) {
        free(nstates);
        free(nkeys);
        free(nvals);
        ars_fatal("out of memory");
    }

    size_t mask = new_cap - 1;
    for (size_t i = 0; i < m->cap; i++) {
        if (m->states[i] != 1) continue;
        uint64_t h = (m->key_kind == ARS_KEY_INT)
                         ? ars_hash_int(m->seed, ((ars_int *)m->keys)[i])
                         : ars_hash_str(m->seed, ((ars_str *)m->keys)[i]);
        size_t idx = (size_t)(h & mask);
        while (nstates[idx] == 1) {
            idx = (idx + 1) & mask;
        }
        nstates[idx] = 1;
        if (m->key_kind == ARS_KEY_INT) {
            ((ars_int *)nkeys)[idx] = ((ars_int *)m->keys)[i];
        } else {
            ((ars_str *)nkeys)[idx] = ((ars_str *)m->keys)[i];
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

static void ars_map_maybe_grow(ArsMap *m) {
    if (m->cap == 0) {
        ars_map_rehash(m, 16u);
        return;
    }
    if (m->used == SIZE_MAX || m->used + 1u > SIZE_MAX / 10u || m->cap > SIZE_MAX / 10u) {
        ars_fatal("map capacity overflow");
    }
    if ((m->used + 1u) * 10u >= m->cap * 7u) {
        size_t target = m->cap;
        if (m->len > SIZE_MAX / 2u || m->len * 2u >= m->cap) {
            if (m->cap > SIZE_MAX / 2u) ars_fatal("map capacity overflow");
            target = m->cap * 2u;
        }
        ars_map_rehash(m, target);
    }
}

ArsMap ars_map_new(int key_kind, size_t val_size) {
    if (val_size == 0) ars_fatal("map val_size must be greater than zero");
    if (key_kind != ARS_KEY_INT && key_kind != ARS_KEY_STR) {
        ars_fatal("map key kind must be int or str");
    }
    ArsMap m;
    memset(&m, 0, sizeof(m));
    m.key_kind = key_kind;
    m.val_size = val_size;
    m.seed = ars_random_seed();
    return m;
}

void ars_map_set_int(ArsMap *m, ars_int key, const void *val) {
    if (!m || !val) ars_fatal("null map set");
    ars_map_maybe_grow(m);
    size_t mask = m->cap - 1;
    size_t idx = (size_t)(ars_hash_int(m->seed, key) & mask);
    size_t first_tomb = m->cap;
    for (;;) {
        if (m->states[idx] == 0) {
            size_t dst = (first_tomb < m->cap) ? first_tomb : idx;
            if (m->states[dst] == 0) m->used++;
            m->states[dst] = 1;
            ((ars_int *)m->keys)[dst] = key;
            memcpy(m->vals + dst * m->val_size, val, m->val_size);
            m->len++;
            return;
        }
        if (m->states[idx] == 1 && ((ars_int *)m->keys)[idx] == key) {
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
void ars_map_set_str(ArsMap *m, ars_str key, const void *val) {
    if (!m || !val) ars_fatal("null map set");
    if (!key) key = ARS_LIT("");
    ars_map_maybe_grow(m);
    size_t mask = m->cap - 1;
    size_t idx = (size_t)(ars_hash_str(m->seed, key) & mask);
    size_t first_tomb = m->cap;
    for (;;) {
        if (m->states[idx] == 0) {
            size_t dst = (first_tomb < m->cap) ? first_tomb : idx;
            if (m->states[dst] == 0) m->used++;
            m->states[dst] = 1;
            ((ars_str *)m->keys)[dst] = key;
            memcpy(m->vals + dst * m->val_size, val, m->val_size);
            m->len++;
            return;
        }
        if (m->states[idx] == 1 && ars_map_key_eq_str(((ars_str *)m->keys)[idx], key)) {
            if (m->drop) m->drop(m->vals + idx * m->val_size);
            memcpy(m->vals + idx * m->val_size, val, m->val_size);
            ars_str_release(key); /* the map keeps the key it has */
            return;
        }
        if (m->states[idx] == 2 && first_tomb == m->cap) {
            first_tomb = idx;
        }
        idx = (idx + 1) & mask;
    }
}

bool ars_map_get_int(const ArsMap *m, ars_int key, void *out_val) {
    if (!m || m->cap == 0 || m->len == 0) return false;
    size_t mask = m->cap - 1;
    size_t idx = (size_t)(ars_hash_int(m->seed, key) & mask);
    for (;;) {
        if (m->states[idx] == 0) return false;
        if (m->states[idx] == 1 && ((ars_int *)m->keys)[idx] == key) {
            if (out_val) memcpy(out_val, m->vals + idx * m->val_size, m->val_size);
            return true;
        }
        idx = (idx + 1) & mask;
    }
}

bool ars_map_get_str(const ArsMap *m, ars_str key, void *out_val) {
    if (!m || m->cap == 0 || m->len == 0) return false;
    if (!key) key = "";
    size_t mask = m->cap - 1;
    size_t idx = (size_t)(ars_hash_str(m->seed, key) & mask);
    for (;;) {
        if (m->states[idx] == 0) return false;
        if (m->states[idx] == 1 && ars_map_key_eq_str(((ars_str *)m->keys)[idx], key)) {
            if (out_val) memcpy(out_val, m->vals + idx * m->val_size, m->val_size);
            return true;
        }
        idx = (idx + 1) & mask;
    }
}

bool ars_map_has_int(const ArsMap *m, ars_int key) {
    return ars_map_get_int(m, key, NULL);
}

bool ars_map_has_str(const ArsMap *m, ars_str key) {
    return ars_map_get_str(m, key, NULL);
}

bool ars_map_del_int(ArsMap *m, ars_int key) {
    if (!m || m->cap == 0 || m->len == 0) return false;
    size_t mask = m->cap - 1;
    size_t idx = (size_t)(ars_hash_int(m->seed, key) & mask);
    for (;;) {
        if (m->states[idx] == 0) return false;
        if (m->states[idx] == 1 && ((ars_int *)m->keys)[idx] == key) {
            if (m->drop) m->drop(m->vals + idx * m->val_size);
            m->states[idx] = 2;
            m->len--;
            return true;
        }
        idx = (idx + 1) & mask;
    }
}

bool ars_map_del_str(ArsMap *m, ars_str key) {
    if (!m || m->cap == 0 || m->len == 0) return false;
    if (!key) key = "";
    size_t mask = m->cap - 1;
    size_t idx = (size_t)(ars_hash_str(m->seed, key) & mask);
    for (;;) {
        if (m->states[idx] == 0) return false;
        if (m->states[idx] == 1 && ars_map_key_eq_str(((ars_str *)m->keys)[idx], key)) {
            if (m->drop) m->drop(m->vals + idx * m->val_size);
            ars_drop_str(&((ars_str *)m->keys)[idx]);
            m->states[idx] = 2;
            m->len--;
            return true;
        }
        idx = (idx + 1) & mask;
    }
}

void ars_map_free(ArsMap *m) {
    if (!m) return;
    for (size_t i = 0; i < m->cap; i++) {
        if (m->states[i] != 1) continue;
        if (m->drop) m->drop(m->vals + i * m->val_size);
        if (m->key_kind == ARS_KEY_STR) ars_str_release(((ars_str *)m->keys)[i]);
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

/* --- Thread-safe bounded pipe --- */

/* Tasks, see "Task spawning". Lock order: a pipe's lock, then this one. */
static pthread_mutex_t g_tasks_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_task_ready = PTHREAD_COND_INITIALIZER;
static pthread_cond_t g_tasks_changed = PTHREAD_COND_INITIALIZER;
static struct ArsTask *g_tasks_head = NULL;    /* handed over, not started yet */
static size_t g_unfinished_tasks = 0;
static size_t g_live_threads = 0;
static size_t g_idle_threads = 0;       /* waiting, with no task handed over */
static bool g_tasks_stopping = false;
static bool g_main_finished = false;    /* 'main' has returned and waits for the tasks */

struct ArsPipe {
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
    ars_drop_fn drop;
};

/* A task that is waiting on a pipe, for a value or for room. */
typedef struct ArsWaiter {
    const ArsPipe *pipe;
    bool for_value;
    struct ArsWaiter *next;
    struct ArsWaiter *previous;
} ArsWaiter;

static ArsWaiter *g_waiters = NULL;
static size_t g_waiter_count = 0;

static bool ars_pipe_must_wait(const ArsPipe *p, bool for_value) {
    return !p->closed && p->count == (for_value ? 0 : p->cap);
}

/* Stops the program if every task waits on a pipe, because then nothing can
 * wake them. A task leaves the list before it touches a pipe again, so while
 * all of them are on it no pipe changes and reading them is safe. One that was
 * just woken is still on the list, but no longer has to wait. Needs g_tasks_mu. */
static void ars_stop_if_stuck(void) {
    size_t running = g_unfinished_tasks + (g_main_finished ? 0 : 1);
    if (g_waiter_count == 0 || g_waiter_count < running) return;
    for (const ArsWaiter *waiter = g_waiters; waiter; waiter = waiter->next) {
        if (!ars_pipe_must_wait(waiter->pipe, waiter->for_value)) return;
    }
    ars_fatal("stuck: every task is waiting on a pipe, and none can go on");
}

/* Waits until there is a value, or room. Needs the pipe's lock. */
static void ars_pipe_wait(ArsPipe *p, bool for_value) {
    if (!ars_pipe_must_wait(p, for_value)) return;
    ArsWaiter waiter = { .pipe = p, .for_value = for_value };
    pthread_mutex_lock(&g_tasks_mu);
    waiter.next = g_waiters;
    if (g_waiters) g_waiters->previous = &waiter;
    g_waiters = &waiter;
    g_waiter_count++;
    ars_stop_if_stuck();
    pthread_mutex_unlock(&g_tasks_mu);

    while (ars_pipe_must_wait(p, for_value)) {
        pthread_cond_wait(for_value ? &p->not_empty : &p->not_full, &p->mu);
    }

    pthread_mutex_lock(&g_tasks_mu);
    if (waiter.previous) waiter.previous->next = waiter.next;
    else g_waiters = waiter.next;
    if (waiter.next) waiter.next->previous = waiter.previous;
    g_waiter_count--;
    pthread_mutex_unlock(&g_tasks_mu);
}

ArsPipe *ars_pipe_new(size_t elem_size, size_t capacity) {
    if (elem_size == 0) ars_fatal("pipe element size cannot be zero");
    if (capacity == 0) capacity = 16;
    if (elem_size > SIZE_MAX / capacity) ars_fatal("pipe buffer size overflow");

    ArsPipe *p = calloc(1, sizeof(ArsPipe));
    if (!p) ars_fatal("out of memory");
    p->buf = calloc(capacity, elem_size);
    if (!p->buf) {
        free(p);
        ars_fatal("out of memory");
    }

    bool mu_ok = (pthread_mutex_init(&p->mu, NULL) == 0);
    bool ne_ok = mu_ok && (pthread_cond_init(&p->not_empty, NULL) == 0);
    bool nf_ok = ne_ok && (pthread_cond_init(&p->not_full, NULL) == 0);
    if (!nf_ok) {
        if (ne_ok) pthread_cond_destroy(&p->not_empty);
        if (mu_ok) pthread_mutex_destroy(&p->mu);
        free(p->buf);
        free(p);
        ars_fatal("failed to initialize pipe primitives");
    }

    p->elem_size = elem_size;
    p->cap = capacity;
    p->refs = 1;
    p->closed = false;
    return p;
}

ArsPipe *ars_pipe_owning(ArsPipe *p, ars_drop_fn drop) {
    p->drop = drop;
    return p;
}

ArsPipe *ars_pipe_retain(ArsPipe *p) {
    if (!p) return NULL;
    pthread_mutex_lock(&p->mu);
    p->refs++;
    pthread_mutex_unlock(&p->mu);
    return p;
}

void ars_pipe_release(ArsPipe *p) {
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

void ars_pipe_send(ArsPipe *p, const void *elem) {
    if (!p) ars_fatal("cannot send: the pipe is closed");
    pthread_mutex_lock(&p->mu);
    ars_pipe_wait(p, false);
    if (p->closed) {
        pthread_mutex_unlock(&p->mu);
        ars_fatal("cannot send: the pipe is closed");
    }
    memcpy(p->buf + (p->tail * p->elem_size), elem, p->elem_size);
    p->tail = (p->tail + 1) % p->cap;
    p->count++;
    pthread_cond_signal(&p->not_empty);
    pthread_mutex_unlock(&p->mu);
}

bool ars_pipe_take(ArsPipe *p, void *out_elem) {
    if (!p || !out_elem) return false;
    pthread_mutex_lock(&p->mu);
    ars_pipe_wait(p, true);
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

void ars_pipe_close(ArsPipe *p) {
    if (!p) return;
    pthread_mutex_lock(&p->mu);
    p->closed = true;
    pthread_cond_broadcast(&p->not_empty);
    pthread_cond_broadcast(&p->not_full);
    pthread_mutex_unlock(&p->mu);
}

/* --- Task spawning --- */

/* Each task runs on its own thread. A thread that finishes its task waits for
 * the next one, so short tasks reuse a few threads. A task is only handed to a
 * thread that is already waiting, so tasks that wait for each other cannot
 * block the ones behind them. */

#define ARS_MAX_IDLE_THREADS 64u

typedef struct ArsTask {
    ars_task_fn fn;
    void *arg;
    struct ArsTask *next;
} ArsTask;

static void *ars_task_thread(void *raw) {
    ArsTask *task = raw;
    pthread_detach(pthread_self());
#ifdef __linux__
    unsigned char signal_stack[ARS_SIGNAL_STACK_SIZE];
    stack_t previous_signal_stack;
    ars_watch_stack(signal_stack, &previous_signal_stack);
#endif
    while (task) {
        task->fn(task->arg);
        free(task);
        task = NULL;

        pthread_mutex_lock(&g_tasks_mu);
        g_unfinished_tasks--;
        if (g_unfinished_tasks == 0) pthread_cond_signal(&g_tasks_changed);
        ars_stop_if_stuck();
        if (!g_tasks_stopping && g_idle_threads < ARS_MAX_IDLE_THREADS) {
            g_idle_threads++;
            while (!g_tasks_head && !g_tasks_stopping) {
                pthread_cond_wait(&g_task_ready, &g_tasks_mu);
            }
            task = g_tasks_head; /* ars_spawn already lowered the idle count */
            if (task) g_tasks_head = task->next;
        }
        if (!task) {
            ars_temps_free();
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
void *ars_task_inputs(size_t size) {
    void *inputs = calloc(1, size);
    if (!inputs) ars_fatal("out of memory");
    return inputs;
}

void ars_spawn(ars_task_fn fn, void *arg) {
    if (!fn) ars_fatal("spawn called with null function");
    ArsTask *task = malloc(sizeof(ArsTask));
    if (!task) ars_fatal("out of memory");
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
        if (pthread_create(&thread, NULL, ars_task_thread, task) != 0) {
            pthread_mutex_unlock(&g_tasks_mu);
            free(task);
            ars_fatal("failed to spawn thread");
        }
        g_live_threads++;
    }
    pthread_mutex_unlock(&g_tasks_mu);
}

/* Waits for every task, including tasks started by other tasks. */
void ars_runtime_join_all(void) {
    pthread_mutex_lock(&g_tasks_mu);
    g_main_finished = true;
    ars_stop_if_stuck();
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

/* --- String helpers --- */

_Thread_local ArsTemps ars_temps;

void ars_temps_grow(void) {
    if (ars_temps.cap > SIZE_MAX / 2u / sizeof(ars_str)) ars_fatal("too many strings in one statement");
    size_t new_cap = ars_temps.cap ? ars_temps.cap * 2u : 16u;
    ars_str *items = realloc(ars_temps.items, new_cap * sizeof(ars_str));
    if (!items) ars_fatal("out of memory");
    ars_temps.items = items;
    ars_temps.cap = new_cap;
}

void ars_temps_free(void) {
    ars_temps_release(0);
    free(ars_temps.items);
    ars_temps = (ArsTemps){0};
}

/* Makes a filled node a string that belongs to the current statement. */
static ars_str ars_str_finish(ArsStrNode *node, size_t len) {
    atomic_init(&node->users, 1);
    node->kind = ARS_STR_COUNTED;
    node->data[len] = '\0';
    return ars_str_temp(node->data);
}

ars_int ars_str_len(ars_str s) {
    return s ? (ars_int)strlen(s) : 0;
}

bool ars_str_eq(ars_str a, ars_str b) {
    if (!a) a = "";
    if (!b) b = "";
    return strcmp(a, b) == 0;
}

ars_str ars_str_concat(ars_str a, ars_str b) {
    if (!a) a = "";
    if (!b) b = "";
    size_t la = strlen(a);
    size_t lb = strlen(b);
    if (lb == SIZE_MAX || la >= SIZE_MAX - lb || la + lb + 1 > SIZE_MAX - sizeof(ArsStrNode)) {
        ars_fatal("string concatenation overflow");
    }
    ArsStrNode *node = malloc(sizeof(ArsStrNode) + la + lb + 1);
    if (!node) ars_fatal("out of memory");
    memcpy(node->data, a, la);
    memcpy(node->data + la, b, lb);
    return ars_str_finish(node, la + lb);
}

void ars_runtime_cleanup(void) {
    ars_temps_free();
    /* Printed text is buffered, so a full disk may only show now. */
    if (fflush(stdout) != 0 || ferror(stdout)) ars_fatal("could not write the program's output");
}

/* --- File I/O --- */

static ars_str ars_str_dup_c(const char *s) {
    return ars_str_concat("", s ? s : "unknown error");
}

/* The system's text for an error. Unlike strerror, safe to call from any task. */
static ars_str ars_str_errno(int error) {
    char text[256];
    if (strerror_r(error, text, sizeof(text)) != 0) return ARS_LIT("unknown error");
    return ars_str_dup_c(text);
}

/* A text ends at its first zero byte, so input with one would lose the rest. */
static ArsResStr ars_input_text(ArsStrNode *node, size_t len) {
    if (memchr(node->data, '\0', len)) {
        free(node);
        return (ArsResStr){ .is_err = true, .as.err = ARS_LIT("input has a zero byte, which text cannot hold") };
    }
    return (ArsResStr){ .is_err = false, .as.ok = ars_str_finish(node, len) };
}

static ArsResStr ars_read_stream_to_str(FILE *f) {
    size_t cap = 4096;
    size_t len = 0;
    ArsStrNode *node = malloc(sizeof(ArsStrNode) + cap);
    if (!node) {
        return (ArsResStr){ .is_err = true, .as.err = ARS_LIT("out of memory") };
    }
    for (;;) {
        if (len + 1 >= cap) {
            if (cap > SIZE_MAX / 2u || cap * 2u > SIZE_MAX - sizeof(ArsStrNode)) {
                free(node);
                return (ArsResStr){ .is_err = true, .as.err = ARS_LIT("file too large") };
            }
            size_t new_cap = cap * 2u;
            ArsStrNode *next_node = realloc(node, sizeof(ArsStrNode) + new_cap);
            if (!next_node) {
                free(node);
                return (ArsResStr){ .is_err = true, .as.err = ARS_LIT("out of memory") };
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
                return (ArsResStr){ .is_err = true, .as.err = ARS_LIT("read error") };
            }
            break;
        }
    }
    return ars_input_text(node, len);
}

ArsResFile ars_file_open(ars_str path, ars_str mode) {
    if (!path || !mode) {
        return (ArsResFile){ .is_err = true, .as.err = ARS_LIT("open_file: null path or mode") };
    }
    const char *cmode = NULL;
    if (strcmp(mode, "r") == 0) cmode = "rb";
    else if (strcmp(mode, "w") == 0) cmode = "wb";
    else if (strcmp(mode, "a") == 0) cmode = "ab";
    else {
        return (ArsResFile){ .is_err = true, .as.err = ARS_LIT("open_file: mode must be 'r', 'w', or 'a'") };
    }
    FILE *fp = fopen(path, cmode);
    if (!fp) {
        return (ArsResFile){ .is_err = true, .as.err = ars_str_errno(errno) };
    }
    ArsFile out = { .fp = fp };
    return (ArsResFile){ .is_err = false, .as.ok = out };
}

ArsResStr ars_file_read_line(ArsFile *f) {
    if (!f || !f->fp) {
        return (ArsResStr){ .is_err = true, .as.err = ARS_LIT("file is closed") };
    }
    FILE *fp = (FILE *)f->fp;
    size_t cap = 256;
    size_t len = 0;
    ArsStrNode *node = malloc(sizeof(ArsStrNode) + cap);
    if (!node) {
        return (ArsResStr){ .is_err = true, .as.err = ARS_LIT("out of memory") };
    }
    int ch = 0;
    while ((ch = fgetc(fp)) != EOF) {
        if (ch == '\n') break;
        if (len + 1 >= cap) {
            if (cap > SIZE_MAX / 2u || cap * 2u > SIZE_MAX - sizeof(ArsStrNode)) {
                free(node);
                return (ArsResStr){ .is_err = true, .as.err = ARS_LIT("line too long") };
            }
            size_t new_cap = cap * 2u;
            ArsStrNode *next_node = realloc(node, sizeof(ArsStrNode) + new_cap);
            if (!next_node) {
                free(node);
                return (ArsResStr){ .is_err = true, .as.err = ARS_LIT("out of memory") };
            }
            node = next_node;
            cap = new_cap;
        }
        node->data[len++] = (char)ch;
    }
    if (len == 0 && ch == EOF) {
        free(node);
        if (ferror(fp)) {
            return (ArsResStr){ .is_err = true, .as.err = ARS_LIT("read error") };
        }
        return (ArsResStr){ .is_err = true, .as.err = ARS_LIT("eof") };
    }
    if (len > 0 && node->data[len - 1] == '\r') {
        len--;
    }
    return ars_input_text(node, len);
}

ArsResStr ars_file_read_all(ArsFile *f) {
    if (!f || !f->fp) {
        return (ArsResStr){ .is_err = true, .as.err = ARS_LIT("file is closed") };
    }
    return ars_read_stream_to_str((FILE *)f->fp);
}

bool ars_file_write_handle(ArsFile *f, ars_str text) {
    if (!f || !f->fp) return false;
    if (!text) text = "";
    size_t n = strlen(text);
    if (n == 0) return true;
    return fwrite(text, 1, n, (FILE *)f->fp) == n;
}

void ars_file_close(ArsFile *f) {
    if (!f || !f->fp) return;
    FILE *fp = (FILE *)f->fp;
    f->fp = NULL;
    /* A failed read was reported by the read itself; only lost text matters here. */
    bool can_write = (fcntl(fileno(fp), F_GETFL) & O_ACCMODE) != O_RDONLY;
    bool failed = ferror(fp) != 0;
    if (fclose(fp) != 0) failed = true;
    /* Written text is buffered, so a full disk may only show now. */
    if (can_write && failed) ars_fatal("could not write everything to a file");
}

ars_str ars_file_read(ars_str path) {
    if (!path) ars_fatal("read_file: null path");
    FILE *f = fopen(path, "rb");
    if (!f) ars_fatal("read_file: failed to open file");
    ArsResStr r = ars_read_stream_to_str(f);
    fclose(f);
    if (r.is_err) ars_fatal(r.as.err);
    return r.as.ok;
}

static bool ars_file_put(ars_str path, ars_str text, const char *mode) {
    if (!path) return false;
    if (!text) text = "";
    FILE *f = fopen(path, mode);
    if (!f) return false;
    size_t n = strlen(text);
    bool ok = (n == 0) || (fwrite(text, 1, n, f) == n);
    if (fclose(f) != 0) ok = false;
    return ok;
}

bool ars_file_write(ars_str path, ars_str text) {
    return ars_file_put(path, text, "wb");
}

bool ars_file_append(ars_str path, ars_str text) {
    return ars_file_put(path, text, "ab");
}

bool ars_file_exists(ars_str path) {
    if (!path) return false;
    return access(path, F_OK) == 0;
}

bool ars_file_remove(ars_str path) {
    if (!path) return false;
    return remove(path) == 0;
}

/* --- TCP sockets (sock) --- */

#define ARS_SOCK_TIMEOUT_SECS 5

static void ars_sock_set_timeouts(int fd) {
    struct timeval tv;
    tv.tv_sec = ARS_SOCK_TIMEOUT_SECS;
    tv.tv_usec = 0;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

ArsResSock ars_tcp_listen(ars_str host, ars_int port) {
    if (!host) host = "127.0.0.1";
    if (port < 1 || port > 65535) {
        return (ArsResSock){ .is_err = true, .as.err = ARS_LIT("tcp_listen: port must be 1..65535") };
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return (ArsResSock){ .is_err = true, .as.err = ars_str_errno(errno) };
    }
    int yes = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        close(fd);
        return (ArsResSock){ .is_err = true, .as.err = ARS_LIT("tcp_listen: invalid IPv4 host") };
    }
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        ars_str msg = ars_str_errno(errno);
        close(fd);
        return (ArsResSock){ .is_err = true, .as.err = msg };
    }
    if (listen(fd, 64) != 0) {
        ars_str msg = ars_str_errno(errno);
        close(fd);
        return (ArsResSock){ .is_err = true, .as.err = msg };
    }
    ArsSock out = { .fd = fd };
    return (ArsResSock){ .is_err = false, .as.ok = out };
}

/* A connect that a signal interrupts goes on by itself: wait for its result. */
static bool ars_sock_connect(int fd, const struct sockaddr_in *addr) {
    if (connect(fd, (const struct sockaddr *)addr, sizeof(*addr)) == 0) return true;
    if (errno != EINTR) return false;
    struct pollfd ready = { .fd = fd, .events = POLLOUT };
    int count;
    do {
        count = poll(&ready, 1, ARS_SOCK_TIMEOUT_SECS * 1000);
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

ArsResSock ars_tcp_connect(ars_str host, ars_int port) {
    if (!host) host = "127.0.0.1";
    if (port < 1 || port > 65535) {
        return (ArsResSock){ .is_err = true, .as.err = ARS_LIT("tcp_connect: port must be 1..65535") };
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return (ArsResSock){ .is_err = true, .as.err = ars_str_errno(errno) };
    }
    ars_sock_set_timeouts(fd);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        close(fd);
        return (ArsResSock){ .is_err = true, .as.err = ARS_LIT("tcp_connect: invalid IPv4 host") };
    }
    if (!ars_sock_connect(fd, &addr)) {
        ars_str msg = ars_str_errno(errno);
        close(fd);
        return (ArsResSock){ .is_err = true, .as.err = msg };
    }
    ArsSock out = { .fd = fd };
    return (ArsResSock){ .is_err = false, .as.ok = out };
}

ArsResSock ars_sock_accept(ArsSock *s) {
    if (!s || s->fd < 0) {
        return (ArsResSock){ .is_err = true, .as.err = ARS_LIT("socket is closed") };
    }
    int cfd;
    do {
        cfd = accept(s->fd, NULL, NULL);
    } while (cfd < 0 && errno == EINTR);
    if (cfd < 0) {
        return (ArsResSock){ .is_err = true, .as.err = ars_str_errno(errno) };
    }
    ars_sock_set_timeouts(cfd);
    ArsSock out = { .fd = cfd };
    return (ArsResSock){ .is_err = false, .as.ok = out };
}

ArsResStr ars_sock_read(ArsSock *s, ars_int max_bytes) {
    if (!s || s->fd < 0) {
        return (ArsResStr){ .is_err = true, .as.err = ARS_LIT("socket is closed") };
    }
    if (max_bytes < 1 || max_bytes > 65536) {
        return (ArsResStr){ .is_err = true, .as.err = ARS_LIT("sock.read: max_bytes must be 1..65536") };
    }
    size_t cap = (size_t)max_bytes + 1u;
    ArsStrNode *node = malloc(sizeof(ArsStrNode) + cap);
    if (!node) {
        return (ArsResStr){ .is_err = true, .as.err = ARS_LIT("out of memory") };
    }
    ssize_t n;
    do {
        n = recv(s->fd, node->data, (size_t)max_bytes, 0);
    } while (n < 0 && errno == EINTR);
    if (n < 0) {
        int e = errno;
        free(node);
        if (e == EAGAIN || e == EWOULDBLOCK) {
            return (ArsResStr){ .is_err = true, .as.err = ARS_LIT("timeout") };
        }
        return (ArsResStr){ .is_err = true, .as.err = ars_str_errno(e) };
    }
    if (n == 0) {
        free(node);
        return (ArsResStr){ .is_err = true, .as.err = ARS_LIT("eof") };
    }
    return ars_input_text(node, (size_t)n);
}

bool ars_sock_write(ArsSock *s, ars_str text) {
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

void ars_sock_close(ArsSock *s) {
    if (!s || s->fd < 0) return;
    close(s->fd);
    s->fd = -1;
}

void ars_arith_panic(const char *msg) {
    ars_fatal(msg ? msg : "arithmetic error");
}

/* --- Built-in printing --- */

void ars_print_int(ars_int v) {
    ars_is_printing = 1;
    printf("%lld\n", (long long)v);
    ars_is_printing = 0;
}

void ars_print_bool(bool v) {
    ars_is_printing = 1;
    printf("%s\n", v ? "true" : "false");
    ars_is_printing = 0;
}

void ars_print_str(ars_str v) {
    ars_is_printing = 1;
    printf("%s\n", v ? v : "");
    ars_is_printing = 0;
}
