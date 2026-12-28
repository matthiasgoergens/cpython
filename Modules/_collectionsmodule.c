#include "Python.h"
#include "pycore_call.h"          // _PyObject_CallNoArgs()
#include "pycore_critical_section.h" // _Py_CRITICAL_SECTION_ASSERT_OBJECT_LOCKED()
#include "pycore_dict.h"          // _PyDict_GetItemRef_KnownHash_LockHeld()
#include "pycore_long.h"          // _PyLong_GetZero()
#include "pycore_moduleobject.h"  // _PyModule_GetState()
#include "pycore_pyatomic_ft_wrappers.h"
#include "pycore_typeobject.h"    // _PyType_GetModuleState()
#include "pycore_weakref.h"       // FT_CLEAR_WEAKREFS()

#include <stddef.h>

typedef struct {
    PyTypeObject *deque_type;
    PyTypeObject *defdict_type;
    PyTypeObject *dequeiter_type;
    PyTypeObject *dequereviter_type;
    PyTypeObject *tuplegetter_type;
} collections_state;

static inline collections_state *
get_module_state(PyObject *mod)
{
    void *state = _PyModule_GetState(mod);
    assert(state != NULL);
    return (collections_state *)state;
}

static inline collections_state *
get_module_state_by_cls(PyTypeObject *cls)
{
    void *state = _PyType_GetModuleState(cls);
    assert(state != NULL);
    return (collections_state *)state;
}

static struct PyModuleDef _collectionsmodule;

static inline collections_state *
find_module_state_by_def(PyTypeObject *type)
{
    PyObject *mod = PyType_GetModuleByDef(type, &_collectionsmodule);
    assert(mod != NULL);
    return get_module_state(mod);
}

/*[clinic input]
module _collections
class _tuplegetter "_tuplegetterobject *" "clinic_state()->tuplegetter_type"
class _collections.deque "dequeobject *" "clinic_state()->deque_type"
class _collections._deque_iterator "dequeiterobject *" "clinic_state()->dequeiter_type"
class _collections._deque_reverse_iterator "dequeiterobject *" "clinic_state()->dequereviter_type"
class _collections.defaultdict "PyObject *" "type"
[clinic start generated code]*/
/*[clinic end generated code: output=da39a3ee5e6b4b0d input=f5ae3f723499f62e]*/

typedef struct dequeobject dequeobject;

typedef struct {
    PyObject_HEAD
    PyObject **ptr;        /* next item, if run > 0 */
    Py_ssize_t run;        /* contiguous items left at ptr */
    size_t seq;            /* sequence number of the next item */
    dequeobject *deque;
    size_t state;          /* state when the iterator is created */
    Py_ssize_t counter;    /* number of items remaining for iteration */
} dequeiterobject;

#define dequeiterobject_CAST(op)    ((dequeiterobject *)(op))

/* We can safely assume type to be the defining class,
 * since tuplegetter is not a base type */
#define clinic_state() (get_module_state_by_cls(type))
#include "clinic/_collectionsmodule.c.h"
#undef clinic_state

/*[python input]
class dequeobject_converter(self_converter):
    type = "dequeobject *"
[python start generated code]*/
/*[python end generated code: output=da39a3ee5e6b4b0d input=b6ae4a3ff852be2f]*/

/* collections module implementation of a deque() datatype
   Written and maintained by Raymond D. Hettinger <python@rcn.com>
*/

/* Where a deque keeps its items.
 *
 * The items are in blocks of BLOCKLEN pointers.  This assures that appends or
 * pops never move any other data elements besides the one being appended or
 * popped, and it avoids realloc(), resulting in more predictable performance.
 * Larger blocks reduce the number of calls to the memory allocator.  With 64
 * pointers a block just fits into the largest size class of the small object
 * allocator.
 *
 * Items are numbered: the leftmost one has number s.first, the next one
 * s.first + 1, and so on.  Item p is in block p / BLOCKLEN, at p % BLOCKLEN.
 *
 * Pointers to the blocks are in a ring buffer, so that any item is found in
 * constant time.  When the ring is full, another one of twice the size takes
 * over, but the entries of the old one move only eight at a time, whenever a
 * block is added or removed.  So there is no single slow append or pop, no
 * matter how long the deque is.
 *
 * An empty deque may or may not have a block.  If it does, s.first is never on
 * the edge of the block, so appends in either direction can use it.  If not,
 * s.first is on an edge, so appends in either direction ask for a block.
 */

#define BLOCKSHIFT 6
#define BLOCKLEN ((Py_ssize_t)1 << BLOCKSHIFT)
#define BLOCKMASK (BLOCKLEN - 1)
#define MINRING 8               /* power of two */
#define FIRST ((size_t)1 << (8 * sizeof(size_t) - 2))   /* far from wrapping */

typedef struct BLOCK {
    PyObject *data[BLOCKLEN];
} block;

struct store {
    size_t first;               /* number of the leftmost item */
    block *leftblock;           /* both NULL if there is no block yet */
    block *rightblock;
    /* Block k, with items k * BLOCKLEN and so on, is at ring[k & mask] ... */
    void **ring;
    size_t mask;                /* capacity - 1 */
    /* ... unless k is in the range left_behind, left_behind + num_left,
       then it still is at old[k & oldmask]. */
    size_t left_behind;
    size_t num_left;
    void **old;                 /* NULL if nothing is on the move */
    size_t oldmask;
    block *spare;
    void *small_ring[MINRING];
};

struct dequeobject {
    PyObject_VAR_HEAD
    size_t state;               /* incremented whenever the indices move */
    Py_ssize_t maxlen;          /* maxlen is -1 for unbounded deques */
    struct store s;
    PyObject *weakreflist;
};

#define dequeobject_CAST(op)    ((dequeobject *)(op))
#define CAPACITY(s) ((s)->mask + 1)

/*** The ring ***/

static inline Py_ALWAYS_INLINE void **
ring_slot(struct store *s, size_t p)
{
    if (p - s->left_behind < s->num_left) {
        return &s->old[p & s->oldmask];
    }
    return &s->ring[p & s->mask];
}

static void **
ring_alloc(struct store *s, size_t capacity)
{
    if (capacity == MINRING) {
        return s->small_ring;
    }
    return PyMem_New(void *, capacity);
}

static void
ring_free(struct store *s, void **ring)
{
    if (ring == s->small_ring) {
        return;
    }
    PyMem_Free(ring);
}

/* Move up to eight entries out of the old ring.  The n entries from p on are in
   use; the others in the old ring were removed since it became the old one.

   This runs whenever the number of entries changes, and that is always often
   enough to be done before the next change of capacity: a ring that grew to
   2c has at most c entries to move, and it takes at least c / 2 appends or
   pops until it is full or less than a quarter full.  A ring that shrank to c
   has less than c / 2 entries to move, and it takes at least c / 4. */
static Py_NO_INLINE void
ring_step(struct store *s, size_t p, Py_ssize_t n)
{
    size_t lo = s->left_behind;
    size_t hi = lo + s->num_left;
    if ((Py_ssize_t)(p - lo) > 0) {
        lo = p;
    }
    if ((Py_ssize_t)(hi - (p + n)) > 0) {
        hi = p + n;
    }
    for (int i = 0; i < 8 && (Py_ssize_t)(hi - lo) > 0; i++) {
        s->ring[lo & s->mask] = s->old[lo & s->oldmask];
        lo++;
    }
    s->left_behind = lo;
    if ((Py_ssize_t)(hi - lo) > 0) {
        s->num_left = hi - lo;
        return;
    }
    s->num_left = 0;
    ring_free(s, s->old);
    s->old = NULL;
}

/* Double the capacity of a full ring with entries from p on. */
static Py_NO_INLINE int
ring_grow(struct store *s, size_t p)
{
    size_t capacity = CAPACITY(s);
    assert(s->old == NULL);
    void **ring = ring_alloc(s, 2 * capacity);
    if (ring == NULL) {
        PyErr_NoMemory();
        return -1;
    }
    s->old = s->ring;
    s->oldmask = s->mask;
    s->left_behind = p;
    s->num_left = capacity;
    s->ring = ring;
    s->mask = 2 * capacity - 1;
    return 0;
}

/* Halve the capacity of a ring that is at most a quarter full. */
static Py_NO_INLINE void
ring_shrink(struct store *s, size_t p, Py_ssize_t n)
{
    size_t half = CAPACITY(s) / 2;
    void **ring = ring_alloc(s, half);
    if (ring == NULL) {
        return;
    }
    s->old = s->ring;
    s->oldmask = s->mask;
    s->left_behind = p;
    s->num_left = n;
    s->ring = ring;
    s->mask = half - 1;
}

/*** Life and death ***/

static void
store_init(struct store *s)
{
    /* tp_alloc() has cleared everything else. */
    s->first = FIRST;
    s->ring = s->small_ring;
    s->mask = MINRING - 1;
}

/* Move everything from src, which is empty afterwards. */
static void
store_move(struct store *dst, struct store *src)
{
    *dst = *src;
    if (dst->ring == src->small_ring) {
        dst->ring = dst->small_ring;
    }
    if (dst->old == src->small_ring) {
        dst->old = dst->small_ring;
    }
    memset(src, 0, sizeof(*src));
    store_init(src);
}

static inline size_t
num_blocks(struct store *s, Py_ssize_t n)
{
    if (n == 0) {
        return s->leftblock != NULL;
    }
    return (((s->first & BLOCKMASK) + n - 1) >> BLOCKSHIFT) + 1;
}

/* Free the memory for n items, but don't touch the items. */
static void
store_free(struct store *s, Py_ssize_t n)
{
    size_t k = s->first >> BLOCKSHIFT;
    for (size_t left = num_blocks(s, n); left > 0; left--, k++) {
        PyMem_Free(*ring_slot(s, k));
    }
    PyMem_Free(s->spare);
    if (s->old != NULL) {
        ring_free(s, s->old);
    }
    ring_free(s, s->ring);
}

static size_t
store_size(struct store *s, Py_ssize_t n)
{
    size_t res = (num_blocks(s, n) + (s->spare != NULL)) * sizeof(block);
    if (s->ring != s->small_ring) {
        res += CAPACITY(s) * sizeof(void *);
    }
    if (s->old != NULL && s->old != s->small_ring) {
        res += (s->oldmask + 1) * sizeof(void *);
    }
    return res;
}

/*** Finding items ***/

static inline Py_ALWAYS_INLINE PyObject **
item_slot(struct store *s, size_t p)
{
    block *b = *ring_slot(s, p >> BLOCKSHIFT);
    return &b->data[p & BLOCKMASK];
}

/* Items p, p + 1, ... that are next to each other in memory, n at most.
   Points *ptr to item p and returns how many there are. */
static inline Py_ssize_t
run_right(struct store *s, size_t p, Py_ssize_t n, PyObject ***ptr)
{
    *ptr = item_slot(s, p);
    size_t m = BLOCKLEN - (p & BLOCKMASK);
    return Py_MIN((size_t)n, m);
}

/* Likewise with p, p - 1, ... */
static inline Py_ssize_t
run_left(struct store *s, size_t p, Py_ssize_t n, PyObject ***ptr)
{
    *ptr = item_slot(s, p);
    size_t m = (p & BLOCKMASK) + 1;
    return Py_MIN((size_t)n, m);
}

