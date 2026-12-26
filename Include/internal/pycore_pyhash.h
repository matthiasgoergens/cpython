#ifndef Py_INTERNAL_PYHASH_H
#define Py_INTERNAL_PYHASH_H

#ifndef Py_BUILD_CORE
#  error "this header requires Py_BUILD_CORE define"
#endif

// Similar to Py_HashPointer(), but don't replace -1 with -2.
static inline Py_hash_t
_Py_HashPointerRaw(const void *ptr)
{
    uintptr_t x = (uintptr_t)ptr;
    Py_BUILD_ASSERT(sizeof(x) == sizeof(ptr));

    // Bottom 3 or 4 bits are likely to be 0; rotate x by 4 to the right
    // to avoid excessive hash collisions for dicts and sets.
    x = (x >> 4) | (x << (8 * sizeof(uintptr_t) - 4));

    Py_BUILD_ASSERT(sizeof(x) == sizeof(Py_hash_t));
    return (Py_hash_t)x;
}

/* Hash secret
 *
 * memory layout on 64 bit systems
 *   cccccccc cccccccc cccccccc  uc -- unsigned char[24]
 *   pppppppp ssssssss ........  fnv -- two Py_hash_t
 *   k0k0k0k0 k1k1k1k1 ........  siphash -- two uint64_t
 *   ........ ........ ssssssss  djbx33a -- 16 bytes padding + one Py_hash_t
 *   eeeeeeee eeeeeeee eeeeeeee  pyexpat XML hash salt
 *
 * memory layout on 32 bit systems
 *   cccccccc cccccccc cccccccc  uc
 *   ppppssss ........ ........  fnv -- two Py_hash_t
 *   k0k0k0k0 k1k1k1k1 ........  siphash -- two uint64_t (*)
 *   ........ ........ ssss....  djbx33a -- 16 bytes padding + one Py_hash_t
 *   eeeeeeee eeeeeeee eeee....  pyexpat XML hash salt
 *
 * (*) The siphash member may not be available on 32 bit platforms without
 *     an unsigned int64 data type.
 */
typedef union {
    /* ensure 24 bytes */
    unsigned char uc[24];
    /* two Py_hash_t for FNV */
    struct {
        Py_hash_t prefix;
        Py_hash_t suffix;
    } fnv;
    /* two uint64 for SipHash24 */
    struct {
        uint64_t k0;
        uint64_t k1;
    } siphash;
    /* a different (!) Py_hash_t for small string optimization */
    struct {
        unsigned char padding[16];
        Py_hash_t suffix;
    } djbx33a;
    struct {
        /* 16 bytes for XML_SetHashSalt16Bytes */
        uint8_t hashsalt16[16];
        /* 4/8 bytes for legacy XML_SetHashSalt */
        Py_hash_t hashsalt;
    } expat;
} _Py_HashSecret_t;

// Export for '_elementtree' shared extension
PyAPI_DATA(_Py_HashSecret_t) _Py_HashSecret;

#ifdef Py_DEBUG
extern int _Py_HashSecret_Initialized;
#endif


#ifndef MS_WINDOWS
# define _py_urandom_cache_INIT \
    { \
        .fd = -1, \
    }
#else
# define _py_urandom_cache_INIT {0}
#endif

#define pyhash_state_INIT \
    { \
        .urandom_cache = _py_urandom_cache_INIT, \
    }


extern uint64_t _Py_KeyedHash(uint64_t key, const void *src, Py_ssize_t src_sz);


/* Secret modulus for numeric hashes (prototype).
 *
 * Numeric hashes reduce modulo a prime P.  Instead of the fixed Mersenne
 * prime 2**61 - 1, P is a per-process prime with 2**60 <= P < 2**61, derived
 * from the hash secret.  With PYTHONHASHSEED=0 it is 2**61 - 1 as before.
 *
 * Only on platforms with a 128-bit integer type and a 61-bit hash modulus;
 * elsewhere the fixed modulus is kept.
 */
#if defined(__SIZEOF_INT128__) && PyHASH_BITS == 61
#  define _Py_HASH_SECRET_MODULUS 1

#define _Py_HASH_POW2_BIAS 1152   /* 18 * 64 */

typedef struct {
    uint64_t p;             /* the modulus */
    uint64_t mu;            /* floor(2**122 / p), for Barrett reduction */
    uint64_t inv10;         /* inverse of 10 modulo p (for _decimal) */
    uint64_t pow2_lo[64];   /* 2**i mod p */
    uint64_t pow2_hi[35];   /* 2**(64*i - _Py_HASH_POW2_BIAS) mod p */
} _Py_HashModulus_t;

// Export for '_decimal' shared extension
PyAPI_DATA(_Py_HashModulus_t) _Py_HashModulus;

extern void _Py_HashModulus_Init(void);

/* Reduce t modulo p.  Requires t < 2**122. */
static inline uint64_t
_Py_HashModulus_Reduce(unsigned __int128 t)
{
    uint64_t p = _Py_HashModulus.p;
    uint64_t q = (uint64_t)(((unsigned __int128)(uint64_t)(t >> 60)
                             * _Py_HashModulus.mu) >> 62);
    uint64_t r = (uint64_t)t - q * p;
    if (r >= p) {
        r -= p;
    }
    if (r >= p) {
        r -= p;
    }
    return r;
}

/* a * b modulo p.  Requires a, b < 2**61. */
static inline uint64_t
_Py_HashModulus_MulMod(uint64_t a, uint64_t b)
{
    return _Py_HashModulus_Reduce((unsigned __int128)a * b);
}
#endif  // secret modulus

#endif  // !Py_INTERNAL_PYHASH_H
