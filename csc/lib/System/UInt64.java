package System;

// ulong lives in a long; these treat the bits as unsigned
public final class UInt64 {
    private UInt64() {}

    public static final long MaxValue = -1L;
    public static final long MinValue = 0L;

    public static long Parse(String s) {
        try {
            String t = Int64.stripNumber(s);
            if (t.startsWith("-")) throw new OverflowException("Value was either too large or too small for a UInt64.");
            return Long.parseUnsignedLong(t);
        } catch (NumberFormatException e) {
            throw new FormatException("The input string '" + s + "' was not in a correct format.");
        }
    }

    public static boolean TryParse(String s, long[] r) {
        try {
            r[0] = Parse(s);
            return true;
        } catch (RuntimeException e) {
            r[0] = 0;
            return false;
        }
    }

    public static String ToString(long v) { return Long.toUnsignedString(v); }
    public static int CompareTo(long a, long b) { return Long.compareUnsigned(a, b); }
    public static boolean Equals(long a, long b) { return a == b; }
    public static int GetHashCode(long v) { return (int) (v ^ (v >>> 32)); }
}