/* Move items p, ..., p + n - 1 by one, over the item next to them. */
static void
shift_left(struct store *s, size_t p, Py_ssize_t n)
{
    PyObject **ptr;
    while (n > 0) {
        Py_ssize_t m = run_right(s, p, n, &ptr);
        *item_slot(s, p - 1) = ptr[0];
        memmove(ptr, ptr + 1, (m - 1) * sizeof(PyObject *));
        p += m;
        n -= m;
    }
}

static void
shift_right(struct store *s, size_t p, Py_ssize_t n)
{
    PyObject **ptr;
    while (n > 0) {
        size_t last = p + n - 1;
        Py_ssize_t m = run_left(s, last, n, &ptr);
        *item_slot(s, last + 1) = ptr[0];
        memmove(ptr - (m - 2), ptr - (m - 1), (m - 1) * sizeof(PyObject *));
        n -= m;
    }
}

/*** Changing the ends ***/

static Py_NO_INLINE int
add_block(dequeobject *deque, int left)
{
    struct store *s = &deque->s;
    block *b = s->spare;
    if (b == NULL) {
        b = PyMem_Malloc(sizeof(block));
        if (b == NULL) {
            PyErr_NoMemory();
            return -1;
        }
    }
    s->spare = NULL;

    size_t k = s->first >> BLOCKSHIFT;
    if (s->leftblock == NULL) {
        /* Start in the center, with space in both directions. */
        assert(Py_SIZE(deque) == 0);
        s->first = (k << BLOCKSHIFT) + BLOCKLEN / 2;
        s->leftblock = s->rightblock = b;
        *ring_slot(s, k) = b;
        return 0;
    }
    size_t n = num_blocks(s, Py_SIZE(deque));
    if (n == CAPACITY(s) && ring_grow(s, k) < 0) {
        s->spare = b;
        return -1;
    }
    if (s->old != NULL) {
        ring_step(s, k, n);
    }
    if (left) {
        *ring_slot(s, k - 1) = b;
        s->leftblock = b;
    }
    else {
        *ring_slot(s, k + n) = b;
        s->rightblock = b;
    }
    return 0;
}

/* The last item in one of the outer blocks went away, and there is no place
   left on its other side. */
static Py_NO_INLINE void
drop_block(dequeobject *deque, int left)
{
    struct store *s = &deque->s;
    if (Py_SIZE(deque) == 0) {
        /* Keep the block, but start from its center again.  So in an empty
           deque, s.first is never on the edge of a block. */
        size_t k = (s->first - left) >> BLOCKSHIFT;
        s->first = (k << BLOCKSHIFT) + BLOCKLEN / 2;
        return;
    }
    if (s->old == NULL) {
        /* Start counting from FIRST again, so that the numbers don't wrap
           around, not even with 32 bits.  The places in the ring stay. */
        s->first = FIRST + (s->first & (CAPACITY(s) * BLOCKLEN - 1));
    }
    block *b;
    size_t k = s->first >> BLOCKSHIFT;
    size_t n = num_blocks(s, Py_SIZE(deque));
    if (left) {
        b = s->leftblock;
        s->leftblock = *ring_slot(s, k);
    }
    else {
        b = s->rightblock;
        s->rightblock = *ring_slot(s, k + n - 1);
    }
    if (s->spare == NULL) {
        s->spare = b;
    }
    else {
        PyMem_Free(b);
    }
    if (s->old != NULL) {
        ring_step(s, k, n);
    }
    else if (n < CAPACITY(s) / 4 && CAPACITY(s) > MINRING) {
        ring_shrink(s, k, n);
    }
}

/* Let an empty deque put the first item at that place in its block. */
static inline int
prefer_start(dequeobject *deque, Py_ssize_t index)
{
    struct store *s = &deque->s;
    if (Py_SIZE(deque) == 0) {
        if (s->leftblock == NULL && add_block(deque, 0) < 0) {
            return -1;
        }
        s->first = (s->first & ~(size_t)BLOCKMASK) + index;
    }
    return 0;
}

static inline Py_ALWAYS_INLINE int
make_room_right(dequeobject *deque)
{
    struct store *s = &deque->s;
    if (((s->first + Py_SIZE(deque)) & BLOCKMASK) == 0) {
        return add_block(deque, 0);
    }
    return 0;
}

static inline Py_ALWAYS_INLINE int
make_room_left(dequeobject *deque)
{
    struct store *s = &deque->s;
    if ((s->first & BLOCKMASK) == 0) {
        return add_block(deque, 1);
    }
    return 0;
}

/* These need room. */
static inline Py_ALWAYS_INLINE void
put_right(dequeobject *deque, PyObject *item)
{
    struct store *s = &deque->s;
    size_t p = s->first + Py_SIZE(deque);
    s->rightblock->data[p & BLOCKMASK] = item;
    Py_SET_SIZE(deque, Py_SIZE(deque) + 1);
}

static inline Py_ALWAYS_INLINE void
put_left(dequeobject *deque, PyObject *item)
{
    struct store *s = &deque->s;
    size_t p = --s->first;
    s->leftblock->data[p & BLOCKMASK] = item;
    Py_SET_SIZE(deque, Py_SIZE(deque) + 1);
}

/* These need an item. */
static inline Py_ALWAYS_INLINE PyObject *
take_right(dequeobject *deque)
{
    struct store *s = &deque->s;
    Py_SET_SIZE(deque, Py_SIZE(deque) - 1);
    size_t p = s->first + Py_SIZE(deque);
    PyObject *item = s->rightblock->data[p & BLOCKMASK];
    if ((p & BLOCKMASK) == 0) {
        drop_block(deque, 0);
    }
    return item;
}

static inline Py_ALWAYS_INLINE PyObject *
take_left(dequeobject *deque)
{
    struct store *s = &deque->s;
    size_t p = s->first++;
    Py_SET_SIZE(deque, Py_SIZE(deque) - 1);
    PyObject *item = s->leftblock->data[p & BLOCKMASK];
    if (((p + 1) & BLOCKMASK) == 0) {
        drop_block(deque, 1);
    }
    return item;
}

/*** For rotate() ***/

/* Make room on the right for between 1 and n items next to each other.  Points
   *ptr to the first place and returns how many there are, or -1. */
static inline Py_ssize_t
room_right(dequeobject *deque, Py_ssize_t n, PyObject ***ptr)
{
    struct store *s = &deque->s;
    size_t p = s->first + Py_SIZE(deque);
    if (make_room_right(deque) < 0) {
        return -1;
    }
    *ptr = &s->rightblock->data[p & BLOCKMASK];
    return Py_MIN(n, BLOCKLEN - (Py_ssize_t)(p & BLOCKMASK));
}

/* Likewise on the left, with *ptr pointing to the rightmost place. */
static inline Py_ssize_t
room_left(dequeobject *deque, Py_ssize_t n, PyObject ***ptr)
{
    struct store *s = &deque->s;
    size_t p = s->first - 1;
    if (make_room_left(deque) < 0) {
        return -1;
    }
    *ptr = &s->leftblock->data[p & BLOCKMASK];
    return Py_MIN(n, (Py_ssize_t)(p & BLOCKMASK) + 1);
}

/* Like run_right() and run_left(), for the items at the ends. */
static inline Py_ssize_t
leftmost_items(dequeobject *deque, Py_ssize_t n, PyObject ***ptr)
{
    struct store *s = &deque->s;
    size_t index = s->first & BLOCKMASK;
    *ptr = &s->leftblock->data[index];
    return Py_MIN(n, BLOCKLEN - (Py_ssize_t)index);
}

static inline Py_ssize_t
rightmost_items(dequeobject *deque, Py_ssize_t n, PyObject ***ptr)
{
    struct store *s = &deque->s;
    size_t last = s->first + Py_SIZE(deque) - 1;
    size_t index = last & BLOCKMASK;
    *ptr = &s->rightblock->data[index];
    return Py_MIN(n, (Py_ssize_t)index + 1);
}

static inline void
moved_right_to_left(dequeobject *deque, Py_ssize_t m)
{
    struct store *s = &deque->s;
    s->first -= m;
    if (((s->first + Py_SIZE(deque)) & BLOCKMASK) == 0) {
        drop_block(deque, 0);
    }
}

static inline void
moved_left_to_right(dequeobject *deque, Py_ssize_t m)
{
    struct store *s = &deque->s;
    s->first += m;
    if ((s->first & BLOCKMASK) == 0) {
        drop_block(deque, 1);
    }
}

static PyObject *
deque_new(PyTypeObject *type, PyObject *args, PyObject *kwds)
{
    dequeobject *deque = (dequeobject *)type->tp_alloc(type, 0);
    if (deque == NULL)
        return NULL;
    store_init(&deque->s);
    Py_SET_SIZE(deque, 0);
    deque->state = 0;
    deque->maxlen = -1;
    deque->weakreflist = NULL;
    return (PyObject *)deque;
}

/*[clinic input]
@critical_section
_collections.deque.pop as deque_pop

    deque: dequeobject

Remove and return the rightmost element.
[clinic start generated code]*/

static PyObject *
deque_pop_impl(dequeobject *deque)
/*[clinic end generated code: output=2e5f7890c4251f07 input=55c5b6a8ad51d72f]*/
{
    if (Py_SIZE(deque) == 0) {
        PyErr_SetString(PyExc_IndexError, "pop from an empty deque");
        return NULL;
    }
    PyObject *item = take_right(deque);
    deque->state++;
    return item;
}

/*[clinic input]
@critical_section
_collections.deque.popleft as deque_popleft

     deque: dequeobject

Remove and return the leftmost element.
[clinic start generated code]*/

static PyObject *
deque_popleft_impl(dequeobject *deque)
/*[clinic end generated code: output=62b154897097ff68 input=1571ce88fe3053de]*/
{
    if (Py_SIZE(deque) == 0) {
        PyErr_SetString(PyExc_IndexError, "pop from an empty deque");
        return NULL;
    }
    PyObject *item = take_left(deque);
    deque->state++;
    return item;
}

/* The deque's size limit is d.maxlen.  The limit can be zero or positive.
 * If there is no limit, then d.maxlen == -1.
 *
 * When a deque is at its limit, append() and friends first take an item off
 * the opposite end, so that a bounded deque never needs room for more than
 * maxlen items.  The old item is only released once the deque is consistent.
 */

static inline Py_ALWAYS_INLINE int
deque_append_lock_held(dequeobject *deque, PyObject *item, Py_ssize_t maxlen)
{
    PyObject *olditem = NULL;
    if ((size_t)Py_SIZE(deque) >= (size_t)maxlen) {
        if (Py_SIZE(deque) == 0) {
            deque->state++;
            Py_DECREF(item);
            return 0;
        }
        olditem = take_left(deque);
    }
    if (make_room_right(deque) < 0) {
        /* Only without a limit, or if there was no block to reuse. */
        Py_XDECREF(olditem);
        Py_DECREF(item);
        return -1;
    }
    put_right(deque, item);
    deque->state++;
    Py_XDECREF(olditem);
    return 0;
}

/*[clinic input]
@critical_section
_collections.deque.append as deque_append

    deque: dequeobject
    item: object
    /

Add an element to the right side of the deque.
[clinic start generated code]*/

static PyObject *
deque_append_impl(dequeobject *deque, PyObject *item)
/*[clinic end generated code: output=9c7bcb8b599c6362 input=b0eeeb09b9f5cf18]*/
{
    if (deque_append_lock_held(deque, Py_NewRef(item), deque->maxlen) < 0)
        return NULL;
    Py_RETURN_NONE;
}

