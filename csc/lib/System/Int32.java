package System;

// Int32: static members, and instance members called with the value first
public final class Int32 {
    private Int32() {}

    public static final int MaxValue = Integer.MAX_VALUE;
    public static final int MinValue = Integer.MIN_VALUE;

    public static int Parse(String s) {
        if (s == null) throw new ArgumentNullException("s");
        try {
            return Integer.parseInt(Int64.stripNumber(s));
        } catch (NumberFormatException e) {
            throw new FormatException("The input string '" + s + "' was not in a correct format.");
        }
    }

    public static boolean TryParse(String s, int[] result) {
        try {
            result[0] = Parse(s);
            return true;
        } catch (RuntimeException e) {
            result[0] = 0;
            return false;
        }
    }

    public static String ToString(int v) {
        return Rt.Str(v);
    }

    public static String ToString(int v, String format) {
        return Format.FormatOne((java.lang.Integer) v, format);
    }

    public static int CompareTo(int a, int b) {
        return a < b ? -1 : a > b ? 1 : 0;
    }

    public static int CompareTo(int a, Object b) {
        return b == null ? 1 : CompareTo(a, ((java.lang.Integer) b).intValue());
    }

    public static boolean Equals(int a, int b) {
        return a == b;
    }

    public static boolean Equals(int a, Object b) {
        return b instanceof java.lang.Integer && ((java.lang.Integer) b).intValue() == a;
    }

    public static int GetHashCode(int v) {
        return java.lang.Integer.hashCode(v);
    }

    // Nullable<int>.GetValueOrDefault on a box
    public static int GetValueOrDefault(Integer v) { return v == null ? 0 : v; }
    public static int GetValueOrDefault(Integer v, int d) { return v == null ? d : v; }
}
