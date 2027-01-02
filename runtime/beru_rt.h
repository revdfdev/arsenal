#ifndef BERU_RT_H
#define BERU_RT_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

typedef int64_t beru_int;
typedef const char *beru_str;

/* Arena allocator */
typedef struct BeruArenaBlock BeruArenaBlock;

typedef struct BeruArena {
    BeruArenaBlock *head;
    size_t default_block_size;
} BeruArena;

BeruArena beru_arena_new(size_t block_size);
void *beru_arena_alloc(BeruArena *a, size_t size, size_t align);
void beru_arena_free(BeruArena *a);

static inline BeruArena beru_arena_move(BeruArena *a) {
    BeruArena out = *a;
    a->head = NULL;
    return out;
}

/* Generational slot pool */
typedef struct BeruGenSlot {
    /* 0 = unused, odd = alive, even = freed. Atomic because a stale reference
     * may check it while another thread reuses the slot. */
    _Atomic uint64_t gen;
    struct BeruGenSlot *next_free;
} BeruGenSlot;

typedef struct BeruGenSlab BeruGenSlab;

typedef struct BeruGenRef {
    BeruGenSlot *slot;
    uint64_t gen;
} BeruGenRef;

typedef struct BeruGenPool {
    BeruGenSlab *slabs;
    BeruGenSlot *free_head;
    size_t slot_size;
    size_t slots_per_slab;
} BeruGenPool;

BeruGenPool beru_gen_pool_new(size_t slot_size, size_t slots_per_slab);
void beru_gen_pool_free(BeruGenPool *pool);
BeruGenRef beru_gen_alloc(BeruGenPool *pool);
_Noreturn void beru_gen_stale_panic(void);
void beru_gen_free(BeruGenPool *pool, BeruGenRef ref);

static inline void *beru_gen_deref(BeruGenRef ref) {
    if (!ref.slot || (ref.gen & 1u) == 0 || ref.slot->gen != ref.gen) {
        beru_gen_stale_panic();
    }
    size_t align = _Alignof(max_align_t);
    size_t header = (sizeof(BeruGenSlot) + align - 1u) & ~(align - 1u);
    return (unsigned char *)ref.slot + header;
}

/* Frees what one container element owns. NULL when elements own nothing. */
typedef void (*beru_drop_fn)(void *elem);

/* Bounds-checked dynamic list ([]T) */
typedef struct BeruList {
    unsigned char *data;
    size_t len;
    size_t cap;
    size_t elem_size;
    beru_drop_fn drop;
} BeruList;

BeruList beru_list_new(size_t elem_size, size_t init_cap);
void beru_list_push(BeruList *l, const void *elem);
_Noreturn void beru_list_oob_panic(void);
void beru_list_free(BeruList *l);

static inline BeruList beru_list_owning(BeruList l, beru_drop_fn drop) {
    l.drop = drop;
    return l;
}

static inline void *beru_list_at(const BeruList *l, beru_int idx) {
    if (!l || idx < 0 || (size_t)idx >= l->len) {
        beru_list_oob_panic();
    }
    return l->data + (size_t)idx * l->elem_size;
}

static inline beru_int beru_list_len(const BeruList *l) {
    return l ? (beru_int)l->len : 0;
}

static inline BeruList beru_list_move(BeruList *l) {
    BeruList out = *l;
    l->data = NULL;
    l->len = 0;
    l->cap = 0;
    return out;
}

/* Open-addressing hash map (map[K]V) */
enum {
    BERU_KEY_INT = 0,
    BERU_KEY_STR = 1
};

typedef struct BeruMap {
    unsigned char *states; /* 0 = empty, 1 = occupied, 2 = tombstone */
    void *keys;            /* beru_int[] or beru_str[] */
    unsigned char *vals;   /* val_size bytes per slot */
    size_t cap;
    size_t len;
    size_t used;           /* len + tombstones */
    size_t val_size;
    uint64_t seed;         /* per-map random hash seed */
    int key_kind;
    beru_drop_fn drop;
} BeruMap;