static inline Py_ALWAYS_INLINE int
deque_appendleft_lock_held(dequeobject *deque, PyObject *item,
                           Py_ssize_t maxlen)
{
    PyObject *olditem = NULL;
    if ((size_t)Py_SIZE(deque) >= (size_t)maxlen) {
        if (Py_SIZE(deque) == 0) {
            deque->state++;
            Py_DECREF(item);
            return 0;
        }
        olditem = take_right(deque);
    }
    if (make_room_left(deque) < 0) {
        /* Only without a limit, or if there was no block to reuse. */
        Py_XDECREF(olditem);
        Py_DECREF(item);
        return -1;
    }
    put_left(deque, item);
    deque->state++;
    Py_XDECREF(olditem);
    return 0;
}

/*[clinic input]
@critical_section
_collections.deque.appendleft as deque_appendleft

    deque: dequeobject
    item: object
    /

Add an element to the left side of the deque.
[clinic start generated code]*/

static PyObject *
deque_appendleft_impl(dequeobject *deque, PyObject *item)
/*[clinic end generated code: output=9a192edbcd0f20db input=236c2fbceaf08e14]*/
{
    if (deque_appendleft_lock_held(deque, Py_NewRef(item), deque->maxlen) < 0)
        return NULL;
    Py_RETURN_NONE;
}

static PyObject*
finalize_iterator(PyObject *it)
{
    if (PyErr_Occurred()) {
        if (PyErr_ExceptionMatches(PyExc_StopIteration))
            PyErr_Clear();
        else {
            Py_DECREF(it);
            return NULL;
        }
    }
    Py_DECREF(it);
    Py_RETURN_NONE;
}

/* Run an iterator to exhaustion.  Shortcut for
   the extend/extendleft methods when maxlen == 0. */
static PyObject*
consume_iterator(PyObject *it)
{
    PyObject *(*iternext)(PyObject *);
    PyObject *item;

    iternext = *Py_TYPE(it)->tp_iternext;
    while ((item = iternext(it)) != NULL) {
        Py_DECREF(item);
    }
    return finalize_iterator(it);
}

/*[clinic input]
@critical_section
_collections.deque.extend as deque_extend

    deque: dequeobject
    iterable: object
    /

Extend the right side of the deque with elements from the iterable.
[clinic start generated code]*/

static PyObject *
deque_extend_impl(dequeobject *deque, PyObject *iterable)
/*[clinic end generated code: output=8b5ffa57ce82d980 input=85861954127c81da]*/
{
    PyObject *it, *item;
    PyObject *(*iternext)(PyObject *);
    Py_ssize_t maxlen = deque->maxlen;

    /* Handle case where id(deque) == id(iterable) */
    if ((PyObject *)deque == iterable) {
        PyObject *result;
        PyObject *s = PySequence_List(iterable);
        if (s == NULL)
            return NULL;
        result = deque_extend((PyObject*)deque, s);
        Py_DECREF(s);
        return result;
    }

    it = PyObject_GetIter(iterable);
    if (it == NULL)
        return NULL;

    if (maxlen == 0)
        return consume_iterator(it);

    /* Space saving heuristic.  Start filling from the left */
    if (prefer_start(deque, 1) < 0) {
        Py_DECREF(it);
        return NULL;
    }

    iternext = *Py_TYPE(it)->tp_iternext;
    while ((item = iternext(it)) != NULL) {
        if (deque_append_lock_held(deque, item, maxlen) == -1) {
            Py_DECREF(it);
            return NULL;
        }
    }
    return finalize_iterator(it);
}

/*[clinic input]
@critical_section
_collections.deque.extendleft as deque_extendleft

    deque: dequeobject
    iterable: object
    /

Extend the left side of the deque with elements from the iterable.
[clinic start generated code]*/

static PyObject *
deque_extendleft_impl(dequeobject *deque, PyObject *iterable)
/*[clinic end generated code: output=ba44191aa8e35a26 input=640dabd086115689]*/
{
    PyObject *it, *item;
    PyObject *(*iternext)(PyObject *);
    Py_ssize_t maxlen = deque->maxlen;

    /* Handle case where id(deque) == id(iterable) */
    if ((PyObject *)deque == iterable) {
        PyObject *result;
        PyObject *s = PySequence_List(iterable);
        if (s == NULL)
            return NULL;
        result = deque_extendleft_impl(deque, s);
        Py_DECREF(s);
        return result;
    }

    it = PyObject_GetIter(iterable);
    if (it == NULL)
        return NULL;

    if (maxlen == 0)
        return consume_iterator(it);

    /* Space saving heuristic.  Start filling from the right */
    if (prefer_start(deque, BLOCKLEN - 1) < 0) {
        Py_DECREF(it);
        return NULL;
    }

    iternext = *Py_TYPE(it)->tp_iternext;
    while ((item = iternext(it)) != NULL) {
        if (deque_appendleft_lock_held(deque, item, maxlen) == -1) {
            Py_DECREF(it);
            return NULL;
        }
    }
    return finalize_iterator(it);
}

static PyObject *
deque_inplace_concat(PyObject *self, PyObject *other)
{
    dequeobject *deque = dequeobject_CAST(self);
    PyObject *result;

    // deque_extend is thread-safe
    result = deque_extend((PyObject*)deque, other);
    if (result == NULL)
        return result;
    Py_INCREF(deque);
    Py_DECREF(result);
    return (PyObject *)deque;
}

/*[clinic input]
@critical_section
_collections.deque.copy as deque_copy

    deque: dequeobject

Return a shallow copy of a deque.
[clinic start generated code]*/

static PyObject *
deque_copy_impl(dequeobject *deque)
/*[clinic end generated code: output=6409b3d1ad2898b5 input=51d2ed1a23bab5e2]*/
{
    PyObject *result;
    dequeobject *old_deque = deque;
    collections_state *state = find_module_state_by_def(Py_TYPE(deque));
    if (Py_IS_TYPE(deque, state->deque_type)) {
        dequeobject *new_deque;
        Py_ssize_t n = Py_SIZE(deque);

        new_deque = (dequeobject *)deque_new(state->deque_type, NULL, NULL);
        if (new_deque == NULL)
            return NULL;
        new_deque->maxlen = old_deque->maxlen;

        /* This is safe because the caller holds the deque lock and
         * the new deque is not yet visible to other threads.
         */
        if (n > 0) {
            if (prefer_start(new_deque, 1) < 0) {
                Py_DECREF(new_deque);
                return NULL;
            }
            size_t seq = old_deque->s.first;
            PyObject **ptr;
            while (n > 0) {
                Py_ssize_t m = run_right(&old_deque->s, seq, n, &ptr);
                seq += m;
                n -= m;
                for (Py_ssize_t i = 0; i < m; i++) {
                    if (make_room_right(new_deque) < 0) {
                        Py_DECREF(new_deque);
                        return NULL;
                    }
                    put_right(new_deque, Py_NewRef(ptr[i]));
                }
            }
        }
        return (PyObject *)new_deque;
    }
    if (old_deque->maxlen < 0)
        result = PyObject_CallOneArg((PyObject *)(Py_TYPE(deque)),
                                     (PyObject *)deque);
    else
        result = PyObject_CallFunction((PyObject *)(Py_TYPE(deque)), "On",
                                       deque, old_deque->maxlen, NULL);
    if (result != NULL && !PyObject_TypeCheck(result, state->deque_type)) {
        PyErr_Format(PyExc_TypeError,
                     "%.200s() must return a deque, not %.200s",
                     Py_TYPE(deque)->tp_name, Py_TYPE(result)->tp_name);
        Py_DECREF(result);
        return NULL;
    }
    return result;
}

/*[clinic input]
@critical_section
_collections.deque.__copy__ as deque___copy__ = _collections.deque.copy

Return a shallow copy of a deque.
[clinic start generated code]*/

static PyObject *
deque___copy___impl(dequeobject *deque)
/*[clinic end generated code: output=7c5821504342bf23 input=f5464036f9686a55]*/
{
    return deque_copy_impl(deque);
}

/*[clinic input]
@critical_section
_collections.deque.__add__ as deque_concat

    deque: dequeobject
    other: object
    /
[clinic start generated code]*/

static PyObject *
deque_concat_impl(dequeobject *deque, PyObject *other)
/*[clinic end generated code: output=fa6c28f7752f0b28 input=1816c51a4c6c4f05]*/
{
    PyObject *new_deque, *result;
    int rv;

    collections_state *state = find_module_state_by_def(Py_TYPE(deque));
    rv = PyObject_IsInstance(other, (PyObject *)state->deque_type);
    if (rv <= 0) {
        if (rv == 0) {
            PyErr_Format(PyExc_TypeError,
                         "can only concatenate deque (not \"%.200s\") to deque",
                         Py_TYPE(other)->tp_name);
        }
        return NULL;
    }

    new_deque = deque_copy_impl(deque);
    if (new_deque == NULL)
        return NULL;

    // It's safe to not acquire the per-object lock for new_deque; it's
    // invisible to other threads.
    result = deque_extend_impl((dequeobject *)new_deque, other);
    if (result == NULL) {
        Py_DECREF(new_deque);
        return NULL;
    }
    Py_DECREF(result);
    return new_deque;
}

/* Give up n items and all memory.  Nobody else may see the store anymore,
   because this can run arbitrary code. */
static void
store_release(struct store *s, Py_ssize_t n)
{
    size_t seq = s->first;
    PyObject **ptr;
    for (Py_ssize_t left = n; left > 0; ) {
        Py_ssize_t m = run_right(s, seq, left, &ptr);
        for (Py_ssize_t i = 0; i < m; i++) {
            Py_DECREF(ptr[i]);
        }
        seq += m;
        left -= m;
    }
    store_free(s, n);
}

static int
deque_clear(PyObject *self)
{
    dequeobject *deque = dequeobject_CAST(self);
    Py_ssize_t n = Py_SIZE(deque);

    if (n == 0)
        return 0;

    /* During the process of clearing a deque, decrefs can cause the
       deque to mutate.  To avoid fatal confusion, we have to make the
       deque empty before releasing the items and never refer to
       anything via deque->ref while doing so.  (This is the same
       technique used for clearing lists, sets, and dicts.) */
    struct store old;
    store_move(&old, &deque->s);
    Py_SET_SIZE(deque, 0);
    deque->state++;

    store_release(&old, n);
    return 0;
}

/*[clinic input]
@critical_section
_collections.deque.clear as deque_clearmethod

    deque: dequeobject

Remove all elements from the deque.
[clinic start generated code]*/

static PyObject *
deque_clearmethod_impl(dequeobject *deque)
/*[clinic end generated code: output=79b2513e097615c1 input=3a22e9605d20c5e9]*/
{
    (void)deque_clear((PyObject *)deque);
    Py_RETURN_NONE;
}

/*[clinic input]
@critical_section
_collections.deque.__imul__ as deque_inplace_repeat

    deque: dequeobject
    n: Py_ssize_t
    /
[clinic start generated code]*/

