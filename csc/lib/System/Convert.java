package System;

public final class Convert {
    private Convert() {}

    static long check(double d, long min, long max) {
        if (java.lang.Double.isNaN(d) || d < min - 0.5 || d >= max + 0.5) throw new OverflowException("Value was either too large or too small for an Int32.");
        return (long) Math.Round(d);
    }

    public static int ToInt32(String s) { return s == null ? 0 : Int32.Parse(s); }
    public static int ToInt32(double d) { return (int) check(d, Integer.MIN_VALUE, Integer.MAX_VALUE); }
    public static int ToInt32(float d) { return ToInt32((double) d); }
    public static int ToInt32(long v) {
        if (v < Integer.MIN_VALUE || v > Integer.MAX_VALUE) throw new OverflowException("Value was either too large or too small for an Int32.");
        return (int) v;
    }
    public static int ToInt32(int v) { return v; }
    public static int ToInt32(char c) { return c; }
    public static int ToInt32(boolean b) { return b ? 1 : 0; }
    public static int ToInt32(String s, int base) {
        long v = Long.parseLong(s.trim().toLowerCase().replaceFirst("^0x", "").replaceFirst("^0b", ""), base);
        return (int) v;
    }
    public static int ToInt32(Object o) {
        if (o == null) return 0;
        if (o instanceof String) return ToInt32((String) o);
        if (o instanceof java.lang.Double || o instanceof Float) return ToInt32(((Number) o).doubleValue());
        if (o instanceof Number) return ToInt32(((Number) o).longValue());
        if (o instanceof Character) return (Character) o;
        if (o instanceof java.lang.Boolean) return ((java.lang.Boolean) o) ? 1 : 0;
        throw new ClassCastException("Unable to cast object to type 'System.IConvertible'.");
    }
    public static long ToInt64(String s) { return s == null ? 0 : Int64.Parse(s); }
    public static long ToInt64(double d) { return check(d, Long.MIN_VALUE, Long.MAX_VALUE); }
    public static long ToInt64(long v) { return v; }
    public static long ToInt64(int v) { return v; }
    public static long ToInt64(String s, int base) { return Long.parseLong(s.trim(), base); }
    public static double ToDouble(String s) { return s == null ? 0 : Double.Parse(s); }
    public static double ToDouble(int v) { return v; }
    public static double ToDouble(long v) { return v; }
    public static double ToDouble(double v) { return v; }
    public static double ToDouble(Object o) {
        if (o == null) return 0;
        if (o instanceof String) return ToDouble((String) o);
        if (o instanceof Number) return ((Number) o).doubleValue();
        throw new ClassCastException("Unable to cast object to type 'System.IConvertible'.");
    }
    public static double ToDecimal(String s) { return ToDouble(s); }
    public static double ToDecimal(int v) { return v; }
    public static double ToDecimal(double v) { return v; }
    public static float ToSingle(String s) { return Single.Parse(s); }
    public static float ToSingle(double v) { return (float) v; }
    public static boolean ToBoolean(String s) { return Boolean.Parse(s); }
    public static boolean ToBoolean(int v) { return v != 0; }
    public static boolean ToBoolean(double v) { return v != 0; }
    public static char ToChar(int v) { return (char) v; }
    public static char ToChar(String s) { return Char.Parse(s); }
    public static byte ToByte(int v) {
        if (v < 0 || v > 255) throw new OverflowException("Value was either too large or too small for an unsigned byte.");
        return (byte) v;
    }
    public static byte ToByte(String s) { return ToByte(Int32.Parse(s)); }
    public static String ToString(int v) { return Rt.Str(v); }
    public static String ToString(long v) { return Rt.Str(v); }
    public static String ToString(double v) { return Rt.Str(v); }
    public static String ToString(boolean v) { return Rt.Str(v); }
    public static String ToString(char v) { return String.valueOf(v); }
    public static String ToString(Object v) { return v == null ? "" : Rt.Str(v); }
    public static String ToString(int v, int base) {
        switch (base) {
        case 2: return Integer.toBinaryString(v);
        case 8: return Integer.toOctalString(v);
        case 16: return Integer.toHexString(v);
        default: return Integer.toString(v);
        }
    }
    public static String ToString(long v, int base) {
        switch (base) {
        case 2: return Long.toBinaryString(v);
        case 8: return Long.toOctalString(v);
        case 16: return Long.toHexString(v);
        default: return Long.toString(v);
        }
    }

    static final String B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    public static String ToBase64String(byte[] b) {
        java.lang.StringBuilder sb = new java.lang.StringBuilder();
        for (int i = 0; i < b.length; i += 3) {
            int n = (b[i] & 0xff) << 16;
            if (i + 1 < b.length) n |= (b[i + 1] & 0xff) << 8;
            if (i + 2 < b.length) n |= b[i + 2] & 0xff;
            sb.append(B64.charAt(n >> 18 & 63)).append(B64.charAt(n >> 12 & 63));
            sb.append(i + 1 < b.length ? B64.charAt(n >> 6 & 63) : '=');
            sb.append(i + 2 < b.length ? B64.charAt(n & 63) : '=');
        }
        return sb.toString();
    }

    public static byte[] FromBase64String(String s) {
        java.io.ByteArrayOutputStream out = new java.io.ByteArrayOutputStream();
        int n = 0, bits = 0;
        for (int i = 0; i < s.length(); i++) {
            int v = B64.indexOf(s.charAt(i));
            if (v < 0) {
                if (s.charAt(i) == '=' || Char.IsWhiteSpace(s.charAt(i))) continue;
                throw new FormatException("The input is not a valid Base-64 string.");
            }
            n = n << 6 | v;
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                out.write(n >> bits & 0xff);
            }
        }
        return out.toByteArray();
    }
    public static String ToHexString(byte[] b) {
        java.lang.StringBuilder sb = new java.lang.StringBuilder();
        for (byte x : b) sb.append(Integer.toHexString((x & 0xff) | 0x100).substring(1).toUpperCase());
        return sb.toString();
    }
}
