#ifndef ARSENAL_RT_H
#define ARSENAL_RT_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

typedef int64_t ars_int;
typedef const char *ars_str;

/* --- Arena allocator --- */
typedef struct ArsArenaBlock ArsArenaBlock;

typedef struct ArsArena {
    ArsArenaBlock *head;
    size_t default_block_size;
} ArsArena;

ArsArena ars_arena_new(size_t block_size);
void *ars_arena_alloc(ArsArena *a, size_t size, size_t align);
void ars_arena_free(ArsArena *a);

static inline ArsArena ars_arena_move(ArsArena *a) {
    ArsArena out = *a;
    a->head = NULL;
    return out;
}

/* --- Generational slot pool --- */
typedef struct ArsGenSlot {
    /* 0 = unused, odd = alive, even = freed. Atomic because a stale reference
     * may check it while another thread reuses the slot. */
    _Atomic uint64_t gen;
    struct ArsGenSlot *next_free;
} ArsGenSlot;

typedef struct ArsGenSlab ArsGenSlab;

typedef struct ArsGenRef {
    ArsGenSlot *slot;
    uint64_t gen;
} ArsGenRef;

typedef struct ArsGenPool {
    ArsGenSlab *slabs;
    ArsGenSlot *free_head;
    size_t slot_size;
    size_t slots_per_slab;
} ArsGenPool;

ArsGenPool ars_gen_pool_new(size_t slot_size, size_t slots_per_slab);
void ars_gen_pool_free(ArsGenPool *pool);
ArsGenRef ars_gen_alloc(ArsGenPool *pool);
_Noreturn void ars_gen_stale_panic(void);
void ars_gen_free(ArsGenPool *pool, ArsGenRef ref);

static inline void *ars_gen_deref(ArsGenRef ref) {
    if (!ref.slot || (ref.gen & 1u) == 0 || ref.slot->gen != ref.gen) {
        ars_gen_stale_panic();
    }
    size_t align = _Alignof(max_align_t);
    size_t header = (sizeof(ArsGenSlot) + align - 1u) & ~(align - 1u);
    return (unsigned char *)ref.slot + header;
}

/* Frees what one container element owns. NULL when elements own nothing. */
typedef void (*ars_drop_fn)(void *elem);

/* --- Bounds-checked dynamic list ([]T) --- */
typedef struct ArsList {
    unsigned char *data;
    size_t len;
    size_t cap;
    size_t elem_size;
    ars_drop_fn drop;
} ArsList;

ArsList ars_list_new(size_t elem_size, size_t init_cap);
void ars_list_push(ArsList *l, const void *elem);
_Noreturn void ars_list_oob_panic(void);
void ars_list_free(ArsList *l);

static inline ArsList ars_list_owning(ArsList l, ars_drop_fn drop) {
    l.drop = drop;
    return l;
}

static inline void *ars_list_at(const ArsList *l, ars_int idx) {
    if (!l || idx < 0 || (size_t)idx >= l->len) {
        ars_list_oob_panic();
    }
    return l->data + (size_t)idx * l->elem_size;
}

static inline ars_int ars_list_len(const ArsList *l) {
    return l ? (ars_int)l->len : 0;
}

static inline ArsList ars_list_move(ArsList *l) {
    ArsList out = *l;
    l->data = NULL;
    l->len = 0;
    l->cap = 0;
    return out;
}

/* --- Open-addressing hash map (map[K]V) --- */
enum {
    ARS_KEY_INT = 0,
    ARS_KEY_STR = 1
};

typedef struct ArsMap {
    unsigned char *states; /* 0 = empty, 1 = occupied, 2 = tombstone */
    void *keys;            /* ars_int[] or ars_str[] */
    unsigned char *vals;   /* val_size bytes per slot */
    size_t cap;
    size_t len;
    size_t used;           /* len + tombstones */
    size_t val_size;
    uint64_t seed;         /* per-map random hash seed */
    int key_kind;
    ars_drop_fn drop;
} ArsMap;