static PyObject *
deque_inplace_repeat_impl(dequeobject *deque, Py_ssize_t n)
/*[clinic end generated code: output=e9052495a8eb46f9 input=0ebbaedad03b8abf]*/
{
    Py_ssize_t i, size;
    PyObject *seq;
    PyObject *rv;

    size = Py_SIZE(deque);
    if (size == 0 || n == 1) {
        return Py_NewRef(deque);
    }

    if (n <= 0) {
        (void)deque_clear((PyObject *)deque);
        return Py_NewRef(deque);
    }

    if (size == 1) {
        /* common case, repeating a single element */
        PyObject *item = *item_slot(&deque->s, deque->s.first);

        if (deque->maxlen >= 0 && n > deque->maxlen)
            n = deque->maxlen;

        deque->state++;
        for (i = 0; i < n - 1; i++) {
            if (make_room_right(deque) < 0) {
                return NULL;
            }
            put_right(deque, Py_NewRef(item));
        }
        return Py_NewRef(deque);
    }

    if ((size_t)size > PY_SSIZE_T_MAX / (size_t)n) {
        return PyErr_NoMemory();
    }

    seq = PySequence_List((PyObject *)deque);
    if (seq == NULL)
        return seq;

    /* Reduce the number of repetitions when maxlen would be exceeded */
    if (deque->maxlen >= 0 && n * size > deque->maxlen)
        n = (deque->maxlen + size - 1) / size;

    for (i = 0 ; i < n-1 ; i++) {
        rv = deque_extend_impl(deque, seq);
        if (rv == NULL) {
            Py_DECREF(seq);
            return NULL;
        }
        Py_DECREF(rv);
    }
    Py_INCREF(deque);
    Py_DECREF(seq);
    return (PyObject *)deque;
}

static PyObject *
deque_repeat(PyObject *self, Py_ssize_t n)
{
    dequeobject *deque = dequeobject_CAST(self);
    dequeobject *new_deque;
    PyObject *rv;

    Py_BEGIN_CRITICAL_SECTION(deque);
    new_deque = (dequeobject *)deque_copy_impl(deque);
    Py_END_CRITICAL_SECTION();
    if (new_deque == NULL)
        return NULL;
    // It's safe to not acquire the per-object lock for new_deque; it's
    // invisible to other threads.
    rv = deque_inplace_repeat_impl(new_deque, n);
    Py_DECREF(new_deque);
    return rv;
}

static int
_deque_rotate(dequeobject *deque, Py_ssize_t n)
{
    Py_ssize_t len = Py_SIZE(deque), halflen = len >> 1;

    if (len <= 1)
        return 0;
    if (n > halflen || n < -halflen) {
        n %= len;
        if (n > halflen)
            n -= len;
        else if (n < -halflen)
            n += len;
    }
    deque->state++;
    /* It is tempting to use memcpy(), but moving just one item is the most
       common case. */
    while (n > 0) {
        PyObject **src, **dest;
        Py_ssize_t m = room_left(deque, n, &dest);
        if (m < 0)
            return -1;
        m = rightmost_items(deque, m, &src);
        for (Py_ssize_t i = 0; i < m; i++) {
            dest[-i] = src[-i];
        }
        moved_right_to_left(deque, m);
        n -= m;
    }
    while (n < 0) {
        PyObject **src, **dest;
        Py_ssize_t m = room_right(deque, -n, &dest);
        if (m < 0)
            return -1;
        m = leftmost_items(deque, m, &src);
        for (Py_ssize_t i = 0; i < m; i++) {
            dest[i] = src[i];
        }
        moved_left_to_right(deque, m);
        n += m;
    }
    return 0;
}

/*[clinic input]
@permit_long_summary
@critical_section
_collections.deque.rotate as deque_rotate

    deque: dequeobject
    n: Py_ssize_t = 1
    /

Rotate the deque n steps to the right.  If n is negative, rotates left.
[clinic start generated code]*/

static PyObject *
deque_rotate_impl(dequeobject *deque, Py_ssize_t n)
/*[clinic end generated code: output=96c2402a371eb15d input=3543c3b2297de8f1]*/
{
    if (!_deque_rotate(deque, n))
        Py_RETURN_NONE;
    return NULL;
}

/*[clinic input]
@critical_section
_collections.deque.reverse as deque_reverse

    deque: dequeobject

Reverse *IN PLACE*.
[clinic start generated code]*/

static PyObject *
deque_reverse_impl(dequeobject *deque)
/*[clinic end generated code: output=bdeebc2cf8c1f064 input=26f4167fd623027f]*/
{
    size_t lo = deque->s.first;
    size_t hi = lo + Py_SIZE(deque) - 1;

    for (Py_ssize_t n = Py_SIZE(deque) >> 1; n > 0; n--, lo++, hi--) {
        PyObject **left = item_slot(&deque->s, lo);
        PyObject **right = item_slot(&deque->s, hi);
        PyObject *tmp = *left;
        *left = *right;
        *right = tmp;
    }
    Py_RETURN_NONE;
}

/*[clinic input]
@critical_section
_collections.deque.count as deque_count

    deque: dequeobject
    value as v: object
    /

Return number of occurrences of value.
[clinic start generated code]*/

static PyObject *
deque_count_impl(dequeobject *deque, PyObject *v)
/*[clinic end generated code: output=2ca26c49b6ab0400 input=4ef67ef2b34dc1fc]*/
{
    PyObject **ptr;
    Py_ssize_t run = 0;
    size_t seq = deque->s.first;
    Py_ssize_t n = Py_SIZE(deque);
    Py_ssize_t count = 0;
    size_t start_state = deque->state;
    PyObject *item;
    int cmp;

    while (--n >= 0) {
        if (run == 0) {
            run = run_right(&deque->s, seq, n + 1, &ptr);
            seq += run;
        }
        run--;
        item = Py_NewRef(*ptr++);
        cmp = PyObject_RichCompareBool(item, v, Py_EQ);
        Py_DECREF(item);
        if (cmp < 0)
            return NULL;
        count += cmp;

        if (start_state != deque->state) {
            PyErr_SetString(PyExc_RuntimeError,
                            "deque mutated during iteration");
            return NULL;
        }

    }
    return PyLong_FromSsize_t(count);
}

/*[clinic input]
@critical_section
_collections.deque.__contains__ as deque_contains
    deque: dequeobject
    v: object
    /
[clinic start generated code]*/

static int
deque_contains_impl(dequeobject *deque, PyObject *v)
/*[clinic end generated code: output=5e7718757d3063bf input=8dd115a2cdaf0f23]*/
{
    PyObject **ptr;
    Py_ssize_t run = 0;
    size_t seq = deque->s.first;
    Py_ssize_t n = Py_SIZE(deque);
    size_t start_state = deque->state;
    PyObject *item;
    int cmp;

    while (--n >= 0) {
        if (run == 0) {
            run = run_right(&deque->s, seq, n + 1, &ptr);
            seq += run;
        }
        run--;
        item = Py_NewRef(*ptr++);
        cmp = PyObject_RichCompareBool(item, v, Py_EQ);
        Py_DECREF(item);
        if (cmp) {
            return cmp;
        }
        if (start_state != deque->state) {
            PyErr_SetString(PyExc_RuntimeError,
                            "deque mutated during iteration");
            return -1;
        }
    }
    return 0;
}

static Py_ssize_t
deque_len(PyObject *self)
{
    PyVarObject *deque = _PyVarObject_CAST(self);
    return FT_ATOMIC_LOAD_SSIZE(deque->ob_size);
}

/*[clinic input]
@critical_section
@text_signature "($self, value, [start, [stop]])"
_collections.deque.index as deque_index

    deque: dequeobject
    value as v: object
    start: object(converter='_PyEval_SliceIndexNotNone', type='Py_ssize_t', c_default='0') = NULL
    stop: object(converter='_PyEval_SliceIndexNotNone', type='Py_ssize_t', c_default='PY_SSIZE_T_MAX') = NULL
    /

Return first index of value.

Raises ValueError if the value is not present.
[clinic start generated code]*/

static PyObject *
deque_index_impl(dequeobject *deque, PyObject *v, Py_ssize_t start,
                 Py_ssize_t stop)
/*[clinic end generated code: output=df45132753175ef9 input=1c3b19632cf3484f]*/
{
    Py_ssize_t n;
    PyObject *item;
    PyObject **ptr;
    Py_ssize_t run = 0;
    size_t seq = deque->s.first;
    size_t start_state = deque->state;
    int cmp;
    Py_ssize_t size = Py_SIZE(deque);

    if (start < 0) {
        start += size;
        if (start < 0)
            start = 0;
    }
    if (stop < 0) {
        stop += size;
        if (stop < 0)
            stop = 0;
    }
    if (stop > size)
        stop = size;
    if (start > stop)
        start = stop;
    assert(0 <= start && start <= stop && stop <= size);

    seq += start;
    n = stop - start;
    while (--n >= 0) {
        if (run == 0) {
            run = run_right(&deque->s, seq, n + 1, &ptr);
            seq += run;
        }
        run--;
        item = Py_NewRef(*ptr++);
        cmp = PyObject_RichCompareBool(item, v, Py_EQ);
        Py_DECREF(item);
        if (cmp > 0)
            return PyLong_FromSsize_t(stop - n - 1);
        if (cmp < 0)
            return NULL;
        if (start_state != deque->state) {
            PyErr_SetString(PyExc_RuntimeError,
                            "deque mutated during iteration");
            return NULL;
        }
    }
    PyErr_SetString(PyExc_ValueError, "deque.index(x): x not in deque");
    return NULL;
}

/*[clinic input]
@critical_section
_collections.deque.insert as deque_insert

    deque: dequeobject
    index: Py_ssize_t
    value: object
    /

Insert value before index.
[clinic start generated code]*/

static PyObject *
deque_insert_impl(dequeobject *deque, Py_ssize_t index, PyObject *value)
/*[clinic end generated code: output=ef4d2c15d5532b80 input=dbee706586cc9cde]*/
{
    Py_ssize_t n = Py_SIZE(deque);

    if ((size_t)n >= (size_t)deque->maxlen) {
        PyErr_SetString(PyExc_IndexError, "deque already at its maximum size");
        return NULL;
    }
    if (index >= n)
        return deque_append_impl(deque, value);
    if (index <= -n || index == 0)
        return deque_appendleft_impl(deque, value);
    if (index < 0)
        index += n;

    /* Move the shorter side by one. */
    if (index <= n >> 1) {
        if (make_room_left(deque) < 0)
            return NULL;
        put_left(deque, NULL);
        shift_left(&deque->s, deque->s.first + 1, index);
    }
    else {
        if (make_room_right(deque) < 0)
            return NULL;
        shift_right(&deque->s, deque->s.first + index, n - index);
        Py_SET_SIZE(deque, n + 1);
    }
    *item_slot(&deque->s, deque->s.first + index) = Py_NewRef(value);
    deque->state++;
    Py_RETURN_NONE;
}

static int
valid_index(Py_ssize_t i, Py_ssize_t limit)
{
    /* The cast to size_t lets us use just a single comparison
       to check whether i is in the range: 0 <= i < limit */
    return (size_t) i < (size_t) limit;
}

/*[clinic input]
@critical_section
_collections.deque.__getitem__ as deque_item
    deque: dequeobject
    i: Py_ssize_t
    /
[clinic start generated code]*/

static PyObject *
deque_item_impl(dequeobject *deque, Py_ssize_t i)
/*[clinic end generated code: output=52e62af1427d61ef input=89f14f06b29122a1]*/
{
    if (!valid_index(i, Py_SIZE(deque))) {
        PyErr_SetString(PyExc_IndexError, "deque index out of range");
        return NULL;
    }
    return Py_NewRef(*item_slot(&deque->s, deque->s.first + i));
}

static int
deque_del_item(dequeobject *deque, Py_ssize_t i)
{
    Py_ssize_t n = Py_SIZE(deque);
    size_t first = deque->s.first;

    assert (i >= 0 && i < n);
    PyObject *item = *item_slot(&deque->s, first + i);
    if (i < n >> 1) {
        shift_right(&deque->s, first, i);
        (void)take_left(deque);
    }
    else {
        shift_left(&deque->s, first + i + 1, n - i - 1);
        (void)take_right(deque);
    }
    deque->state++;
    Py_DECREF(item);
    return 0;
}

