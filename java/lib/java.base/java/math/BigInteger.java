package java.math;

import java.util.Random;

// Arbitrary-precision integers: a sign and a magnitude of 32-bit limbs,
// least significant first. Schoolbook multiplication and Knuth's division.
public class BigInteger extends Number implements Comparable<BigInteger> {
    final int signum;
    final int[] mag; // little-endian, no high zero limbs; empty for zero

    public static final BigInteger ZERO = new BigInteger(0, new int[0]);
    public static final BigInteger ONE = valueOf(1);
    public static final BigInteger TWO = valueOf(2);
    public static final BigInteger TEN = valueOf(10);
    public static final BigInteger NEGATIVE_ONE = valueOf(-1);

    private static final long M = 0xFFFFFFFFL;

    private BigInteger(int signum, int[] mag) {
        int n = mag.length;
        while (n > 0 && mag[n - 1] == 0) n--;
        if (n != mag.length) mag = java.util.Arrays.copyOf(mag, n);
        this.mag = mag;
        this.signum = n == 0 ? 0 : signum;
    }

    public BigInteger(String val) {
        this(val, 10);
    }

    public BigInteger(String val, int radix) {
        if (radix < Character.MIN_RADIX || radix > Character.MAX_RADIX) throw new NumberFormatException("Radix out of range");
        int len = val.length();
        if (len == 0) throw new NumberFormatException("Zero length BigInteger");
        int sign = 1, cursor = 0;
        char c0 = val.charAt(0);
        if (c0 == '-' || c0 == '+') {
            if (c0 == '-') sign = -1;
            cursor = 1;
            if (len == 1) throw new NumberFormatException("Zero length BigInteger");
        }
        int[] m = new int[0];
        // in chunks that fit an int
        int chunk = 1;
        long chunkBase = radix;
        while (chunkBase * radix <= Integer.MAX_VALUE) {
            chunkBase *= radix;
            chunk++;
        }
        while (cursor < len) {
            int end = Math.min(len, cursor + chunk);
            long base = 1;
            long v = 0;
            for (int i = cursor; i < end; i++) {
                int d = Character.digit(val.charAt(i), radix);
                if (d < 0) throw new NumberFormatException("For input string: \"" + val + "\"" + (radix == 10 ? "" : " under radix " + radix));
                v = v * radix + d;
                base *= radix;
            }
            m = mulAdd(m, (int) base, (int) v);
            cursor = end;
        }
        BigInteger r = new BigInteger(sign, m);
        this.signum = r.signum;
        this.mag = r.mag;
    }

    public BigInteger(byte[] val) {
        this(val, 0, val.length);
    }

    public BigInteger(byte[] val, int off, int len) {
        if (len == 0) throw new NumberFormatException("Zero length BigInteger");
        boolean neg = val[off] < 0;
        int[] m = new int[(len + 3) / 4];
        for (int i = 0; i < len; i++) {
            int b = val[off + len - 1 - i] & 0xff;
            if (neg) b ^= 0xff;
            m[i / 4] |= b << (8 * (i % 4));
        }
        if (neg) {
            // two's complement: -(~x + 1)
            BigInteger r = new BigInteger(1, m).add(ONE);
            this.signum = -1;
            this.mag = r.mag;
        } else {
            BigInteger r = new BigInteger(1, m);
            this.signum = r.signum;
            this.mag = r.mag;
        }
    }

    public BigInteger(int signum, byte[] magnitude) {
        if (signum < -1 || signum > 1) throw new NumberFormatException("Invalid signum value");
        int len = magnitude.length;
        int[] m = new int[(len + 3) / 4];
        for (int i = 0; i < len; i++) m[i / 4] |= (magnitude[len - 1 - i] & 0xff) << (8 * (i % 4));
        BigInteger r = new BigInteger(1, m);
        if (r.signum != 0 && signum == 0) throw new NumberFormatException("signum-magnitude mismatch");
        this.signum = r.signum == 0 ? 0 : signum;
        this.mag = r.mag;
    }

