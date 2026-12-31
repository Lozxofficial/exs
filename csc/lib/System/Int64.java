package System;

// Int64: static members, and instance members called with the value first
public final class Int64 {
    private Int64() {}

    public static final long MaxValue = Long.MAX_VALUE;
    public static final long MinValue = Long.MIN_VALUE;

    public static long Parse(String s) {
        if (s == null) throw new ArgumentNullException("s");
        try {
            return Long.parseLong(stripNumber(s));
        } catch (NumberFormatException e) {
            throw new FormatException("The input string '" + s + "' was not in a correct format.");
        }
    }

    public static boolean TryParse(String s, long[] result) {
        try {
            result[0] = Parse(s);
            return true;
        } catch (RuntimeException e) {
            result[0] = 0;
            return false;
        }
    }

    public static String ToString(long v) {
        return Rt.Str(v);
    }

    public static String ToString(long v, String format) {
        return Format.FormatOne((java.lang.Long) v, format);
    }

    public static int CompareTo(long a, long b) {
        return a < b ? -1 : a > b ? 1 : 0;
    }

    public static int CompareTo(long a, Object b) {
        return b == null ? 1 : CompareTo(a, ((java.lang.Long) b).longValue());
    }

    public static boolean Equals(long a, long b) {
        return a == b;
    }

    public static boolean Equals(long a, Object b) {
        return b instanceof java.lang.Long && ((java.lang.Long) b).longValue() == a;
    }

    public static int GetHashCode(long v) {
        return java.lang.Long.hashCode(v);
    }

    static String stripNumber(String s) {
        s = s.trim();
        if (s.startsWith("+")) s = s.substring(1);
        return s.replace(",", "");
    }

    // Nullable<long>.GetValueOrDefault on a box
    public static long GetValueOrDefault(Long v) { return v == null ? 0 : v; }
    public static long GetValueOrDefault(Long v, long d) { return v == null ? d : v; }
}
