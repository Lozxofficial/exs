package System;

import java.util.Comparator;

// System.Array's static methods
public final class Array {
    private Array() {}

    static int len(Object a) {
        if (a == null) throw new ArgumentNullException("array");
        return java.lang.reflect.Array.getLength(a);
    }

    // ---- Sort ----
    public static void Sort(int[] a) { java.util.Arrays.sort(a); }
    public static void Sort(long[] a) { java.util.Arrays.sort(a); }
    public static void Sort(double[] a) { java.util.Arrays.sort(a); }
    public static void Sort(char[] a) { java.util.Arrays.sort(a); }
    public static void Sort(int[] a, int index, int length) { java.util.Arrays.sort(a, index, index + length); }
    public static <T> void Sort(T[] a) { java.util.Arrays.sort(a, (x, y) -> Rt.CompareTo(x, y)); }
    public static <T> void Sort(T[] a, Comparison<T> c) { java.util.Arrays.sort(a, (x, y) -> c.Invoke(x, y)); }
    public static <T> void Sort(T[] a, Comparator<T> c) { java.util.Arrays.sort(a, c == null ? (x, y) -> Rt.CompareTo(x, y) : c); }
    public static void Sort(int[] a, Comparison<Integer> c) {
        Integer[] b = new Integer[a.length];
        for (int i = 0; i < a.length; i++) b[i] = a[i];
        java.util.Arrays.sort(b, (x, y) -> c.Invoke(x, y));
        for (int i = 0; i < a.length; i++) a[i] = b[i];
    }
    public static <K, V> void Sort(K[] keys, V[] items) {
        Integer[] idx = new Integer[keys.length];
        for (int i = 0; i < idx.length; i++) idx[i] = i;
        java.util.Arrays.sort(idx, (x, y) -> Rt.CompareTo(keys[x], keys[y]));
        Object[] k2 = keys.clone(), v2 = items.clone();
        for (int i = 0; i < idx.length; i++) {
            @SuppressWarnings("unchecked") K k = (K) k2[idx[i]];
            @SuppressWarnings("unchecked") V v = (V) v2[idx[i]];
            keys[i] = k;
            items[i] = v;
        }
    }

    // ---- Reverse ----
    public static void Reverse(Object a) {
        Reverse(a, 0, len(a));
    }

    public static void Reverse(Object a, int index, int length) {
        for (int i = index, j = index + length - 1; i < j; i++, j--) {
            Object t = java.lang.reflect.Array.get(a, i);
            java.lang.reflect.Array.set(a, i, java.lang.reflect.Array.get(a, j));
            java.lang.reflect.Array.set(a, j, t);
        }
    }

    // ---- searching ----
    public static int IndexOf(Object a, Object v) {
        int n = len(a);
        for (int i = 0; i < n; i++)
            if (java.util.Objects.equals(java.lang.reflect.Array.get(a, i), v)) return i;
        return -1;
    }

    public static int LastIndexOf(Object a, Object v) {
        for (int i = len(a) - 1; i >= 0; i--)
            if (java.util.Objects.equals(java.lang.reflect.Array.get(a, i), v)) return i;
        return -1;
    }

    public static int BinarySearch(int[] a, int v) {
        int r = java.util.Arrays.binarySearch(a, v);
        return r;
    }

    public static <T> int BinarySearch(T[] a, T v) {
        int lo = 0, hi = a.length - 1;
        while (lo <= hi) {
            int mid = (lo + hi) >>> 1;
            int c = Rt.CompareTo(a[mid], v);
            if (c == 0) return mid;
            if (c < 0) lo = mid + 1;
            else hi = mid - 1;
        }
        return ~lo;
    }

    public static <T> boolean Exists(T[] a, Predicate<T> p) { return FindIndex(a, p) >= 0; }

    public static <T> T Find(T[] a, Predicate<T> p) {
        for (T t : a)
            if (p.Invoke(t)) return t;
        return null;
    }