    public BigInteger(int numBits, Random rnd) {
        if (numBits < 0) throw new IllegalArgumentException("numBits must be non-negative");
        int[] m = new int[(numBits + 31) / 32];
        for (int i = 0; i < m.length; i++) m[i] = rnd.nextInt();
        if (numBits % 32 != 0 && m.length > 0) m[m.length - 1] &= (1 << (numBits % 32)) - 1;
        BigInteger r = new BigInteger(1, m);
        this.signum = r.signum;
        this.mag = r.mag;
    }

    public static BigInteger valueOf(long val) {
        if (val == 0) return ZERO;
        int sign = val < 0 ? -1 : 1;
        long u = val < 0 ? -val : val; // MIN_VALUE stays itself, read unsigned below
        return new BigInteger(sign, new int[] {(int) u, (int) (u >>> 32)});
    }

    // m * mul + add, for small non-negative mul and add (as unsigned ints)
    private static int[] mulAdd(int[] m, int mul, int add) {
        int[] r = new int[m.length + 1];
        long carry = add & M;
        for (int i = 0; i < m.length; i++) {
            long p = (m[i] & M) * (mul & M) + carry;
            r[i] = (int) p;
            carry = p >>> 32;
        }
        r[m.length] = (int) carry;
        return r;
    }

    // --- magnitude arithmetic ---

    private static int cmpMag(int[] a, int[] b) {
        if (a.length != b.length) return a.length < b.length ? -1 : 1;
        for (int i = a.length - 1; i >= 0; i--) {
            if (a[i] != b[i]) return Integer.compareUnsigned(a[i], b[i]) < 0 ? -1 : 1;
        }
        return 0;
    }

    private static int[] addMag(int[] a, int[] b) {
        if (a.length < b.length) {
            int[] t = a;
            a = b;
            b = t;
        }
        int[] r = new int[a.length + 1];
        long carry = 0;
        for (int i = 0; i < a.length; i++) {
            long s = (a[i] & M) + (i < b.length ? b[i] & M : 0) + carry;
            r[i] = (int) s;
            carry = s >>> 32;
        }
        r[a.length] = (int) carry;
        return r;
    }

    // a - b, for a >= b
    private static int[] subMag(int[] a, int[] b) {
        int[] r = new int[a.length];
        long borrow = 0;
        for (int i = 0; i < a.length; i++) {
            long d = (a[i] & M) - (i < b.length ? b[i] & M : 0) - borrow;
            r[i] = (int) d;
            borrow = d < 0 ? 1 : 0;
        }
        return r;
    }

    private static int[] mulMag(int[] a, int[] b) {
        if (a.length == 0 || b.length == 0) return new int[0];
        int[] r = new int[a.length + b.length];
        for (int i = 0; i < a.length; i++) {
            long carry = 0;
            long ai = a[i] & M;
            if (ai == 0) continue;
            for (int j = 0; j < b.length; j++) {
                long p = ai * (b[j] & M) + (r[i + j] & M) + carry;
                r[i + j] = (int) p;
                carry = p >>> 32;
            }
            r[i + b.length] = (int) carry;
        }
        return r;
    }