ArsMap ars_map_new(int key_kind, size_t val_size);
void ars_map_set_int(ArsMap *m, ars_int key, const void *val);
void ars_map_set_str(ArsMap *m, ars_str key, const void *val);
bool ars_map_get_int(const ArsMap *m, ars_int key, void *out_val);
bool ars_map_get_str(const ArsMap *m, ars_str key, void *out_val);
bool ars_map_has_int(const ArsMap *m, ars_int key);
bool ars_map_has_str(const ArsMap *m, ars_str key);
bool ars_map_del_int(ArsMap *m, ars_int key);
bool ars_map_del_str(ArsMap *m, ars_str key);
void ars_map_free(ArsMap *m);

static inline ArsMap ars_map_owning(ArsMap m, ars_drop_fn drop) {
    m.drop = drop;
    return m;
}

static inline ars_int ars_map_len(const ArsMap *m) {
    return m ? (ars_int)m->len : 0;
}

static inline ArsMap ars_map_move(ArsMap *m) {
    ArsMap out = *m;
    m->states = NULL;
    m->keys = NULL;
    m->vals = NULL;
    m->cap = 0;
    m->len = 0;
    m->used = 0;
    return out;
}

/* --- Thread-safe bounded pipe --- */
typedef struct ArsPipe ArsPipe;

ArsPipe *ars_pipe_new(size_t elem_size, size_t capacity);
ArsPipe *ars_pipe_owning(ArsPipe *p, ars_drop_fn drop);
ArsPipe *ars_pipe_retain(ArsPipe *p);
void ars_pipe_release(ArsPipe *p);
void ars_pipe_send(ArsPipe *p, const void *elem);
bool ars_pipe_take(ArsPipe *p, void *out_elem);
void ars_pipe_close(ArsPipe *p);

/* --- Task spawning (joined automatically on exit) --- */
typedef void (*ars_task_fn)(void *arg);
void *ars_task_inputs(size_t size);
void ars_spawn(ars_task_fn fn, void *arg);
void ars_runtime_join_all(void);
void ars_runtime_cleanup(void);
size_t ars_size(ars_int size);
void ars_main_failed(ars_str message);

/* --- Strings ---
 * The byte before the text says what kind of string it is. Text written in the
 * program is never freed. A string made while running counts its users and is
 * freed with the last one.
 *
 * A new string first belongs to the current statement (ars_str_temp). Whatever
 * stores it adds a user, and the end of the statement lets go of the rest. */
#define ARS_STR_STATIC '\1'
#define ARS_STR_COUNTED '\2'
#define ARS_LIT(text) (&("\1" text)[1])

typedef struct ArsStrNode {
    _Atomic size_t users;
    char kind;
    char data[];
} ArsStrNode;

typedef struct ArsTemps {
    ars_str *items;
    size_t count;
    size_t cap;
} ArsTemps;

extern _Thread_local ArsTemps ars_temps;

static inline ArsStrNode *ars_str_node(ars_str s) {
    if (!s || s[-1] != ARS_STR_COUNTED) return NULL;
    return (ArsStrNode *)(void *)(uintptr_t)(s - offsetof(ArsStrNode, data));
}

static inline ars_str ars_str_retain(ars_str s) {
    ArsStrNode *node = ars_str_node(s);
    if (node) atomic_fetch_add_explicit(&node->users, 1, memory_order_relaxed);
    return s;
}

static inline void ars_str_release(ars_str s) {
    ArsStrNode *node = ars_str_node(s);
    if (node && atomic_fetch_sub_explicit(&node->users, 1, memory_order_acq_rel) == 1) free(node);
}

static inline void ars_drop_str(ars_str *s) {
    ars_str_release(*s);
    *s = NULL;
}

static inline void ars_dropv_str(void *s) { ars_drop_str((ars_str *)s); }

void ars_temps_grow(void);
void ars_temps_free(void);

/* Hands one use of the string to the current statement. */
static inline ars_str ars_str_temp(ars_str s) {
    if (!ars_str_node(s)) return s;
    if (ars_temps.count == ars_temps.cap) ars_temps_grow();
    ars_temps.items[ars_temps.count++] = s;
    return s;
}

/* Keeps a stored string alive until the end of the statement. */
static inline ars_str ars_str_keep(ars_str s) { return ars_str_temp(ars_str_retain(s)); }

