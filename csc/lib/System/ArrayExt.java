package System;

// members of arrays (a.Length, a.Clone()...): the array comes first
public final class ArrayExt {
    private ArrayExt() {}

    public static int get_Length(Object a) { return java.lang.reflect.Array.getLength(a); }
    public static long get_LongLength(Object a) { return java.lang.reflect.Array.getLength(a); }
    public static int get_Rank(Object a) { return 1; }

    // T[,] is a T[][]: dimension d is d levels down
    public static int GetLength(Object a, int dim) {
        for (int i = 0; i < dim; i++) {
            if (java.lang.reflect.Array.getLength(a) == 0) return 0;
            a = java.lang.reflect.Array.get(a, 0);
        }
        return java.lang.reflect.Array.getLength(a);
    }
    public static int GetUpperBound(Object a, int dim) { return GetLength(a, dim) - 1; }

    public static int MdLength(Object a, int rank) {
        int n = 1;
        for (int d = 0; d < rank; d++) n *= GetLength(a, d);
        return n;
    }

    static void flatten(Object a, int rank, java.util.ArrayList<Object> out) {
        int n = java.lang.reflect.Array.getLength(a);
        for (int i = 0; i < n; i++) {
            Object x = java.lang.reflect.Array.get(a, i);
            if (rank > 1) flatten(x, rank - 1, out);
            else out.add(x);
        }
    }

    // the elements of T[,] in row order, as a T[]
    public static Object MdFlatten(Object a, int rank) {
        java.util.ArrayList<Object> l = new java.util.ArrayList<>();
        flatten(a, rank, l);
        Class<?> c = a.getClass();
        for (int i = 0; i < rank; i++) c = c.getComponentType();
        Object r = java.lang.reflect.Array.newInstance(c, l.size());
        for (int i = 0; i < l.size(); i++) java.lang.reflect.Array.set(r, i, l.get(i));
        return r;
    }
    public static int GetLowerBound(Object a, int dim) { return 0; }

    public static Object Clone(Object a) {
        int n = java.lang.reflect.Array.getLength(a);
        Object r = java.lang.reflect.Array.newInstance(a.getClass().getComponentType(), n);
        java.lang.System.arraycopy(a, 0, r, 0, n);
        return r;
    }

    public static void CopyTo(Object a, Object dst, int index) {
        java.lang.System.arraycopy(a, 0, dst, index, java.lang.reflect.Array.getLength(a));
    }

    public static int GetHashCode(Object a) { return java.lang.System.identityHashCode(a); }
    public static boolean Equals(Object a, Object b) { return a == b; }
    public static String ToString(Object a) { return Rt.Str(a); }
}