    // quotient and remainder of magnitudes (Knuth, TAOCP vol. 2, 4.3.1 D)
    private static int[][] divMag(int[] u, int[] v) {
        if (v.length == 0) throw new ArithmeticException("BigInteger divide by zero");
        if (cmpMag(u, v) < 0) return new int[][] {new int[0], u.clone()};
        if (v.length == 1) {
            long d = v[0] & M;
            int[] q = new int[u.length];
            long rem = 0;
            for (int i = u.length - 1; i >= 0; i--) {
                long cur = (rem << 32) | (u[i] & M);
                q[i] = (int) Long.divideUnsigned(cur, d);
                rem = Long.remainderUnsigned(cur, d);
            }
            return new int[][] {q, new int[] {(int) rem}};
        }
        int s = Integer.numberOfLeadingZeros(v[v.length - 1]);
        int[] vn = shiftLeftMag(v, s, v.length);
        int[] un = shiftLeftMag(u, s, u.length + 1);
        int n = v.length, m = u.length - n;
        int[] q = new int[m + 1];
        long vTop = vn[n - 1] & M, vNext = vn[n - 2] & M;
        for (int j = m; j >= 0; j--) {
            long num = ((un[j + n] & M) << 32) | (un[j + n - 1] & M);
            long qhat = Long.divideUnsigned(num, vTop);
            long rhat = Long.remainderUnsigned(num, vTop);
            while (qhat >= (1L << 32) || Long.compareUnsigned(qhat * vNext, (rhat << 32) | (un[j + n - 2] & M)) > 0) {
                qhat--;
                rhat += vTop;
                if (rhat >= (1L << 32)) break;
            }
            long borrow = 0, carry = 0;
            for (int i = 0; i < n; i++) {
                long p = qhat * (vn[i] & M) + carry;
                carry = p >>> 32;
                long t = (un[i + j] & M) - (p & M) - borrow;
                un[i + j] = (int) t;
                borrow = t < 0 ? 1 : 0;
            }
            long t = (un[j + n] & M) - carry - borrow;
            un[j + n] = (int) t;
            if (t < 0) {
                // added back: qhat was one too large
                qhat--;
                long c = 0;
                for (int i = 0; i < n; i++) {
                    long sum = (un[i + j] & M) + (vn[i] & M) + c;
                    un[i + j] = (int) sum;
                    c = sum >>> 32;
                }
                un[j + n] += (int) c;
            }
            q[j] = (int) qhat;
        }
        int[] r = shiftRightMag(un, s, n);
        return new int[][] {q, r};
    }

    // a << s (s < 32), into len limbs
    private static int[] shiftLeftMag(int[] a, int s, int len) {
        int[] r = new int[len];
        if (s == 0) {
            System.arraycopy(a, 0, r, 0, Math.min(a.length, len));
            return r;
        }
        int carry = 0;
        for (int i = 0; i < a.length; i++) {
            r[i] = (a[i] << s) | carry;
            carry = a[i] >>> (32 - s);
        }
        if (a.length < len) r[a.length] = carry;
        return r;
    }

    private static int[] shiftRightMag(int[] a, int s, int len) {
        int[] r = new int[len];
        for (int i = 0; i < len; i++) {
            if (s == 0) r[i] = a[i];
            else r[i] = (a[i] >>> s) | (i + 1 < a.length ? a[i + 1] << (32 - s) : 0);
        }
        return r;
    }

    // --- arithmetic ---

    public BigInteger add(BigInteger val) {
        if (val.signum == 0) return this;
        if (signum == 0) return val;
        if (signum == val.signum) return new BigInteger(signum, addMag(mag, val.mag));
        int c = cmpMag(mag, val.mag);
        if (c == 0) return ZERO;
        return c > 0 ? new BigInteger(signum, subMag(mag, val.mag)) : new BigInteger(val.signum, subMag(val.mag, mag));
    }

    public BigInteger subtract(BigInteger val) {
        return add(val.negate());
    }

    public BigInteger multiply(BigInteger val) {
        if (signum == 0 || val.signum == 0) return ZERO;
        return new BigInteger(signum * val.signum, mulMag(mag, val.mag));
    }

    public BigInteger divide(BigInteger val) {
        int[][] qr = divMag(mag, val.mag);
        return new BigInteger(signum * val.signum, qr[0]);
    }

    public BigInteger remainder(BigInteger val) {
        int[][] qr = divMag(mag, val.mag);
        return new BigInteger(signum, qr[1]);
    }

    public BigInteger[] divideAndRemainder(BigInteger val) {
        int[][] qr = divMag(mag, val.mag);
        return new BigInteger[] {new BigInteger(signum * val.signum, qr[0]), new BigInteger(signum, qr[1])};
    }

    public BigInteger mod(BigInteger m) {
        if (m.signum <= 0) throw new ArithmeticException("BigInteger: modulus not positive");
        BigInteger r = remainder(m);
        return r.signum >= 0 ? r : r.add(m);
    }