BeruMap beru_map_new(int key_kind, size_t val_size);
void beru_map_set_int(BeruMap *m, beru_int key, const void *val);
void beru_map_set_str(BeruMap *m, beru_str key, const void *val);
bool beru_map_get_int(const BeruMap *m, beru_int key, void *out_val);
bool beru_map_get_str(const BeruMap *m, beru_str key, void *out_val);
bool beru_map_has_int(const BeruMap *m, beru_int key);
bool beru_map_has_str(const BeruMap *m, beru_str key);
bool beru_map_del_int(BeruMap *m, beru_int key);
bool beru_map_del_str(BeruMap *m, beru_str key);
void beru_map_free(BeruMap *m);

static inline BeruMap beru_map_owning(BeruMap m, beru_drop_fn drop) {
    m.drop = drop;
    return m;
}

static inline beru_int beru_map_len(const BeruMap *m) {
    return m ? (beru_int)m->len : 0;
}

static inline BeruMap beru_map_move(BeruMap *m) {
    BeruMap out = *m;
    m->states = NULL;
    m->keys = NULL;
    m->vals = NULL;
    m->cap = 0;
    m->len = 0;
    m->used = 0;
    return out;
}

/* Thread-safe bounded pipe */
typedef struct BeruPipe BeruPipe;

BeruPipe *beru_pipe_new(size_t elem_size, size_t capacity);
BeruPipe *beru_pipe_owning(BeruPipe *p, beru_drop_fn drop);
BeruPipe *beru_pipe_retain(BeruPipe *p);
void beru_pipe_release(BeruPipe *p);
void beru_pipe_send(BeruPipe *p, const void *elem);
bool beru_pipe_take(BeruPipe *p, void *out_elem);
void beru_pipe_close(BeruPipe *p);

/* Task spawning (joined automatically on exit) */
typedef void (*beru_task_fn)(void *arg);
void *beru_task_inputs(size_t size);
void beru_spawn(beru_task_fn fn, void *arg);
void beru_runtime_join_all(void);
void beru_runtime_cleanup(void);
size_t beru_size(beru_int size);
void beru_main_failed(beru_str message);

/* Strings
 * The byte before the text says what kind of string it is. Text written in the
 * program is never freed. A string made while running counts its users and is
 * freed with the last one.
 *
 * A new string first belongs to the current statement (beru_str_temp). Whatever
 * stores it adds a user, and the end of the statement lets go of the rest. */
#define BERU_STR_STATIC '\1'
#define BERU_STR_COUNTED '\2'
#define BERU_LIT(text) (&("\1" text)[1])

typedef struct BeruStrNode {
    _Atomic size_t users;
    char kind;
    char data[];
} BeruStrNode;

typedef struct BeruTemps {
    beru_str *items;
    size_t count;
    size_t cap;
} BeruTemps;

extern _Thread_local BeruTemps beru_temps;

static inline BeruStrNode *beru_str_node(beru_str s) {
    if (!s || s[-1] != BERU_STR_COUNTED) return NULL;
    return (BeruStrNode *)(void *)(uintptr_t)(s - offsetof(BeruStrNode, data));
}

static inline beru_str beru_str_retain(beru_str s) {
    BeruStrNode *node = beru_str_node(s);
    if (node) atomic_fetch_add_explicit(&node->users, 1, memory_order_relaxed);
    return s;
}

static inline void beru_str_release(beru_str s) {
    BeruStrNode *node = beru_str_node(s);
    if (node && atomic_fetch_sub_explicit(&node->users, 1, memory_order_acq_rel) == 1) free(node);
}

static inline void beru_drop_str(beru_str *s) {
    beru_str_release(*s);
    *s = NULL;
}

static inline void beru_dropv_str(void *s) { beru_drop_str((beru_str *)s); }

void beru_temps_grow(void);
void beru_temps_free(void);

/* Hands one use of the string to the current statement. */
static inline beru_str beru_str_temp(beru_str s) {
    if (!beru_str_node(s)) return s;
    if (beru_temps.count == beru_temps.cap) beru_temps_grow();
    beru_temps.items[beru_temps.count++] = s;
    return s;
}

/* Keeps a stored string alive until the end of the statement. */
static inline beru_str beru_str_keep(beru_str s) { return beru_str_temp(beru_str_retain(s)); }

/* Takes over a string that was just made, instead of adding a user. */
static inline beru_str beru_str_own(beru_str s) {
    if (beru_temps.count > 0 && beru_temps.items[beru_temps.count - 1] == s) {
        beru_temps.count--;
        return s;
    }
    return beru_str_retain(s);
}

