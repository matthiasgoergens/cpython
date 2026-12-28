"""Cross-type numeric hash invariants, checked against a pure-Python reference.

Run with the interpreter under test.  Exits non-zero on the first mismatch.
"""
import math
import random
import sys
from decimal import Decimal
from fractions import Fraction

P = sys.hash_info.modulus
INF = sys.hash_info.inf


def ref_hash(m, n):
    """hash of the rational m/n, as documented in 'Hashing of numeric types'."""
    while n % P == 0 and m % P == 0:
        m, n = m // P, n // P
    if n % P == 0:
        h = INF
    else:
        h = (abs(m) % P) * pow(n, P - 2, P) % P
    if m < 0:
        h = -h
    return -2 if h == -1 else h


def check(label, got, want, value):
    if got != want:
        sys.exit(f"MISMATCH {label}: value={value!r} got={got} want={want} P={P}")


def main():
    r = random.Random()          # deliberately unseeded: new cases every run
    n = 0
    ints = [0, 1, -1, 2, -2, P - 1, P, P + 1, -P, 2 * P, 2**60 - 1, 2**60, 2**61 - 1,
            2**61, 2**63, 2**64, -(2**64), 5 * (2**61 - 1), 2**1024, -(2**4000) + 17]
    ints += [r.getrandbits(r.choice((20, 59, 60, 61, 62, 64, 90, 120, 128, 300, 5000)))
             * r.choice((1, -1)) for _ in range(20_000)]
    for i in ints:
        check("int", hash(i), ref_hash(i, 1), i); n += 1
        check("Fraction(int)", hash(Fraction(i)), hash(i), i)
        check("Decimal(int)", hash(Decimal(i)), hash(i), i)
        if abs(i) < 2**1023:
            f = float(i)
            check("float(int)", hash(f), hash(int(f)), f)

    floats = [0.0, -0.0, 0.5, -0.5, 0.1, 1.0, 3.0, 1e300, -1e300, 5e-324, 2.5e-320,
              sys.float_info.max, sys.float_info.min, 2.0**60, 2.0**61, 2.0**-1074]
    floats += [math.ldexp(1.0, e) for e in range(-1074, 1024)]
    floats += [math.ldexp(r.random(), r.randint(-1080, 1024)) * r.choice((1, -1))
               for _ in range(50_000)]
    floats += [float(r.getrandbits(53)) for _ in range(5_000)]
    for f in floats:
        num, den = f.as_integer_ratio()
        check("float", hash(f), ref_hash(num, den), f); n += 1
        check("Fraction(float)", hash(Fraction(f)), hash(f), f)
        check("Decimal(float)", hash(Decimal(f)), hash(f), f)
        check("complex(float, 0)", hash(complex(f, 0.0)), hash(f), f)

    for _ in range(20_000):
        a = r.getrandbits(r.choice((10, 64, 200))) * r.choice((1, -1))
        b = r.getrandbits(r.choice((10, 64, 200))) + 1
        q = Fraction(a, b)
        check("Fraction", hash(q), ref_hash(q.numerator, q.denominator), q); n += 1
        e = r.randint(-400, 400)
        d = Decimal(a).scaleb(e)
        dn, dd = d.as_integer_ratio()
        check("Decimal", hash(d), ref_hash(dn, dd), d); n += 1

    check("Fraction(1, P)", hash(Fraction(1, P)), INF, "1/P")
    check("inf", hash(float("inf")), INF, "inf")
    check("-inf", hash(float("-inf")), -INF, "-inf")
    check("Decimal inf", hash(Decimal("Infinity")), INF, "Decimal inf")
    check("True", hash(True), 1, True)
    check("-1", hash(-1), -2, -1)
    assert 2**60 <= P < 2**61 or P == 2**61 - 1, P
    print(f"ok: {n} values checked, modulus {P}")


if __name__ == "__main__":
    main()