    public BigInteger pow(int exponent) {
        if (exponent < 0) throw new ArithmeticException("Negative exponent");
        BigInteger result = ONE, base = this;
        while (exponent != 0) {
            if ((exponent & 1) != 0) result = result.multiply(base);
            exponent >>>= 1;
            if (exponent != 0) base = base.multiply(base);
        }
        return result;
    }

    public BigInteger modPow(BigInteger exponent, BigInteger m) {
        if (m.signum <= 0) throw new ArithmeticException("BigInteger: modulus not positive");
        if (exponent.signum < 0) return modInverse(m).modPow(exponent.negate(), m);
        if (m.equals(ONE)) return ZERO;
        BigInteger result = ONE, base = mod(m);
        for (int i = 0, n = exponent.bitLength(); i < n; i++) {
            if (exponent.testBit(i)) result = result.multiply(base).mod(m);
            base = base.multiply(base).mod(m);
        }
        return result;
    }

    public BigInteger modInverse(BigInteger m) {
        if (m.signum <= 0) throw new ArithmeticException("BigInteger: modulus not positive");
        if (m.equals(ONE)) return ZERO;
        BigInteger a = mod(m), b = m, x0 = ONE, x1 = ZERO;
        while (b.signum != 0) {
            BigInteger[] qr = a.divideAndRemainder(b);
            a = b;
            b = qr[1];
            BigInteger t = x0.subtract(qr[0].multiply(x1));
            x0 = x1;
            x1 = t;
        }
        if (!a.equals(ONE)) throw new ArithmeticException("BigInteger not invertible.");
        return x0.mod(m);
    }

    public BigInteger gcd(BigInteger val) {
        BigInteger a = abs(), b = val.abs();
        while (b.signum != 0) {
            BigInteger t = a.remainder(b);
            a = b;
            b = t;
        }
        return a;
    }

    public BigInteger abs() {
        return signum >= 0 ? this : negate();
    }

    public BigInteger negate() {
        return signum == 0 ? this : new BigInteger(-signum, mag);
    }

    public int signum() {
        return signum;
    }

    public BigInteger sqrt() {
        if (signum < 0) throw new ArithmeticException("Negative BigInteger");
        if (signum == 0) return ZERO;
        // Newton's method from above
        BigInteger x = ONE.shiftLeft((bitLength() + 1) / 2);
        for (;;) {
            BigInteger y = x.add(divide(x)).shiftRight(1);
            if (y.compareTo(x) >= 0) return x;
            x = y;
        }
    }

    public BigInteger[] sqrtAndRemainder() {
        BigInteger s = sqrt();
        return new BigInteger[] {s, subtract(s.multiply(s))};
    }

    public BigInteger min(BigInteger val) {
        return compareTo(val) < 0 ? this : val;
    }

    public BigInteger max(BigInteger val) {
        return compareTo(val) > 0 ? this : val;
    }

    // --- bits (two's complement semantics) ---

    // the two's complement form in n limbs
    private int[] twos(int n) {
        int[] r = new int[n];
        System.arraycopy(mag, 0, r, 0, Math.min(mag.length, n));
        if (signum < 0) {
            for (int i = 0; i < n; i++) r[i] = ~r[i];
            for (int i = 0; i < n && ++r[i] == 0; i++)
                ;
        }
        return r;
    }

    private static BigInteger fromTwos(int[] r) {
        if (r.length > 0 && r[r.length - 1] < 0) {
            int[] m = r.clone();
            for (int i = 0; i < m.length; i++) m[i] = ~m[i];
            for (int i = 0; i < m.length && ++m[i] == 0; i++)
                ;
            return new BigInteger(-1, m);
        }
        return new BigInteger(1, r);
    }

    private interface IntOp {
        int apply(int a, int b);
    }

    private BigInteger bitwise(BigInteger val, IntOp op) {
        int n = Math.max(mag.length, val.mag.length) + 1;
        int[] a = twos(n), b = val.twos(n);
        for (int i = 0; i < n; i++) a[i] = op.apply(a[i], b[i]);
        return fromTwos(a);
    }