static inline size_t beru_temps_mark(void) { return beru_temps.count; }

static inline void beru_temps_release(size_t mark) {
    while (beru_temps.count > mark) beru_str_release(beru_temps.items[--beru_temps.count]);
}

static inline bool beru_temps_condition(size_t mark, bool condition) {
    beru_temps_release(mark);
    return condition;
}

beru_int beru_str_len(beru_str s);
bool beru_str_eq(beru_str a, beru_str b);
beru_str beru_str_concat(beru_str a, beru_str b);
beru_str beru_int_text(beru_int value);

/* File I/O */
typedef struct BeruFile {
    void *fp; /* FILE *, NULL when closed or moved */
    bool write_failed; /* a write returned false, so the program knows text was lost */
} BeruFile;

typedef struct BeruResStr {
    bool is_err;
    union {
        beru_str ok;
        beru_str err;
    } as;
} BeruResStr;

typedef struct BeruResFile {
    bool is_err;
    union {
        BeruFile ok;
        beru_str err;
    } as;
} BeruResFile;

BeruResFile beru_file_open(beru_str path, beru_str mode);
BeruResStr beru_file_read_line(BeruFile *f);
BeruResStr beru_file_read_all(BeruFile *f);
bool beru_file_write_handle(BeruFile *f, beru_str text);
void beru_file_close(BeruFile *f);

static inline BeruFile beru_file_move(BeruFile *f) {
    BeruFile out = *f;
    f->fp = NULL;
    return out;
}

beru_str beru_file_read(beru_str path);
bool beru_file_write(beru_str path, beru_str text);
bool beru_file_append(beru_str path, beru_str text);
bool beru_file_exists(beru_str path);
bool beru_file_remove(beru_str path);

/* TCP sockets (sock) */
typedef struct BeruSock {
    int fd; /* -1 when closed or moved */
} BeruSock;

typedef struct BeruResSock {
    bool is_err;
    union {
        BeruSock ok;
        beru_str err;
    } as;
} BeruResSock;

BeruResSock beru_tcp_listen(beru_str host, beru_int port);
BeruResSock beru_tcp_connect(beru_str host, beru_int port);
BeruResSock beru_sock_accept(BeruSock *s);
BeruResStr beru_sock_read(BeruSock *s, beru_int max_bytes);
bool beru_sock_write(BeruSock *s, beru_str text);
void beru_sock_close(BeruSock *s);

static inline BeruSock beru_sock_move(BeruSock *s) {
    BeruSock out = *s;
    s->fd = -1;
    return out;
}

/* Checked integer division / modulo */
_Noreturn void beru_arith_panic(const char *msg);

#define BERU_TOO_BIG "number too big: the result does not fit in an int"

static inline beru_int beru_add(beru_int a, beru_int b) {
    beru_int result;
    if (__builtin_add_overflow(a, b, &result)) beru_arith_panic(BERU_TOO_BIG);
    return result;
}

static inline beru_int beru_sub(beru_int a, beru_int b) {
    beru_int result;
    if (__builtin_sub_overflow(a, b, &result)) beru_arith_panic(BERU_TOO_BIG);
    return result;
}

static inline beru_int beru_mul(beru_int a, beru_int b) {
    beru_int result;
    if (__builtin_mul_overflow(a, b, &result)) beru_arith_panic(BERU_TOO_BIG);
    return result;
}

static inline beru_int beru_div(beru_int a, beru_int b) {
    if (b == 0) beru_arith_panic("division by zero");
    if (a == INT64_MIN && b == -1) beru_arith_panic(BERU_TOO_BIG);
    return a / b;
}

static inline beru_int beru_mod(beru_int a, beru_int b) {
    if (b == 0) beru_arith_panic("modulo by zero");
    /* The answer would be 0, but C computes it by dividing, and that overflows. */
    if (a == INT64_MIN && b == -1) beru_arith_panic("cannot take the remainder of the smallest int by -1");
    return a % b;
}

/* Built-in printing */
void beru_print_int(beru_int v);
void beru_print_bool(bool v);
void beru_print_str(beru_str v);

#endif /* BERU_RT_H */