/* Takes over a string that was just made, instead of adding a user. */
static inline ars_str ars_str_own(ars_str s) {
    if (ars_temps.count > 0 && ars_temps.items[ars_temps.count - 1] == s) {
        ars_temps.count--;
        return s;
    }
    return ars_str_retain(s);
}

static inline size_t ars_temps_mark(void) { return ars_temps.count; }

static inline void ars_temps_release(size_t mark) {
    while (ars_temps.count > mark) ars_str_release(ars_temps.items[--ars_temps.count]);
}

static inline bool ars_temps_condition(size_t mark, bool condition) {
    ars_temps_release(mark);
    return condition;
}

ars_int ars_str_len(ars_str s);
bool ars_str_eq(ars_str a, ars_str b);
ars_str ars_str_concat(ars_str a, ars_str b);

/* --- File I/O --- */
typedef struct ArsFile {
    void *fp; /* FILE *, NULL when closed or moved */
} ArsFile;

typedef struct ArsResStr {
    bool is_err;
    union {
        ars_str ok;
        ars_str err;
    } as;
} ArsResStr;

typedef struct ArsResFile {
    bool is_err;
    union {
        ArsFile ok;
        ars_str err;
    } as;
} ArsResFile;

ArsResFile ars_file_open(ars_str path, ars_str mode);
ArsResStr ars_file_read_line(ArsFile *f);
ArsResStr ars_file_read_all(ArsFile *f);
bool ars_file_write_handle(ArsFile *f, ars_str text);
void ars_file_close(ArsFile *f);

static inline ArsFile ars_file_move(ArsFile *f) {
    ArsFile out = *f;
    f->fp = NULL;
    return out;
}

ars_str ars_file_read(ars_str path);
bool ars_file_write(ars_str path, ars_str text);
bool ars_file_append(ars_str path, ars_str text);
bool ars_file_exists(ars_str path);
bool ars_file_remove(ars_str path);

/* --- TCP sockets (sock) --- */
typedef struct ArsSock {
    int fd; /* -1 when closed or moved */
} ArsSock;

typedef struct ArsResSock {
    bool is_err;
    union {
        ArsSock ok;
        ars_str err;
    } as;
} ArsResSock;

ArsResSock ars_tcp_listen(ars_str host, ars_int port);
ArsResSock ars_tcp_connect(ars_str host, ars_int port);
ArsResSock ars_sock_accept(ArsSock *s);
ArsResStr ars_sock_read(ArsSock *s, ars_int max_bytes);
bool ars_sock_write(ArsSock *s, ars_str text);
void ars_sock_close(ArsSock *s);

static inline ArsSock ars_sock_move(ArsSock *s) {
    ArsSock out = *s;
    s->fd = -1;
    return out;
}

/* --- Checked integer division / modulo --- */
_Noreturn void ars_arith_panic(const char *msg);

#define ARS_TOO_BIG "number too big: the result does not fit in an int"

static inline ars_int ars_add(ars_int a, ars_int b) {
    ars_int result;
    if (__builtin_add_overflow(a, b, &result)) ars_arith_panic(ARS_TOO_BIG);
    return result;
}

static inline ars_int ars_sub(ars_int a, ars_int b) {
    ars_int result;
    if (__builtin_sub_overflow(a, b, &result)) ars_arith_panic(ARS_TOO_BIG);
    return result;
}

static inline ars_int ars_mul(ars_int a, ars_int b) {
    ars_int result;
    if (__builtin_mul_overflow(a, b, &result)) ars_arith_panic(ARS_TOO_BIG);
    return result;
}

static inline ars_int ars_div(ars_int a, ars_int b) {
    if (b == 0) ars_arith_panic("division by zero");
    if (a == INT64_MIN && b == -1) ars_arith_panic(ARS_TOO_BIG);
    return a / b;
}

static inline ars_int ars_mod(ars_int a, ars_int b) {
    if (b == 0) ars_arith_panic("modulo by zero");
    if (a == INT64_MIN && b == -1) ars_arith_panic(ARS_TOO_BIG);
    return a % b;
}

/* --- Built-in printing --- */
void ars_print_int(ars_int v);
void ars_print_bool(bool v);
void ars_print_str(ars_str v);

#endif /* ARSENAL_RT_H */