    public BigInteger and(BigInteger val) {
        return bitwise(val, (x, y) -> x & y);
    }

    public BigInteger or(BigInteger val) {
        return bitwise(val, (x, y) -> x | y);
    }

    public BigInteger xor(BigInteger val) {
        return bitwise(val, (x, y) -> x ^ y);
    }

    public BigInteger andNot(BigInteger val) {
        return bitwise(val, (x, y) -> x & ~y);
    }

    public BigInteger not() {
        return negate().subtract(ONE);
    }

    public boolean testBit(int n) {
        if (n < 0) throw new ArithmeticException("Negative bit address");
        int[] t = twos(Math.max(mag.length, n / 32 + 1) + 1);
        return (t[n / 32] >>> (n % 32) & 1) != 0;
    }

    public BigInteger setBit(int n) {
        return or(ONE.shiftLeft(n));
    }

    public BigInteger clearBit(int n) {
        return andNot(ONE.shiftLeft(n));
    }

    public BigInteger flipBit(int n) {
        return xor(ONE.shiftLeft(n));
    }

    public int getLowestSetBit() {
        if (signum == 0) return -1;
        int i = 0;
        while (mag[i] == 0) i++;
        return i * 32 + Integer.numberOfTrailingZeros(mag[i]);
    }

    public int bitLength() {
        if (signum == 0) return 0;
        int n = (mag.length - 1) * 32 + (32 - Integer.numberOfLeadingZeros(mag[mag.length - 1]));
        if (signum < 0) {
            // a power of two needs one bit less
            boolean pow2 = Integer.bitCount(mag[mag.length - 1]) == 1;
            for (int i = 0; pow2 && i < mag.length - 1; i++) pow2 = mag[i] == 0;
            if (pow2) n--;
        }
        return n;
    }

    public int bitCount() {
        // for a negative number, the bits that differ from the sign: those of |x| - 1
        int n = 0;
        for (int x : (signum < 0 ? negate().subtract(ONE) : this).mag) n += Integer.bitCount(x);
        return n;
    }

    public BigInteger shiftLeft(int n) {
        if (signum == 0) return ZERO;
        if (n < 0) return shiftRight(-n);
        int words = n / 32, bits = n % 32;
        int[] r = new int[mag.length + words + 1];
        int[] s = shiftLeftMag(mag, bits, mag.length + 1);
        System.arraycopy(s, 0, r, words, s.length);
        return new BigInteger(signum, r);
    }

    public BigInteger shiftRight(int n) {
        if (signum == 0) return ZERO;
        if (n < 0) return shiftLeft(-n);
        if (signum < 0) {
            // floor division by 2^n
            BigInteger q = negate().subtract(ONE).shiftRight(n);
            return q.add(ONE).negate();
        }
        int words = n / 32, bits = n % 32;
        if (words >= mag.length) return ZERO;
        int[] src = java.util.Arrays.copyOfRange(mag, words, mag.length);
        return new BigInteger(1, shiftRightMag(src, bits, src.length));
    }

    // --- primes ---

    public boolean isProbablePrime(int certainty) {
        if (certainty <= 0) return true;
        BigInteger n = abs();
        if (n.compareTo(TWO) < 0) return false;
        int[] small = {2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47};
        for (int p : small) {
            BigInteger bp = valueOf(p);
            if (n.equals(bp)) return true;
            if (n.remainder(bp).signum == 0) return false;
        }
        BigInteger nm1 = n.subtract(ONE);
        int s = nm1.getLowestSetBit();
        BigInteger d = nm1.shiftRight(s);
        Random rnd = new Random(n.hashCode());
        int rounds = Math.max(12, (certainty + 1) / 2);
        for (int i = 0; i < rounds; i++) {
            BigInteger a = i < small.length ? valueOf(small[i]) : new BigInteger(n.bitLength() - 1, rnd).add(TWO);
            if (a.compareTo(nm1) >= 0) continue;
            BigInteger x = a.modPow(d, n);
            if (x.equals(ONE) || x.equals(nm1)) continue;
            boolean composite = true;
            for (int r = 1; r < s; r++) {
                x = x.multiply(x).mod(n);
                if (x.equals(nm1)) {
                    composite = false;
                    break;
                }
            }
            if (composite) return false;
        }
        return true;
    }