    public static <T> T FindLast(T[] a, Predicate<T> p) {
        for (int i = a.length - 1; i >= 0; i--)
            if (p.Invoke(a[i])) return a[i];
        return null;
    }

    public static <T> int FindIndex(T[] a, Predicate<T> p) {
        for (int i = 0; i < a.length; i++)
            if (p.Invoke(a[i])) return i;
        return -1;
    }

    public static <T> T[] FindAll(T[] a, Predicate<T> p) {
        java.util.ArrayList<T> r = new java.util.ArrayList<>();
        for (T t : a)
            if (p.Invoke(t)) r.add(t);
        @SuppressWarnings("unchecked")
        T[] out = (T[]) java.lang.reflect.Array.newInstance(a.getClass().getComponentType(), r.size());
        return r.toArray(out);
    }

    public static <T> boolean TrueForAll(T[] a, Predicate<T> p) {
        for (T t : a)
            if (!p.Invoke(t)) return false;
        return true;
    }

    public static <T> void ForEach(T[] a, Action$1<T> f) {
        for (T t : a) f.Invoke(t);
    }

    public static <T, R> R[] ConvertAll(T[] a, Converter<T, R> f) {
        Object[] r = new Object[a.length];
        for (int i = 0; i < a.length; i++) r[i] = f.Invoke(a[i]);
        @SuppressWarnings("unchecked")
        R[] out = (R[]) r;
        return out;
    }

    // ---- copying and filling ----
    public static void Copy(Object src, Object dst, int length) {
        java.lang.System.arraycopy(src, 0, dst, 0, length);
    }

    public static void Copy(Object src, int si, Object dst, int di, int length) {
        java.lang.System.arraycopy(src, si, dst, di, length);
    }

    public static void ConstrainedCopy(Object src, int si, Object dst, int di, int length) {
        java.lang.System.arraycopy(src, si, dst, di, length);
    }

    public static void Clear(Object a) {
        Clear(a, 0, len(a));
    }

    public static void Clear(Object a, int index, int length) {
        Object zero = zeroOf(a.getClass().getComponentType());
        for (int i = index; i < index + length; i++) java.lang.reflect.Array.set(a, i, zero);
    }

    static Object zeroOf(java.lang.Class<?> c) {
        if (c == int.class) return 0;
        if (c == long.class) return 0L;
        if (c == double.class) return 0.0;
        if (c == float.class) return 0f;
        if (c == char.class) return '\0';
        if (c == boolean.class) return false;
        if (c == byte.class) return (byte) 0;
        if (c == short.class) return (short) 0;
        return null;
    }

    public static void Fill(int[] a, int v) { java.util.Arrays.fill(a, v); }
    public static void Fill(long[] a, long v) { java.util.Arrays.fill(a, v); }
    public static void Fill(double[] a, double v) { java.util.Arrays.fill(a, v); }
    public static void Fill(char[] a, char v) { java.util.Arrays.fill(a, v); }
    public static void Fill(boolean[] a, boolean v) { java.util.Arrays.fill(a, v); }
    public static <T> void Fill(T[] a, T v) { java.util.Arrays.fill(a, v); }

    public static <T> void Resize(T[][] ref, int n) {
        T[] a = ref[0];
        @SuppressWarnings("unchecked")
        T[] r = (T[]) java.lang.reflect.Array.newInstance(a == null ? Object.class : a.getClass().getComponentType(), n);
        if (a != null) java.lang.System.arraycopy(a, 0, r, 0, java.lang.Math.min(n, a.length));
        ref[0] = r;
    }

    public static void Resize(int[][] ref, int n) {
        int[] a = ref[0], r = new int[n];
        if (a != null) java.lang.System.arraycopy(a, 0, r, 0, java.lang.Math.min(n, a.length));
        ref[0] = r;
    }

    public static <T> T[] Empty() {
        @SuppressWarnings("unchecked")
        T[] r = (T[]) new Object[0];
        return r;
    }

    public static int IndexOf(int[] a, int v) {
        for (int i = 0; i < a.length; i++)
            if (a[i] == v) return i;
        return -1;
    }
}
