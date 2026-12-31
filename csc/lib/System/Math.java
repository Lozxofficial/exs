package System;

public final class Math {
    private Math() {}

    public static final double PI = java.lang.Math.PI;
    public static final double E = java.lang.Math.E;
    public static final double Tau = 2 * java.lang.Math.PI;

    public static int Abs(int v) {
        if (v == Integer.MIN_VALUE) throw new OverflowException("Negating the minimum value of a twos complement number is invalid.");
        return v < 0 ? -v : v;
    }
    public static long Abs(long v) { return v < 0 ? -v : v; }
    public static double Abs(double v) { return java.lang.Math.abs(v); }
    public static float Abs(float v) { return java.lang.Math.abs(v); }

    public static int Max(int a, int b) { return a > b ? a : b; }
    public static long Max(long a, long b) { return a > b ? a : b; }
    public static double Max(double a, double b) { return java.lang.Math.max(a, b); }
    public static float Max(float a, float b) { return java.lang.Math.max(a, b); }
    public static int Min(int a, int b) { return a < b ? a : b; }
    public static long Min(long a, long b) { return a < b ? a : b; }
    public static double Min(double a, double b) { return java.lang.Math.min(a, b); }
    public static float Min(float a, float b) { return java.lang.Math.min(a, b); }

    public static int Clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
    public static long Clamp(long v, long lo, long hi) { return v < lo ? lo : v > hi ? hi : v; }
    public static double Clamp(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

    public static int Sign(int v) { return Integer.signum(v); }
    public static int Sign(long v) { return Long.signum(v); }
    public static int Sign(double v) {
        if (java.lang.Double.isNaN(v)) throw new ArithmeticException("Function does not accept floating point Not-a-Number values.");
        return (int) java.lang.Math.signum(v);
    }

    public static double Sqrt(double v) { return java.lang.Math.sqrt(v); }
    public static double Cbrt(double v) { return java.lang.Math.cbrt(v); }
    public static double Pow(double a, double b) { return java.lang.Math.pow(a, b); }
    public static double Exp(double v) { return java.lang.Math.exp(v); }
    public static double Log(double v) { return java.lang.Math.log(v); }
    public static double Log(double v, double b) { return java.lang.Math.log(v) / java.lang.Math.log(b); }
    public static double Log10(double v) { return java.lang.Math.log10(v); }
    public static double Log2(double v) { return java.lang.Math.log(v) / java.lang.Math.log(2); }
    public static double Sin(double v) { return java.lang.Math.sin(v); }
    public static double Cos(double v) { return java.lang.Math.cos(v); }
    public static double Tan(double v) { return java.lang.Math.tan(v); }
    public static double Asin(double v) { return java.lang.Math.asin(v); }
    public static double Acos(double v) { return java.lang.Math.acos(v); }
    public static double Atan(double v) { return java.lang.Math.atan(v); }
    public static double Atan2(double y, double x) { return java.lang.Math.atan2(y, x); }
    public static double Sinh(double v) { return java.lang.Math.sinh(v); }
    public static double Cosh(double v) { return java.lang.Math.cosh(v); }
    public static double Tanh(double v) { return java.lang.Math.tanh(v); }
    public static double Floor(double v) { return java.lang.Math.floor(v); }
    public static double Ceiling(double v) { return java.lang.Math.ceil(v); }
    public static double Truncate(double v) { return v < 0 ? java.lang.Math.ceil(v) : java.lang.Math.floor(v); }

    // banker's rounding, as .NET
    public static double Round(double v) { return java.lang.Math.rint(v); }

    public static double Round(double v, int digits) {
        if (java.lang.Double.isNaN(v) || java.lang.Double.isInfinite(v)) return v;
        java.math.BigDecimal b = new java.math.BigDecimal(Rt.Str(v).replace("E+", "E"));
        return b.setScale(digits, java.math.RoundingMode.HALF_EVEN).doubleValue();
    }

    public static double Round(double v, MidpointRounding mode) {
        return Round(v, 0, mode);
    }

    public static double Round(double v, int digits, MidpointRounding mode) {
        if (java.lang.Double.isNaN(v) || java.lang.Double.isInfinite(v)) return v;
        java.math.BigDecimal b = new java.math.BigDecimal(Rt.Str(v).replace("E+", "E"));
        java.math.RoundingMode m = java.math.RoundingMode.HALF_EVEN;
        switch (mode.Value()) {
        case 1: m = java.math.RoundingMode.HALF_UP; break;
        case 2: m = java.math.RoundingMode.DOWN; break;
        case 3: m = java.math.RoundingMode.FLOOR; break;
        case 4: m = java.math.RoundingMode.CEILING; break;
        }
        return b.setScale(digits, m).doubleValue();
    }

    public static long BigMul(int a, int b) { return (long) a * b; }
    public static int DivRem(int a, int b, int[] rem) { rem[0] = a % b; return a / b; }
    public static double IEEERemainder(double a, double b) { return java.lang.Math.IEEEremainder(a, b); }
}