/*[clinic input]
@critical_section
_collections.deque.remove as deque_remove

    deque: dequeobject
    value: object
    /

Remove first occurrence of value.
[clinic start generated code]*/

static PyObject *
deque_remove_impl(dequeobject *deque, PyObject *value)
/*[clinic end generated code: output=54cff28b8ef78c5b input=60eb3f8aa4de532a]*/
{
    PyObject *item;
    PyObject **ptr;
    Py_ssize_t run = 0;
    Py_ssize_t i, n = Py_SIZE(deque);
    size_t seq = deque->s.first;
    size_t start_state = deque->state;
    int cmp, rv;

    for (i = 0 ; i < n; i++) {
        if (run == 0) {
            run = run_right(&deque->s, seq, n - i, &ptr);
            seq += run;
        }
        run--;
        item = Py_NewRef(*ptr++);
        cmp = PyObject_RichCompareBool(item, value, Py_EQ);
        Py_DECREF(item);
        if (cmp < 0) {
            return NULL;
        }
        if (start_state != deque->state) {
            PyErr_SetString(PyExc_IndexError,
                            "deque mutated during iteration");
            return NULL;
        }
        if (cmp > 0) {
            break;
        }
    }
    if (i == n) {
        PyErr_SetString(PyExc_ValueError, "deque.remove(x): x not in deque");
        return NULL;
    }
    rv = deque_del_item(deque, i);
    if (rv == -1) {
        return NULL;
    }
    Py_RETURN_NONE;
}

/*[clinic input]
@critical_section
_collections.deque.__setitem__ as deque_ass_item

    deque: dequeobject
    i: Py_ssize_t
    v: object
    /
[clinic start generated code]*/

static int
deque_ass_item_impl(dequeobject *deque, Py_ssize_t i, PyObject *v)
/*[clinic end generated code: output=28739a830dc69ab1 input=b767e1a4972fa537]*/
{
    if (!valid_index(i, Py_SIZE(deque))) {
        PyErr_SetString(PyExc_IndexError, "deque index out of range");
        return -1;
    }
    if (v == NULL)
        return deque_del_item(deque, i);

    PyObject **slot = item_slot(&deque->s, deque->s.first + i);
    Py_SETREF(*slot, Py_NewRef(v));
    return 0;
}

static void
deque_dealloc(PyObject *self)
{
    dequeobject *deque = dequeobject_CAST(self);
    PyTypeObject *tp = Py_TYPE(deque);

    PyObject_GC_UnTrack(deque);
    FT_CLEAR_WEAKREFS(self, deque->weakreflist);
    store_release(&deque->s, Py_SIZE(deque));
    tp->tp_free(deque);
    Py_DECREF(tp);
}

static int
deque_traverse(PyObject *self, visitproc visit, void *arg)
{
    dequeobject *deque = dequeobject_CAST(self);
    Py_VISIT(Py_TYPE(deque));

    size_t seq = deque->s.first;
    Py_ssize_t n = Py_SIZE(deque);
    PyObject **ptr;
    while (n > 0) {
        Py_ssize_t m = run_right(&deque->s, seq, n, &ptr);
        for (Py_ssize_t i = 0; i < m; i++) {
            Py_VISIT(ptr[i]);
        }
        seq += m;
        n -= m;
    }
    return 0;
}

/*[clinic input]
_collections.deque.__reduce__ as deque___reduce__

    deque: dequeobject

Return state information for pickling.
[clinic start generated code]*/

static PyObject *
deque___reduce___impl(dequeobject *deque)
/*[clinic end generated code: output=cb85d9e0b7d2c5ad input=991a933a5bc7a526]*/
{
    PyObject *state, *it;

    state = _PyObject_GetState((PyObject *)deque);
    if (state == NULL) {
        return NULL;
    }

    it = PyObject_GetIter((PyObject *)deque);
    if (it == NULL) {
        Py_DECREF(state);
        return NULL;
    }

    // It's safe to access deque->maxlen here without holding the per object
    // lock for deque; deque->maxlen is only assigned during construction.
    if (deque->maxlen < 0) {
        return Py_BuildValue("O()NN", Py_TYPE(deque), state, it);
    }
    else {
        return Py_BuildValue("O(()n)NN", Py_TYPE(deque), deque->maxlen, state, it);
    }
}

PyDoc_STRVAR(reduce_doc, "Return state information for pickling.");

static PyObject *
deque_repr(PyObject *deque)
{
    PyObject *aslist, *result;
    int i;

    i = Py_ReprEnter(deque);
    if (i != 0) {
        if (i < 0)
            return NULL;
        return PyUnicode_FromString("[...]");
    }

    aslist = PySequence_List(deque);
    if (aslist == NULL) {
        Py_ReprLeave(deque);
        return NULL;
    }
    Py_ssize_t maxlen = dequeobject_CAST(deque)->maxlen;
    if (maxlen >= 0)
        result = PyUnicode_FromFormat("%s(%R, maxlen=%zd)",
                                      _PyType_Name(Py_TYPE(deque)), aslist,
                                      maxlen);
    else
        result = PyUnicode_FromFormat("%s(%R)",
                                      _PyType_Name(Py_TYPE(deque)), aslist);
    Py_ReprLeave(deque);
    Py_DECREF(aslist);
    return result;
}

static PyObject *
deque_richcompare(PyObject *v, PyObject *w, int op)
{
    PyObject *it1=NULL, *it2=NULL, *x, *y;
    Py_ssize_t vs, ws;
    int b, cmp=-1;

    collections_state *state = find_module_state_by_def(Py_TYPE(v));
    if (!PyObject_TypeCheck(v, state->deque_type) ||
        !PyObject_TypeCheck(w, state->deque_type)) {
        Py_RETURN_NOTIMPLEMENTED;
    }

    /* Shortcuts */
    vs = Py_SIZE(v);
    ws = Py_SIZE(w);
    if (op == Py_EQ) {
        if (v == w)
            Py_RETURN_TRUE;
        if (vs != ws)
            Py_RETURN_FALSE;
    }
    if (op == Py_NE) {
        if (v == w)
            Py_RETURN_FALSE;
        if (vs != ws)
            Py_RETURN_TRUE;
    }

    /* Search for the first index where items are different */
    it1 = PyObject_GetIter(v);
    if (it1 == NULL)
        goto done;
    it2 = PyObject_GetIter(w);
    if (it2 == NULL)
        goto done;
    for (;;) {
        x = PyIter_Next(it1);
        if (x == NULL && PyErr_Occurred())
            goto done;
        y = PyIter_Next(it2);
        if (x == NULL || y == NULL)
            break;
        b = PyObject_RichCompareBool(x, y, Py_EQ);
        if (b == 0) {
            cmp = PyObject_RichCompareBool(x, y, op);
            Py_DECREF(x);
            Py_DECREF(y);
            goto done;
        }
        Py_DECREF(x);
        Py_DECREF(y);
        if (b < 0)
            goto done;
    }
    /* We reached the end of one deque or both */
    Py_XDECREF(x);
    Py_XDECREF(y);
    if (PyErr_Occurred())
        goto done;
    switch (op) {
    case Py_LT: cmp = y != NULL; break;  /* if w was longer */
    case Py_LE: cmp = x == NULL; break;  /* if v was not longer */
    case Py_EQ: cmp = x == y;    break;  /* if we reached the end of both */
    case Py_NE: cmp = x != y;    break;  /* if one deque continues */
    case Py_GT: cmp = x != NULL; break;  /* if v was longer */
    case Py_GE: cmp = y == NULL; break;  /* if w was not longer */
    }

done:
    Py_XDECREF(it1);
    Py_XDECREF(it2);
    if (cmp == 1)
        Py_RETURN_TRUE;
    if (cmp == 0)
        Py_RETURN_FALSE;
    return NULL;
}

/*[clinic input]
@critical_section
@text_signature "([iterable[, maxlen]])"
_collections.deque.__init__ as deque_init

    deque: dequeobject
    iterable: object = NULL
    maxlen as maxlenobj: object = NULL

A list-like sequence optimized for data accesses near its endpoints.
[clinic start generated code]*/

static int
deque_init_impl(dequeobject *deque, PyObject *iterable, PyObject *maxlenobj)
/*[clinic end generated code: output=7084a39d71218dcd input=2b9e37af1fd73143]*/
{
    Py_ssize_t maxlen = -1;
    if (maxlenobj != NULL && maxlenobj != Py_None) {
        maxlen = PyLong_AsSsize_t(maxlenobj);
        if (maxlen == -1 && PyErr_Occurred())
            return -1;
        if (maxlen < 0) {
            PyErr_SetString(PyExc_ValueError, "maxlen must be non-negative");
            return -1;
        }
    }
    deque->maxlen = maxlen;
    if (Py_SIZE(deque) > 0)
        (void)deque_clear((PyObject *)deque);
    if (iterable != NULL) {
        PyObject *rv = deque_extend_impl(deque, iterable);
        if (rv == NULL)
            return -1;
        Py_DECREF(rv);
    }
    return 0;
}

/*[clinic input]
@critical_section
_collections.deque.__sizeof__ as deque___sizeof__

    deque: dequeobject

Return the size of the deque in memory, in bytes.
[clinic start generated code]*/

static PyObject *
deque___sizeof___impl(dequeobject *deque)
/*[clinic end generated code: output=4d36e9fb4f30bbaf input=762312f2d4813535]*/
{
    size_t res = _PyObject_SIZE(Py_TYPE(deque));
    res += store_size(&deque->s, Py_SIZE(deque));
    return PyLong_FromSize_t(res);
}

static PyObject *
deque_get_maxlen(PyObject *self, void *Py_UNUSED(closure))
{
    dequeobject *deque = dequeobject_CAST(self);
    if (deque->maxlen < 0)
        Py_RETURN_NONE;
    return PyLong_FromSsize_t(deque->maxlen);
}

static PyObject *deque_reviter(dequeobject *deque);

/*[clinic input]
_collections.deque.__reversed__ as deque___reversed__

    deque: dequeobject

Return a reverse iterator over the deque.
[clinic start generated code]*/

static PyObject *
deque___reversed___impl(dequeobject *deque)
/*[clinic end generated code: output=3e7e7e715883cf2e input=3d494c25a6fe5c7e]*/
{
    return deque_reviter(deque);
}

/* deque object ********************************************************/

static PyGetSetDef deque_getset[] = {
    {"maxlen", deque_get_maxlen, NULL,
     "maximum size of a deque or None if unbounded"},
    {0}
};

static PyObject *deque_iter(PyObject *deque);

static PyMethodDef deque_methods[] = {
    DEQUE_APPEND_METHODDEF
    DEQUE_APPENDLEFT_METHODDEF
    DEQUE_CLEARMETHOD_METHODDEF
    DEQUE___COPY___METHODDEF
    DEQUE_COPY_METHODDEF
    DEQUE_COUNT_METHODDEF
    DEQUE_EXTEND_METHODDEF
    DEQUE_EXTENDLEFT_METHODDEF
    DEQUE_INDEX_METHODDEF
    DEQUE_INSERT_METHODDEF
    DEQUE_POP_METHODDEF
    DEQUE_POPLEFT_METHODDEF
    DEQUE___REDUCE___METHODDEF
    DEQUE_REMOVE_METHODDEF
    DEQUE___REVERSED___METHODDEF
    DEQUE_REVERSE_METHODDEF
    DEQUE_ROTATE_METHODDEF
    DEQUE___SIZEOF___METHODDEF
    {"__class_getitem__",       Py_GenericAlias,
    METH_O|METH_CLASS,          PyDoc_STR("deques are generic over the type of their contents")},
    {NULL,              NULL}   /* sentinel */
};

