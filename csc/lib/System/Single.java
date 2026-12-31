package System;

// Single: static members, and instance members called with the value first
public final class Single {
    private Single() {}

    public static final float MaxValue = java.lang.Float.MAX_VALUE;
    public static final float MinValue = -java.lang.Float.MAX_VALUE;

    public static float Parse(String s) {
        if (s == null) throw new ArgumentNullException("s");
        try {
            return java.lang.Float.parseFloat(Double.number(s));
        } catch (NumberFormatException e) {
            throw new FormatException("The input string '" + s + "' was not in a correct format.");
        }
    }

    public static boolean TryParse(String s, float[] result) {
        try {
            result[0] = Parse(s);
            return true;
        } catch (RuntimeException e) {
            result[0] = 0;
            return false;
        }
    }

    public static String ToString(float v) {
        return Rt.Str(v);
    }

    public static String ToString(float v, String format) {
        return Format.FormatOne((java.lang.Float) v, format);
    }

    public static int CompareTo(float a, float b) {
        return a < b ? -1 : a > b ? 1 : 0;
    }

    public static int CompareTo(float a, Object b) {
        return b == null ? 1 : CompareTo(a, ((java.lang.Float) b).floatValue());
    }

    public static boolean Equals(float a, float b) {
        return a == b;
    }

    public static boolean Equals(float a, Object b) {
        return b instanceof java.lang.Float && ((java.lang.Float) b).floatValue() == a;
    }

    public static int GetHashCode(float v) {
        return java.lang.Float.hashCode(v);
    }

    public static final float NaN = java.lang.Float.NaN;
    public static final float PositiveInfinity = java.lang.Float.POSITIVE_INFINITY;
    public static final float NegativeInfinity = java.lang.Float.NEGATIVE_INFINITY;
    public static final float Epsilon = java.lang.Float.MIN_VALUE;

    public static boolean IsNaN(float v) { return java.lang.Float.isNaN(v); }
    public static boolean IsInfinity(float v) { return java.lang.Float.isInfinite(v); }

    // Nullable<float>.GetValueOrDefault on a box
    public static float GetValueOrDefault(Float v) { return v == null ? 0 : v; }
    public static float GetValueOrDefault(Float v, float d) { return v == null ? d : v; }
}
