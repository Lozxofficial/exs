package System;

// members of arrays (a.Length, a.Clone()...): the array comes first
public final class ArrayExt {
    private ArrayExt() {}

    public static int get_Length(Object a) { return java.lang.reflect.Array.getLength(a); }
    public static long get_LongLength(Object a) { return java.lang.reflect.Array.getLength(a); }
    public static int get_Rank(Object a) { return 1; }
    public static int GetLength(Object a, int dim) { return java.lang.reflect.Array.getLength(a); }
    public static int GetUpperBound(Object a, int dim) { return java.lang.reflect.Array.getLength(a) - 1; }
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