static PyMemberDef deque_members[] = {
    {"__weaklistoffset__", Py_T_PYSSIZET, offsetof(dequeobject, weakreflist), Py_READONLY},
    {NULL},
};

static PyType_Slot deque_slots[] = {
    {Py_tp_dealloc, deque_dealloc},
    {Py_tp_repr, deque_repr},
    {Py_tp_hash, PyObject_HashNotImplemented},
    {Py_tp_getattro, PyObject_GenericGetAttr},
    {Py_tp_doc, (void *)deque_init__doc__},
    {Py_tp_traverse, deque_traverse},
    {Py_tp_clear, deque_clear},
    {Py_tp_richcompare, deque_richcompare},
    {Py_tp_iter, deque_iter},
    {Py_tp_getset, deque_getset},
    {Py_tp_init, deque_init},
    {Py_tp_alloc, PyType_GenericAlloc},
    {Py_tp_new, deque_new},
    {Py_tp_free, PyObject_GC_Del},
    {Py_tp_methods, deque_methods},
    {Py_tp_members, deque_members},

    // Sequence protocol
    {Py_sq_length, deque_len},
    {Py_sq_concat, deque_concat},
    {Py_sq_repeat, deque_repeat},
    {Py_sq_item, deque_item},
    {Py_sq_ass_item, deque_ass_item},
    {Py_sq_contains, deque_contains},
    {Py_sq_inplace_concat, deque_inplace_concat},
    {Py_sq_inplace_repeat, deque_inplace_repeat},
    {0, NULL},
};

static PyType_Spec deque_spec = {
    .name = "collections.deque",
    .basicsize = sizeof(dequeobject),
    .flags = (Py_TPFLAGS_DEFAULT | Py_TPFLAGS_BASETYPE |
              Py_TPFLAGS_HAVE_GC | Py_TPFLAGS_SEQUENCE |
              Py_TPFLAGS_IMMUTABLETYPE),
    .slots = deque_slots,
};

/*********************** Deque Iterator **************************/

static PyObject *
deque_iter(PyObject *self)
{
    dequeiterobject *it;
    dequeobject *deque = dequeobject_CAST(self);

    collections_state *state = find_module_state_by_def(Py_TYPE(deque));
    it = PyObject_GC_New(dequeiterobject, state->dequeiter_type);
    if (it == NULL)
        return NULL;
    Py_BEGIN_CRITICAL_SECTION(deque);
    it->run = 0;
    it->seq = deque->s.first;
    it->deque = (dequeobject*)Py_NewRef(deque);
    it->state = deque->state;
    it->counter = Py_SIZE(deque);
    Py_END_CRITICAL_SECTION();
    PyObject_GC_Track(it);
    return (PyObject *)it;
}

static int
dequeiter_traverse(PyObject *op, visitproc visit, void *arg)
{
    dequeiterobject *dio = dequeiterobject_CAST(op);
    Py_VISIT(Py_TYPE(dio));
    Py_VISIT(dio->deque);
    return 0;
}

static int
dequeiter_clear(PyObject *op)
{
    dequeiterobject *dio = dequeiterobject_CAST(op);
    Py_CLEAR(dio->deque);
    return 0;
}

static void
dequeiter_dealloc(PyObject *dio)
{
    /* bpo-31095: UnTrack is needed before calling any callbacks */
    PyTypeObject *tp = Py_TYPE(dio);
    PyObject_GC_UnTrack(dio);
    (void)dequeiter_clear(dio);
    PyObject_GC_Del(dio);
    Py_DECREF(tp);
}

// Both __next__ wrappers can read it->deque before locking the iterator
// because the reference is set at construction and stays fixed during use.
/*[clinic input]
@critical_section it dequeiterobject_CAST(it)->deque
_collections._deque_iterator.__next__ as dequeiter_next

    it: self(type="dequeiterobject *")
[clinic start generated code]*/

static PyObject *
dequeiter_next_impl(dequeiterobject *it)
/*[clinic end generated code: output=8bd86854a345a553 input=e26bfc181a0e5fdf]*/
{
    PyObject *item;

    if (it->deque->state != it->state) {
        it->counter = 0;
        PyErr_SetString(PyExc_RuntimeError,
                        "deque mutated during iteration");
        return NULL;
    }
    if (it->counter == 0)
        return NULL;

    if (it->run == 0) {
        it->run = run_right(&it->deque->s, it->seq, it->counter, &it->ptr);
        it->seq += it->run;
    }
    item = *it->ptr++;
    it->run--;
    it->counter--;
    return Py_NewRef(item);
}

static PyObject *
dequeiter_new(PyTypeObject *type, PyObject *args, PyObject *kwds)
{
    Py_ssize_t i, index=0;
    PyObject *deque;
    dequeiterobject *it;
    collections_state *state = get_module_state_by_cls(type);
    if (!PyArg_ParseTuple(args, "O!|n", state->deque_type, &deque, &index))
        return NULL;
    assert(type == state->dequeiter_type);

    it = (dequeiterobject*)deque_iter(deque);
    if (!it)
        return NULL;
    /* consume items from the queue */
    for(i=0; i<index; i++) {
        PyObject *item = dequeiter_next((PyObject *)it);
        if (item) {
            Py_DECREF(item);
        } else {
            /*
             * It's safe to read directly from it without acquiring the
             * per-object lock; the iterator isn't visible to any other threads
             * yet.
             */
            if (it->counter) {
                Py_DECREF(it);
                return NULL;
            } else
                break;
        }
    }
    return (PyObject*)it;
}

static PyObject *
dequeiter_len(PyObject *op, PyObject *Py_UNUSED(dummy))
{
    dequeiterobject *it = dequeiterobject_CAST(op);
    Py_ssize_t len = FT_ATOMIC_LOAD_SSIZE(it->counter);
    return PyLong_FromSsize_t(len);
}

PyDoc_STRVAR(length_hint_doc, "Private method returning an estimate of len(list(it)).");

static PyObject *
dequeiter_reduce(PyObject *op, PyObject *Py_UNUSED(dummy))
{
    dequeiterobject *it = dequeiterobject_CAST(op);
    PyTypeObject *ty = Py_TYPE(it);
    // It's safe to access it->deque without holding the per-object lock for it
    // here; it->deque is only assigned during construction of it.
    dequeobject *deque = it->deque;
    Py_ssize_t size, counter;
    Py_BEGIN_CRITICAL_SECTION2(it, deque);
    size = Py_SIZE(deque);
    counter = it->counter;
    Py_END_CRITICAL_SECTION2();
    return Py_BuildValue("O(On)", ty, deque, size - counter);
}

static PyMethodDef dequeiter_methods[] = {
    {"__length_hint__", dequeiter_len, METH_NOARGS, length_hint_doc},
    {"__reduce__", dequeiter_reduce, METH_NOARGS, reduce_doc},
    {NULL,              NULL}           /* sentinel */
};

static PyType_Slot dequeiter_slots[] = {
    {Py_tp_dealloc, dequeiter_dealloc},
    {Py_tp_getattro, PyObject_GenericGetAttr},
    {Py_tp_traverse, dequeiter_traverse},
    {Py_tp_clear, dequeiter_clear},
    {Py_tp_iter, PyObject_SelfIter},
    {Py_tp_iternext, dequeiter_next},
    {Py_tp_methods, dequeiter_methods},
    {Py_tp_new, dequeiter_new},
    {0, NULL},
};

static PyType_Spec dequeiter_spec = {
    .name = "collections._deque_iterator",
    .basicsize = sizeof(dequeiterobject),
    .flags = (Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC |
              Py_TPFLAGS_IMMUTABLETYPE),
    .slots = dequeiter_slots,
};

/*********************** Deque Reverse Iterator **************************/

static PyObject *
deque_reviter(dequeobject *deque)
{
    dequeiterobject *it;
    collections_state *state = find_module_state_by_def(Py_TYPE(deque));

    it = PyObject_GC_New(dequeiterobject, state->dequereviter_type);
    if (it == NULL)
        return NULL;
    Py_BEGIN_CRITICAL_SECTION(deque);
    it->run = 0;
    it->seq = deque->s.first + Py_SIZE(deque) - 1;
    it->deque = (dequeobject*)Py_NewRef(deque);
    it->state = deque->state;
    it->counter = Py_SIZE(deque);
    Py_END_CRITICAL_SECTION();
    PyObject_GC_Track(it);
    return (PyObject *)it;
}

/*[clinic input]
@critical_section it dequeiterobject_CAST(it)->deque
_collections._deque_reverse_iterator.__next__ as dequereviter_next

    it: self(type="dequeiterobject *")
[clinic start generated code]*/

static PyObject *
dequereviter_next_impl(dequeiterobject *it)
/*[clinic end generated code: output=c5a32b01ff4dfd58 input=c01e5821e8240afb]*/
{
    PyObject *item;
    if (it->counter == 0)
        return NULL;

    if (it->deque->state != it->state) {
        it->counter = 0;
        PyErr_SetString(PyExc_RuntimeError,
                        "deque mutated during iteration");
        return NULL;
    }

    if (it->run == 0) {
        it->run = run_left(&it->deque->s, it->seq, it->counter, &it->ptr);
        it->seq -= it->run;
    }
    item = *it->ptr--;
    it->run--;
    it->counter--;
    return Py_NewRef(item);
}

static PyObject *
dequereviter_new(PyTypeObject *type, PyObject *args, PyObject *kwds)
{
    Py_ssize_t i, index=0;
    PyObject *deque;
    dequeiterobject *it;
    collections_state *state = get_module_state_by_cls(type);
    if (!PyArg_ParseTuple(args, "O!|n", state->deque_type, &deque, &index))
        return NULL;
    assert(type == state->dequereviter_type);

    it = (dequeiterobject *)deque_reviter((dequeobject *)deque);
    if (!it)
        return NULL;
    /* consume items from the queue */
    for(i=0; i<index; i++) {
        PyObject *item = dequereviter_next((PyObject *)it);
        if (item) {
            Py_DECREF(item);
        } else {
            /*
             * It's safe to read directly from it without acquiring the
             * per-object lock; the iterator isn't visible to any other threads
             * yet.
             */
            if (it->counter) {
                Py_DECREF(it);
                return NULL;
            } else
                break;
        }
    }
    return (PyObject*)it;
}

static PyType_Slot dequereviter_slots[] = {
    {Py_tp_dealloc, dequeiter_dealloc},
    {Py_tp_getattro, PyObject_GenericGetAttr},
    {Py_tp_traverse, dequeiter_traverse},
    {Py_tp_clear, dequeiter_clear},
    {Py_tp_iter, PyObject_SelfIter},
    {Py_tp_iternext, dequereviter_next},
    {Py_tp_methods, dequeiter_methods},
    {Py_tp_new, dequereviter_new},
    {0, NULL},
};

static PyType_Spec dequereviter_spec = {
    .name = "collections._deque_reverse_iterator",
    .basicsize = sizeof(dequeiterobject),
    .flags = (Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC |
              Py_TPFLAGS_IMMUTABLETYPE),
    .slots = dequereviter_slots,
};

