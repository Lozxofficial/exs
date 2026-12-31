package System;

// uint lives in an int; these treat the bits as unsigned
public final class UInt32 {
    private UInt32() {}

    public static final int MaxValue = -1;
    public static final int MinValue = 0;

    public static int Parse(String s) {
        long v;
        try {
            v = Long.parseLong(Int64.stripNumber(s));
        } catch (NumberFormatException e) {
            throw new FormatException("The input string '" + s + "' was not in a correct format.");
        }
        if (v < 0 || v > 0xffffffffL) throw new OverflowException("Value was either too large or too small for a UInt32.");
        return (int) v;
    }

    public static boolean TryParse(String s, int[] r) {
        try {
            r[0] = Parse(s);
            return true;
        } catch (RuntimeException e) {
            r[0] = 0;
            return false;
        }
    }

    public static String ToString(int v) { return Long.toString(v & 0xffffffffL); }
    public static String ToString(int v, String format) { return Format.FormatOne(v & 0xffffffffL, format); }
    public static int CompareTo(int a, int b) { return Integer.compareUnsigned(a, b); }
    public static boolean Equals(int a, int b) { return a == b; }
    public static int GetHashCode(int v) { return v; }
}