    public BigInteger nextProbablePrime() {
        if (signum < 0) throw new ArithmeticException("start < 0: " + this);
        BigInteger c = add(ONE);
        if (c.compareTo(TWO) <= 0) return TWO;
        if (!c.testBit(0)) c = c.add(ONE);
        while (!c.isProbablePrime(100)) c = c.add(TWO);
        return c;
    }

    public static BigInteger probablePrime(int bitLength, Random rnd) {
        if (bitLength < 2) throw new ArithmeticException("bitLength < 2");
        for (;;) {
            BigInteger c = new BigInteger(bitLength, rnd).setBit(bitLength - 1);
            if (c.isProbablePrime(100)) return c;
        }
    }

    // --- comparison and conversion ---

    public int compareTo(BigInteger val) {
        if (signum != val.signum) return signum < val.signum ? -1 : 1;
        int c = cmpMag(mag, val.mag);
        return signum >= 0 ? c : -c;
    }

    public boolean equals(Object x) {
        return x == this || (x instanceof BigInteger b && compareTo(b) == 0);
    }

    public int hashCode() {
        int h = 0;
        for (int i = mag.length - 1; i >= 0; i--) h = (int) (31 * h + (mag[i] & M));
        return h * signum;
    }

    public String toString() {
        return toString(10);
    }

    public String toString(int radix) {
        if (signum == 0) return "0";
        if (radix < Character.MIN_RADIX || radix > Character.MAX_RADIX) radix = 10;
        // by chunks of digits that fit an int
        int chunk = 1;
        long chunkBase = radix;
        while (chunkBase * radix <= Integer.MAX_VALUE) {
            chunkBase *= radix;
            chunk++;
        }
        StringBuilder sb = new StringBuilder();
        int[] m = mag.clone();
        int len = m.length;
        while (len > 0) {
            long rem = 0;
            for (int i = len - 1; i >= 0; i--) {
                long cur = (rem << 32) | (m[i] & M);
                m[i] = (int) (cur / chunkBase);
                rem = cur % chunkBase;
            }
            while (len > 0 && m[len - 1] == 0) len--;
            String part = Long.toString(rem, radix);
            sb.insert(0, part);
            if (len > 0) for (int i = part.length(); i < chunk; i++) sb.insert(0, '0');
        }
        if (signum < 0) sb.insert(0, '-');
        return sb.toString();
    }

    public byte[] toByteArray() {
        int byteLen = bitLength() / 8 + 1;
        int[] t = twos(byteLen / 4 + 1);
        byte[] r = new byte[byteLen];
        for (int i = 0; i < byteLen; i++) r[byteLen - 1 - i] = (byte) (t[i / 4] >>> (8 * (i % 4)));
        return r;
    }

    public int intValue() {
        return (int) longValue();
    }

    public long longValue() {
        long v = 0;
        if (mag.length > 0) v = mag[0] & M;
        if (mag.length > 1) v |= (long) mag[1] << 32;
        return signum < 0 ? -v : v;
    }

    public float floatValue() {
        return (float) doubleValue();
    }

    public double doubleValue() {
        if (bitLength() < 63) return (double) longValue();
        return Double.parseDouble(toString());
    }

    public long longValueExact() {
        if (bitLength() <= 63) return longValue();
        throw new ArithmeticException("BigInteger out of long range");
    }

    public int intValueExact() {
        if (bitLength() <= 31) return intValue();
        throw new ArithmeticException("BigInteger out of int range");
    }

    public short shortValueExact() {
        if (bitLength() <= 15) return (short) intValue();
        throw new ArithmeticException("BigInteger out of short range");
    }

    public byte byteValueExact() {
        if (bitLength() <= 7) return (byte) intValue();
        throw new ArithmeticException("BigInteger out of byte range");
    }
}