/* defaultdict type *********************************************************/

typedef struct {
    PyDictObject dict;
    PyObject *default_factory;
} defdictobject;

#define defdictobject_CAST(op)  ((defdictobject *)(op))

static PyType_Spec defdict_spec;

PyDoc_STRVAR(defdict_missing_doc,
"__missing__(key) # Called by __getitem__ for missing key; pseudo-code:\n\
  if self.default_factory is None: raise KeyError((key,))\n\
  self[key] = value = self.default_factory()\n\
  return value\n\
");

static PyObject *
defdict_missing(PyObject *op, PyObject *key)
{
    defdictobject *dd = defdictobject_CAST(op);
    PyObject *factory = dd->default_factory;
    PyObject *value;
    if (factory == NULL || factory == Py_None) {
        /* XXX Call dict.__missing__(key) */
        PyObject *tup;
        tup = PyTuple_Pack(1, key);
        if (!tup) return NULL;
        PyErr_SetObject(PyExc_KeyError, tup);
        Py_DECREF(tup);
        return NULL;
    }
    value = _PyObject_CallNoArgs(factory);
    if (value == NULL)
        return value;
    PyObject *result = NULL;
    (void)PyDict_SetDefaultRef(op, key, value, &result);
    // 'result' is NULL, or a strong reference to 'value' or 'op[key]'
    Py_DECREF(value);
    return result;
}

static inline PyObject*
new_defdict(PyObject *op, PyObject *arg)
{
    defdictobject *dd = defdictobject_CAST(op);
    return PyObject_CallFunctionObjArgs((PyObject*)Py_TYPE(dd),
        dd->default_factory ? dd->default_factory : Py_None, arg, NULL);
}

PyDoc_STRVAR(defdict_copy_doc, "D.copy() -> a shallow copy of D.");

static PyObject *
defdict_copy(PyObject *op, PyObject *Py_UNUSED(dummy))
{
    /* This calls the object's class.  That only works for subclasses
       whose class constructor has the same signature.  Subclasses that
       define a different constructor signature must override copy().
    */
    return new_defdict(op, op);
}

static PyObject *
defdict_reduce(PyObject *op, PyObject *Py_UNUSED(dummy))
{
    /* __reduce__ must return a 5-tuple as follows:

       - factory function
       - tuple of args for the factory function
       - additional state (here None)
       - sequence iterator (here None)
       - dictionary iterator (yielding successive (key, value) pairs

       This API is used by pickle.py and copy.py.

       For this to be useful with pickle.py, the default_factory
       must be picklable; e.g., None, a built-in, or a global
       function in a module or package.

       Both shallow and deep copying are supported, but for deep
       copying, the default_factory must be deep-copyable; e.g. None,
       or a built-in (functions are not copyable at this time).

       This only works for subclasses as long as their constructor
       signature is compatible; the first argument must be the
       optional default_factory, defaulting to None.
    */
    PyObject *args;
    PyObject *items;
    PyObject *iter;
    PyObject *result;
    defdictobject *dd = defdictobject_CAST(op);

    if (dd->default_factory == NULL || dd->default_factory == Py_None)
        args = PyTuple_New(0);
    else
        args = PyTuple_Pack(1, dd->default_factory);
    if (args == NULL)
        return NULL;
    items = PyObject_CallMethodNoArgs(op, &_Py_ID(items));
    if (items == NULL) {
        Py_DECREF(args);
        return NULL;
    }
    iter = PyObject_GetIter(items);
    if (iter == NULL) {
        Py_DECREF(items);
        Py_DECREF(args);
        return NULL;
    }
    result = PyTuple_Pack(5, Py_TYPE(dd), args,
                          Py_None, Py_None, iter);
    Py_DECREF(iter);
    Py_DECREF(items);
    Py_DECREF(args);
    return result;
}


PyDoc_STRVAR(defdict_class_getitem_doc,
"defaultdicts are generic over two types, signifying (respectively) the types \
of the dictionary's keys and values");

static PyMethodDef defdict_methods[] = {
    {"__missing__", defdict_missing, METH_O,
     defdict_missing_doc},
    {"copy", defdict_copy, METH_NOARGS,
     defdict_copy_doc},
    {"__copy__", defdict_copy, METH_NOARGS,
     defdict_copy_doc},
    {"__reduce__", defdict_reduce, METH_NOARGS,
     reduce_doc},
    {"__class_getitem__", Py_GenericAlias, METH_O|METH_CLASS,
     defdict_class_getitem_doc},
    {NULL}
};

static PyMemberDef defdict_members[] = {
    {"default_factory", _Py_T_OBJECT,
     offsetof(defdictobject, default_factory), 0,
     PyDoc_STR("Factory for default value called by __missing__().")},
    {NULL}
};

static void
defdict_dealloc(PyObject *op)
{
    defdictobject *dd = defdictobject_CAST(op);
    /* bpo-31095: UnTrack is needed before calling any callbacks */
    PyTypeObject *tp = Py_TYPE(dd);
    PyObject_GC_UnTrack(dd);
    Py_CLEAR(dd->default_factory);
    PyDict_Type.tp_dealloc(op);
    Py_DECREF(tp);
}

static PyObject *
defdict_repr(PyObject *op)
{
    defdictobject *dd = defdictobject_CAST(op);
    PyObject *baserepr;
    PyObject *defrepr;
    PyObject *result;
    baserepr = PyDict_Type.tp_repr(op);
    if (baserepr == NULL)
        return NULL;
    if (dd->default_factory == NULL)
        defrepr = PyUnicode_FromString("None");
    else
    {
        int status = Py_ReprEnter(dd->default_factory);
        if (status != 0) {
            if (status < 0) {
                Py_DECREF(baserepr);
                return NULL;
            }
            defrepr = PyUnicode_FromString("...");
        }
        else {
            defrepr = PyObject_Repr(dd->default_factory);
            Py_ReprLeave(dd->default_factory);
        }
    }
    if (defrepr == NULL) {
        Py_DECREF(baserepr);
        return NULL;
    }
    result = PyUnicode_FromFormat("%s(%U, %U)",
                                  _PyType_Name(Py_TYPE(dd)),
                                  defrepr, baserepr);
    Py_DECREF(defrepr);
    Py_DECREF(baserepr);
    return result;
}

static PyObject*
defdict_or(PyObject* left, PyObject* right)
{
    PyObject *self, *other;

    int ret = PyType_GetBaseByToken(Py_TYPE(left), &defdict_spec, NULL);
    if (ret < 0) {
        return NULL;
    }
    if (ret) {
        self = left;
        other = right;
    }
    else {
        assert(PyType_GetBaseByToken(Py_TYPE(right), &defdict_spec, NULL) == 1);
        self = right;
        other = left;
    }
    if (!PyAnyDict_Check(other)) {
        Py_RETURN_NOTIMPLEMENTED;
    }
    // Like copy(), this calls the object's class.
    // Override __or__/__ror__ for subclasses with different constructors.
    PyObject *new = new_defdict(self, left);
    if (!new) {
        return NULL;
    }
    if (PyDict_Update(new, right)) {
        Py_DECREF(new);
        return NULL;
    }
    return new;
}

static int
defdict_traverse(PyObject *op, visitproc visit, void *arg)
{
    defdictobject *self = defdictobject_CAST(op);
    Py_VISIT(Py_TYPE(self));
    Py_VISIT(self->default_factory);
    return PyDict_Type.tp_traverse(op, visit, arg);
}

static int
defdict_tp_clear(PyObject *op)
{
    defdictobject *dd = defdictobject_CAST(op);
    Py_CLEAR(dd->default_factory);
    return PyDict_Type.tp_clear(op);
}

/*[clinic input]
@vectorcall
_collections.defaultdict.__init__ as defdict_init
    default_factory: object = None
    /
    *args: tuple
    **kwargs: dict
[clinic start generated code]*/

static int
defdict_init_impl(PyObject *self, PyObject *default_factory, PyObject *args,
                  PyObject *kwargs)
/*[clinic end generated code: output=af68ec37fc3b209b input=3809f9457f1187f1]*/
{
    defdictobject *dd = defdictobject_CAST(self);
    PyObject *olddefault = dd->default_factory;
    PyObject *newargs;
    int result;

    if (!PyCallable_Check(default_factory) && default_factory != Py_None) {
        PyErr_SetString(PyExc_TypeError,
                        "first argument must be callable or None");
        return -1;
    }
    newargs = Py_NewRef(args);

    dd->default_factory = Py_NewRef(default_factory);
    result = PyDict_Type.tp_init(self, newargs, kwargs);
    Py_DECREF(newargs);
    Py_XDECREF(olddefault);
    return result;
}

PyDoc_STRVAR(defdict_doc,
"defaultdict(default_factory=None, /, [...]) --> dict with default factory\n\
\n\
The default factory is called without arguments to produce\n\
a new value when a key is not present, in __getitem__ only.\n\
A defaultdict compares equal to a dict with the same items.\n\
All remaining arguments are treated the same as if they were\n\
passed to the dict constructor, including keyword arguments.\n\
");

/* See comment in xxsubtype.c */
#define DEFERRED_ADDRESS(ADDR) 0

static PyType_Slot defdict_slots[] = {
    {Py_tp_token, Py_TP_USE_SPEC},
    {Py_tp_dealloc, defdict_dealloc},
    {Py_tp_repr, defdict_repr},
    {Py_nb_or, defdict_or},
    {Py_tp_getattro, PyObject_GenericGetAttr},
    {Py_tp_doc, (void *)defdict_doc},
    {Py_tp_traverse, defdict_traverse},
    {Py_tp_clear, defdict_tp_clear},
    {Py_tp_methods, defdict_methods},
    {Py_tp_members, defdict_members},
    {Py_tp_init, defdict_init},
    {Py_tp_vectorcall, defdict_vectorcall},
    {Py_tp_alloc, PyType_GenericAlloc},
    {Py_tp_free, PyObject_GC_Del},
    {0, NULL},
};

static PyType_Spec defdict_spec = {
    .name = "collections.defaultdict",
    .basicsize = sizeof(defdictobject),
    .flags = (Py_TPFLAGS_DEFAULT | Py_TPFLAGS_BASETYPE | Py_TPFLAGS_HAVE_GC |
              Py_TPFLAGS_IMMUTABLETYPE),
    .slots = defdict_slots,
};

/* helper function for Counter  *********************************************/

/* Fast path advantages:
       1. Eliminate double hashing
          (by re-using the same hash for both the get and set)
       2. Avoid argument overhead of PyObject_CallFunctionObjArgs
          (argument tuple creation and parsing)
       3. Avoid indirection through a bound method object
          (creates another argument tuple)
       4. Avoid initial increment from zero
          (reuse an existing one-object instead)
*/
static int
_count_elements_dict_lock_held(PyDictObject *mapping, PyObject *it)
{
    _Py_CRITICAL_SECTION_ASSERT_OBJECT_LOCKED(mapping);
    PyObject *one = _PyLong_GetOne();  // borrowed reference

    while (1) {
        Py_hash_t hash;
        PyObject *oldval;
        int status;

        PyObject *key = PyIter_Next(it);
        if (key == NULL) {
            return PyErr_Occurred() ? -1 : 0;
        }

        hash = _PyObject_HashDictKey(key);
        if (hash == -1) {
            Py_DECREF(key);
            return -1;
        }

        int found = _PyDict_GetItemRef_KnownHash_LockHeld(mapping, key, hash,
                                                          &oldval);
        if (found < 0) {
            Py_DECREF(key);
            return -1;
        }
        if (found == 0) {
            status = _PyDict_SetItem_KnownHash_LockHeld(mapping, key, one,
                                                        hash);
        }
        else {
            PyObject *newval = PyNumber_Add(oldval, one);
            Py_DECREF(oldval);
            if (newval == NULL) {
                Py_DECREF(key);
                return -1;
            }
            status = _PyDict_SetItem_KnownHash_LockHeld(mapping, key, newval,
                                                        hash);
            Py_DECREF(newval);
        }
        Py_DECREF(key);
        if (status < 0) {
            return -1;
        }
    }
}

