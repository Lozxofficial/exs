package System;

// Double: static members, and instance members called with the value first
public final class Double {
    private Double() {}

    public static final double MaxValue = java.lang.Double.MAX_VALUE;
    public static final double MinValue = -java.lang.Double.MAX_VALUE;

    public static double Parse(String s) {
        if (s == null) throw new ArgumentNullException("s");
        try {
            return java.lang.Double.parseDouble(number(s));
        } catch (NumberFormatException e) {
            throw new FormatException("The input string '" + s + "' was not in a correct format.");
        }
    }

    public static boolean TryParse(String s, double[] result) {
        try {
            result[0] = Parse(s);
            return true;
        } catch (RuntimeException e) {
            result[0] = 0;
            return false;
        }
    }

    public static String ToString(double v) {
        return Rt.Str(v);
    }

    public static String ToString(double v, String format) {
        return Format.FormatOne((java.lang.Double) v, format);
    }

    public static int CompareTo(double a, double b) {
        return a < b ? -1 : a > b ? 1 : 0;
    }

    public static int CompareTo(double a, Object b) {
        return b == null ? 1 : CompareTo(a, ((java.lang.Double) b).doubleValue());
    }

    public static boolean Equals(double a, double b) {
        return a == b;
    }

    public static boolean Equals(double a, Object b) {
        return b instanceof java.lang.Double && ((java.lang.Double) b).doubleValue() == a;
    }

    public static int GetHashCode(double v) {
        return java.lang.Double.hashCode(v);
    }

    public static final double NaN = java.lang.Double.NaN;
    public static final double PositiveInfinity = java.lang.Double.POSITIVE_INFINITY;
    public static final double NegativeInfinity = java.lang.Double.NEGATIVE_INFINITY;
    public static final double Epsilon = java.lang.Double.MIN_VALUE;

    public static boolean IsNaN(double v) { return java.lang.Double.isNaN(v); }
    public static boolean IsInfinity(double v) { return java.lang.Double.isInfinite(v); }
    public static boolean IsPositiveInfinity(double v) { return v == java.lang.Double.POSITIVE_INFINITY; }
    public static boolean IsNegativeInfinity(double v) { return v == java.lang.Double.NEGATIVE_INFINITY; }
    public static boolean IsFinite(double v) { return !java.lang.Double.isNaN(v) && !java.lang.Double.isInfinite(v); }

    static String number(String s) {
        s = Int64.stripNumber(s);
        if (s.equals("\u221E") || s.equals("Infinity")) return "Infinity";
        if (s.equals("-\u221E") || s.equals("-Infinity")) return "-Infinity";
        if (s.isEmpty() || s.endsWith("d") || s.endsWith("D") || s.endsWith("f") || s.endsWith("F")) throw new NumberFormatException();
        return s;
    }

    // Nullable<double>.GetValueOrDefault on a box
    public static double GetValueOrDefault(java.lang.Double v) { return v == null ? 0 : v; }
    public static double GetValueOrDefault(java.lang.Double v, double d) { return v == null ? d : v; }
}
