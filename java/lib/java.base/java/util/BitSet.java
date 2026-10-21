package java.util;

import java.util.stream.IntStream;

// A growable vector of bits, in 64-bit words.
public class BitSet implements Cloneable, java.io.Serializable {
    private long[] words;
    private int wordsInUse;

    public BitSet() { words = new long[1]; }

    public BitSet(int nbits) {
        if (nbits < 0) throw new NegativeArraySizeException("nbits < 0: " + nbits);
        words = new long[((nbits - 1) >> 6) + 1];
    }

    private BitSet(long[] w) {
        words = w;
        wordsInUse = w.length;
        recalc();
    }

    public static BitSet valueOf(long[] longs) {
        int n = longs.length;
        while (n > 0 && longs[n - 1] == 0) n--;
        return new BitSet(Arrays.copyOf(longs, n));
    }

    public long[] toLongArray() { return Arrays.copyOf(words, wordsInUse); }

    private void recalc() {
        int i = wordsInUse - 1;
        while (i >= 0 && words[i] == 0) i--;
        wordsInUse = i + 1;
    }

    private void ensure(int wordIndex) {
        if (words.length <= wordIndex) words = Arrays.copyOf(words, Math.max(2 * words.length, wordIndex + 1));
        if (wordsInUse <= wordIndex) wordsInUse = wordIndex + 1;
    }

    private static void check(int i) {
        if (i < 0) throw new IndexOutOfBoundsException("bitIndex < 0: " + i);
    }

    private static void checkRange(int from, int to) {
        if (from < 0) throw new IndexOutOfBoundsException("fromIndex < 0: " + from);
        if (to < 0) throw new IndexOutOfBoundsException("toIndex < 0: " + to);
        if (from > to) throw new IndexOutOfBoundsException("fromIndex: " + from + " > toIndex: " + to);
    }

    public void set(int i) {
        check(i);
        ensure(i >> 6);
        words[i >> 6] |= 1L << i;
    }

    public void set(int i, boolean v) {
        if (v) set(i);
        else clear(i);
    }

    public void set(int from, int to) {
        checkRange(from, to);
        for (int i = from; i < to; i++) set(i);
    }

    public void set(int from, int to, boolean v) {
        if (v) set(from, to);
        else clear(from, to);
    }

    public void clear(int i) {
        check(i);
        int w = i >> 6;
        if (w >= wordsInUse) return;
        words[w] &= ~(1L << i);
        recalc();
    }

    public void clear(int from, int to) {
        checkRange(from, to);
        for (int i = from; i < to && (i >> 6) < wordsInUse; i++) words[i >> 6] &= ~(1L << i);
        recalc();
    }

    public void clear() {
        while (wordsInUse > 0) words[--wordsInUse] = 0;
    }

    public void flip(int i) {
        check(i);
        ensure(i >> 6);
        words[i >> 6] ^= 1L << i;
        recalc();
    }

    public void flip(int from, int to) {
        checkRange(from, to);
        for (int i = from; i < to; i++) {
            ensure(i >> 6);
            words[i >> 6] ^= 1L << i;
        }
        recalc();
    }

    public boolean get(int i) {
        check(i);
        int w = i >> 6;
        return w < wordsInUse && (words[w] & (1L << i)) != 0;
    }

    public BitSet get(int from, int to) {
        checkRange(from, to);
        BitSet r = new BitSet();
        for (int i = nextSetBit(from); i >= 0 && i < to; i = nextSetBit(i + 1)) r.set(i - from);
        return r;
    }

    public int nextSetBit(int from) {
        if (from < 0) throw new IndexOutOfBoundsException("fromIndex < 0: " + from);
        int u = from >> 6;
        if (u >= wordsInUse) return -1;
        long word = words[u] & (-1L << from);
        while (true) {
            if (word != 0) return (u * 64) + Long.numberOfTrailingZeros(word);
            if (++u == wordsInUse) return -1;
            word = words[u];
        }
    }

    public int nextClearBit(int from) {
        if (from < 0) throw new IndexOutOfBoundsException("fromIndex < 0: " + from);
        int u = from >> 6;
        if (u >= wordsInUse) return from;
        long word = ~words[u] & (-1L << from);
        while (true) {
            if (word != 0) return (u * 64) + Long.numberOfTrailingZeros(word);
            if (++u == wordsInUse) return wordsInUse * 64;
            word = ~words[u];
        }
    }

    public int previousSetBit(int from) {
        if (from < 0) {
            if (from == -1) return -1;
            throw new IndexOutOfBoundsException("fromIndex < -1: " + from);
        }
        for (int i = from; i >= 0; i--) if (get(i)) return i;
        return -1;
    }

    public int previousClearBit(int from) {
        if (from < 0) {
            if (from == -1) return -1;
            throw new IndexOutOfBoundsException("fromIndex < -1: " + from);
        }
        for (int i = from; i >= 0; i--) if (!get(i)) return i;
        return -1;
    }

    public int length() {
        if (wordsInUse == 0) return 0;
        return 64 * (wordsInUse - 1) + (64 - Long.numberOfLeadingZeros(words[wordsInUse - 1]));
    }

    public int size() { return words.length * 64; }

    public boolean isEmpty() { return wordsInUse == 0; }

    public int cardinality() {
        int n = 0;
        for (int i = 0; i < wordsInUse; i++) n += Long.bitCount(words[i]);
        return n;
    }

    public boolean intersects(BitSet s) {
        for (int i = Math.min(wordsInUse, s.wordsInUse) - 1; i >= 0; i--)
            if ((words[i] & s.words[i]) != 0) return true;
        return false;
    }

    public void and(BitSet s) {
        if (this == s) return;
        while (wordsInUse > s.wordsInUse) words[--wordsInUse] = 0;
        for (int i = 0; i < wordsInUse; i++) words[i] &= s.words[i];
        recalc();
    }

    public void or(BitSet s) {
        if (this == s) return;
        if (s.wordsInUse > 0) ensure(s.wordsInUse - 1);
        for (int i = 0; i < s.wordsInUse; i++) words[i] |= s.words[i];
    }

    public void xor(BitSet s) {
        if (s.wordsInUse > 0) ensure(s.wordsInUse - 1);
        for (int i = 0; i < s.wordsInUse; i++) words[i] ^= s.words[i];
        recalc();
    }

    public void andNot(BitSet s) {
        for (int i = Math.min(wordsInUse, s.wordsInUse) - 1; i >= 0; i--) words[i] &= ~s.words[i];
        recalc();
    }

    public IntStream stream() {
        IntStream.Builder b = IntStream.builder();
        for (int i = nextSetBit(0); i >= 0; i = nextSetBit(i + 1)) b.add(i);
        return b.build();
    }

    public int hashCode() {
        long h = 1234;
        for (int i = wordsInUse; --i >= 0;) h ^= words[i] * (i + 1);
        return (int) ((h >> 32) ^ h);
    }

    public boolean equals(Object o) {
        if (!(o instanceof BitSet s)) return false;
        if (this == s) return true;
        if (wordsInUse != s.wordsInUse) return false;
        for (int i = 0; i < wordsInUse; i++) if (words[i] != s.words[i]) return false;
        return true;
    }

    public Object clone() {
        return new BitSet(Arrays.copyOf(words, Math.max(words.length, 1)));
    }

    public String toString() {
        StringBuilder b = new StringBuilder("{");
        for (int i = nextSetBit(0); i >= 0; i = nextSetBit(i + 1)) {
            if (b.length() > 1) b.append(", ");
            b.append(i);
        }
        return b.append('}').toString();
    }
}