/*[clinic input]
_collections._count_elements

    mapping: object
    iterable: object
    /

Count elements in the iterable, updating the mapping
[clinic start generated code]*/

static PyObject *
_collections__count_elements_impl(PyObject *module, PyObject *mapping,
                                  PyObject *iterable)
/*[clinic end generated code: output=7e0c1789636b3d8f input=e79fad04534a0b45]*/
{
    PyObject *it, *oldval;
    PyObject *key = NULL;
    PyObject *bound_get = NULL;
    PyObject *mapping_get;
    PyObject *dict_get;
    PyObject *mapping_setitem;
    PyObject *dict_setitem;
    PyObject *one = _PyLong_GetOne();  // borrowed reference

    it = PyObject_GetIter(iterable);
    if (it == NULL)
        return NULL;

    /* Only take the fast path when get() and __setitem__()
     * have not been overridden.
     */
    mapping_get = _PyType_LookupRef(Py_TYPE(mapping), &_Py_ID(get));
    dict_get = _PyType_Lookup(&PyDict_Type, &_Py_ID(get));
    mapping_setitem = _PyType_LookupRef(Py_TYPE(mapping), &_Py_ID(__setitem__));
    dict_setitem = _PyType_Lookup(&PyDict_Type, &_Py_ID(__setitem__));

    if (mapping_get != NULL && mapping_get == dict_get &&
        mapping_setitem != NULL && mapping_setitem == dict_setitem &&
        PyDict_Check(mapping))
    {
        int status;
        Py_BEGIN_CRITICAL_SECTION(mapping);
        status = _count_elements_dict_lock_held((PyDictObject *)mapping, it);
        Py_END_CRITICAL_SECTION();
        if (status < 0) {
            goto done;
        }
    }
    else {
        bound_get = PyObject_GetAttr(mapping, &_Py_ID(get));
        if (bound_get == NULL)
            goto done;

        PyObject *zero = _PyLong_GetZero();  // borrowed reference
        while (1) {
            key = PyIter_Next(it);
            if (key == NULL)
                break;
            oldval = PyObject_CallFunctionObjArgs(bound_get, key, zero, NULL);
            if (oldval == NULL)
                break;
            PyObject *newval;
            if (oldval == zero) {
                newval = Py_NewRef(one);
            } else {
                newval = PyNumber_Add(oldval, one);
            }
            Py_DECREF(oldval);
            if (newval == NULL)
                break;
            int status = PyObject_SetItem(mapping, key, newval);
            Py_DECREF(newval);
            if (status < 0)
                break;
            Py_DECREF(key);
        }
    }

done:
    Py_XDECREF(mapping_get);
    Py_XDECREF(mapping_setitem);
    Py_DECREF(it);
    Py_XDECREF(key);
    Py_XDECREF(bound_get);
    if (PyErr_Occurred())
        return NULL;
    Py_RETURN_NONE;
}

/* Helper function for namedtuple() ************************************/

typedef struct {
    PyObject_HEAD
    Py_ssize_t index;
    PyObject* doc;
} _tuplegetterobject;

#define tuplegetterobject_CAST(op)  ((_tuplegetterobject *)(op))

/*[clinic input]
@classmethod
_tuplegetter.__new__ as tuplegetter_new

    index: Py_ssize_t
    doc: object
    /
[clinic start generated code]*/

static PyObject *
tuplegetter_new_impl(PyTypeObject *type, Py_ssize_t index, PyObject *doc)
/*[clinic end generated code: output=014be444ad80263f input=87c576a5bdbc0bbb]*/
{
    _tuplegetterobject* self;
    self = (_tuplegetterobject *)type->tp_alloc(type, 0);
    if (self == NULL) {
        return NULL;
    }
    self->index = index;
    self->doc = Py_NewRef(doc);
    return (PyObject *)self;
}

static PyObject *
tuplegetter_descr_get(PyObject *self, PyObject *obj, PyObject *type)
{
    Py_ssize_t index = tuplegetterobject_CAST(self)->index;
    PyObject *result;

    if (obj == NULL) {
        return Py_NewRef(self);
    }
    if (!PyTuple_Check(obj)) {
        if (obj == Py_None) {
            return Py_NewRef(self);
        }
        PyErr_Format(PyExc_TypeError,
                     "descriptor for index '%zd' for tuple subclasses "
                     "doesn't apply to '%s' object",
                     index,
                     Py_TYPE(obj)->tp_name);
        return NULL;
    }

    if (!valid_index(index, PyTuple_GET_SIZE(obj))) {
        PyErr_SetString(PyExc_IndexError, "tuple index out of range");
        return NULL;
    }

    result = PyTuple_GET_ITEM(obj, index);
    return Py_NewRef(result);
}

static int
tuplegetter_descr_set(PyObject *self, PyObject *obj, PyObject *value)
{
    if (value == NULL) {
        PyErr_SetString(PyExc_AttributeError, "can't delete attribute");
    } else {
        PyErr_SetString(PyExc_AttributeError, "can't set attribute");
    }
    return -1;
}

static int
tuplegetter_traverse(PyObject *self, visitproc visit, void *arg)
{
    _tuplegetterobject *tuplegetter = tuplegetterobject_CAST(self);
    Py_VISIT(Py_TYPE(tuplegetter));
    Py_VISIT(tuplegetter->doc);
    return 0;
}

static int
tuplegetter_clear(PyObject *self)
{
    _tuplegetterobject *tuplegetter = tuplegetterobject_CAST(self);
    Py_CLEAR(tuplegetter->doc);
    return 0;
}

static void
tuplegetter_dealloc(PyObject *self)
{
    PyTypeObject *tp = Py_TYPE(self);
    PyObject_GC_UnTrack(self);
    (void)tuplegetter_clear(self);
    tp->tp_free(self);
    Py_DECREF(tp);
}

static PyObject*
tuplegetter_reduce(PyObject *op, PyObject *Py_UNUSED(dummy))
{
    _tuplegetterobject *self = tuplegetterobject_CAST(op);
    return Py_BuildValue("(O(nO))", (PyObject *)Py_TYPE(self),
                         self->index, self->doc);
}

static PyObject*
tuplegetter_repr(PyObject *op)
{
    _tuplegetterobject *self = tuplegetterobject_CAST(op);
    return PyUnicode_FromFormat("%s(%zd, %R)",
                                _PyType_Name(Py_TYPE(self)),
                                self->index, self->doc);
}

static PyMemberDef tuplegetter_members[] = {
    {"__doc__",  _Py_T_OBJECT, offsetof(_tuplegetterobject, doc), 0},
    {0}
};

static PyMethodDef tuplegetter_methods[] = {
    {"__reduce__", tuplegetter_reduce, METH_NOARGS, NULL},
    {NULL},
};

static PyType_Slot tuplegetter_slots[] = {
    {Py_tp_dealloc, tuplegetter_dealloc},
    {Py_tp_repr, tuplegetter_repr},
    {Py_tp_traverse, tuplegetter_traverse},
    {Py_tp_clear, tuplegetter_clear},
    {Py_tp_methods, tuplegetter_methods},
    {Py_tp_members, tuplegetter_members},
    {Py_tp_descr_get, tuplegetter_descr_get},
    {Py_tp_descr_set, tuplegetter_descr_set},
    {Py_tp_new, tuplegetter_new},
    {0, NULL},
};

static PyType_Spec tuplegetter_spec = {
    .name = "collections._tuplegetter",
    .basicsize = sizeof(_tuplegetterobject),
    .flags = (Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_GC |
              Py_TPFLAGS_IMMUTABLETYPE),
    .slots = tuplegetter_slots,
};

/* module level code ********************************************************/

static int
collections_traverse(PyObject *mod, visitproc visit, void *arg)
{
    collections_state *state = get_module_state(mod);
    Py_VISIT(state->deque_type);
    Py_VISIT(state->defdict_type);
    Py_VISIT(state->dequeiter_type);
    Py_VISIT(state->dequereviter_type);
    Py_VISIT(state->tuplegetter_type);
    return 0;
}

static int
collections_clear(PyObject *mod)
{
    collections_state *state = get_module_state(mod);
    Py_CLEAR(state->deque_type);
    Py_CLEAR(state->defdict_type);
    Py_CLEAR(state->dequeiter_type);
    Py_CLEAR(state->dequereviter_type);
    Py_CLEAR(state->tuplegetter_type);
    return 0;
}

static void
collections_free(void *module)
{
    (void)collections_clear((PyObject *)module);
}

PyDoc_STRVAR(collections_doc,
"High performance data structures.\n\
- deque:        ordered collection accessible from endpoints only\n\
- defaultdict:  dict subclass with a default value factory\n\
");

static struct PyMethodDef collections_methods[] = {
    _COLLECTIONS__COUNT_ELEMENTS_METHODDEF
    {NULL,       NULL}          /* sentinel */
};

#define ADD_TYPE(MOD, SPEC, TYPE, BASE) do {                        \
    TYPE = (PyTypeObject *)PyType_FromMetaclass(NULL, MOD, SPEC,    \
                                                (PyObject *)BASE);  \
    if (TYPE == NULL) {                                             \
        return -1;                                                  \
    }                                                               \
    if (PyModule_AddType(MOD, TYPE) < 0) {                          \
        return -1;                                                  \
    }                                                               \
} while (0)

static int
collections_exec(PyObject *module) {
    collections_state *state = get_module_state(module);
    ADD_TYPE(module, &deque_spec, state->deque_type, NULL);
    ADD_TYPE(module, &defdict_spec, state->defdict_type, &PyDict_Type);
    ADD_TYPE(module, &dequeiter_spec, state->dequeiter_type, NULL);
    ADD_TYPE(module, &dequereviter_spec, state->dequereviter_type, NULL);
    ADD_TYPE(module, &tuplegetter_spec, state->tuplegetter_type, NULL);

    if (PyModule_AddType(module, &PyODict_Type) < 0) {
        return -1;
    }

    return 0;
}

#undef ADD_TYPE

static struct PyModuleDef_Slot collections_slots[] = {
    _Py_ABI_SLOT,
    {Py_mod_exec, collections_exec},
    {Py_mod_multiple_interpreters, Py_MOD_PER_INTERPRETER_GIL_SUPPORTED},
    {Py_mod_gil, Py_MOD_GIL_NOT_USED},
    {0, NULL}
};

static struct PyModuleDef _collectionsmodule = {
    .m_base = PyModuleDef_HEAD_INIT,
    .m_name = "_collections",
    .m_doc = collections_doc,
    .m_size = sizeof(collections_state),
    .m_methods = collections_methods,
    .m_slots = collections_slots,
    .m_traverse = collections_traverse,
    .m_clear = collections_clear,
    .m_free = collections_free,
};

PyMODINIT_FUNC
PyInit__collections(void)
{
    return PyModuleDef_Init(&_collectionsmodule);
}
