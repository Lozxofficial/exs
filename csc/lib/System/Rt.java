// Runtime support that csc's generated code calls: C# string conversion
// and formatting, string equality, enum names, wrapping arrays as
// IEnumerable, and the program's exit and unhandled exceptions.
package System;

import System.Collections.Generic.ArrayView;

import java.math.BigDecimal;
import java.math.RoundingMode;
import java.util.Iterator;

public final class Rt {
    private Rt() {}

    // ---- ToString ----

    public static String Str(String s) {
        return s == null ? "" : s;
    }

    public static String Str(int v) {
        return Integer.toString(v);
    }

    public static String StrU(int v) {
        return Integer.toUnsignedString(v);
    }

    public static String Str(long v) {
        return Long.toString(v);
    }

    public static String StrU(long v) {
        return Long.toUnsignedString(v);
    }

    public static String Str(boolean v) {
        return v ? "True" : "False";
    }

    public static String Str(char v) {
        return String.valueOf(v);
    }

    // .NET Core 3.0+: the shortest round-trip digits; scientific notation
    // from 1E+15 up and below 1E-05
    public static String Str(double d) {
        if (java.lang.Double.isNaN(d)) return "NaN";
        if (java.lang.Double.isInfinite(d)) return d > 0 ? "\u221E" : "-\u221E";
        if (d == 0) return (1 / d < 0) ? "-0" : "0";
        return shortest(java.lang.Double.toString(d), 15);
    }

    public static String Str(float f) {
        if (java.lang.Float.isNaN(f)) return "NaN";
        if (java.lang.Float.isInfinite(f)) return f > 0 ? "\u221E" : "-\u221E";
        if (f == 0) return (1 / f < 0) ? "-0" : "0";
        return shortest(java.lang.Float.toString(f), 7);
    }

    // Java's toString (1.0E10, 0.001, 123.45) -> .NET's
    static String shortest(String j, int sciFrom) {
        boolean neg = j.startsWith("-");
        if (neg) j = j.substring(1);
        int e = 0;
        int ei = j.indexOf('E');
        if (ei >= 0) {
            e = Integer.parseInt(j.substring(ei + 1));
            j = j.substring(0, ei);
        }
        int dot = j.indexOf('.');
        String intPart = dot >= 0 ? j.substring(0, dot) : j;
        String frac = dot >= 0 ? j.substring(dot + 1) : "";
        String digits = intPart + frac;
        int point = intPart.length() + e; // decimal point position in digits
        // strip leading zeros
        int lead = 0;
        while (lead < digits.length() - 1 && digits.charAt(lead) == '0') {
            lead++;
            point--;
        }
        digits = digits.substring(lead);
        // strip trailing zeros
        int end = digits.length();
        while (end > 1 && digits.charAt(end - 1) == '0') end--;
        digits = digits.substring(0, end);
        int exp = point - 1; // scientific exponent
        StringBuilder sb = new StringBuilder();
        if (neg) sb.append('-');
        if (exp >= sciFrom || exp < -5) {
            sb.append(digits.charAt(0));
            if (digits.length() > 1) sb.append('.').append(digits, 1, digits.length());
            sb.append('E').append(exp < 0 ? '-' : '+');
            int ax = java.lang.Math.abs(exp);
            if (ax < 10) sb.append('0');
            sb.append(ax);
            return sb.toString();
        }
        if (point <= 0) {
            sb.append("0.");
            for (int i = 0; i < -point; i++) sb.append('0');
            sb.append(digits);
        } else if (point >= digits.length()) {
            sb.append(digits);
            for (int i = digits.length(); i < point; i++) sb.append('0');
        } else {
            sb.append(digits, 0, point).append('.').append(digits, point, digits.length());
        }
        return sb.toString();
    }

    public static String Str(Object o) {
        if (o == null) return "";
        if (o instanceof String) return (String) o;
        if (o instanceof java.lang.Double) return Str(((java.lang.Double) o).doubleValue());
        if (o instanceof java.lang.Float) return Str(((java.lang.Float) o).floatValue());
        if (o instanceof java.lang.Boolean) return Str(((java.lang.Boolean) o).booleanValue());
        if (o instanceof Throwable) return ExceptionString((Throwable) o);
        String s = o.toString();
        // Object.toString: C# prints the type's name
        String cn = o.getClass().getName();
        if (s != null && s.equals(cn + "@" + Integer.toHexString(o.hashCode()))) return TypeName(cn);
        return s;
    }

    static String TypeName(String cn) {
        return cn.replace('$', '+');
    }

    public static String ExceptionName(Throwable t) {
        String n = t.getClass().getName();
        switch (n) {
        case "java.lang.Throwable": return "System.Exception";
        case "java.lang.RuntimeException": return "System.SystemException";
        case "java.lang.IllegalArgumentException": return "System.ArgumentException";
        case "java.lang.IllegalStateException": return "System.InvalidOperationException";
        case "java.lang.UnsupportedOperationException": return "System.NotSupportedException";
        case "java.lang.ArithmeticException": return "System.DivideByZeroException";
        case "java.lang.ArrayIndexOutOfBoundsException":
        case "java.lang.StringIndexOutOfBoundsException":
        case "java.lang.IndexOutOfBoundsException": return "System.IndexOutOfRangeException";
        case "java.lang.NullPointerException": return "System.NullReferenceException";
        case "java.lang.ClassCastException": return "System.InvalidCastException";
        case "java.lang.StackOverflowError": return "System.StackOverflowException";
        case "java.lang.OutOfMemoryError": return "System.OutOfMemoryException";
        case "java.lang.NumberFormatException": return "System.FormatException";
        }
        return TypeName(n);
    }

    public static String ExceptionMessage(Throwable t) {
        String m = t.getMessage();
        // messages the JVM made up: use .NET's
        if (t instanceof NullPointerException || t instanceof ArrayIndexOutOfBoundsException ||
            t instanceof StringIndexOutOfBoundsException || (t instanceof ClassCastException && m != null && m.contains("cannot be cast")))
            m = null;
        if (m != null) {
            if (t instanceof ArithmeticException && m.equals("/ by zero")) return "Attempted to divide by zero.";
            return m;
        }
        String n = ExceptionName(t);
        switch (n) {
        case "System.NullReferenceException": return "Object reference not set to an instance of an object.";
        case "System.IndexOutOfRangeException": return "Index was outside the bounds of the array.";
        case "System.InvalidCastException": return "Specified cast is not valid.";
        case "System.DivideByZeroException": return "Attempted to divide by zero.";
        case "System.InvalidOperationException": return "Operation is not valid due to the current state of the object.";
        case "System.NotSupportedException": return "Specified method is not supported.";
        case "System.ArgumentException": return "Value does not fall within the expected range.";
        }
        return "Exception of type '" + n + "' was thrown.";
    }

    public static String ExceptionString(Throwable t) {
        return ExceptionName(t) + ": " + ExceptionMessage(t);
    }

    // ---- comparisons ----

    public static boolean StrEq(String a, String b) {
        return a == null ? b == null : a.equals(b);
    }

    // The default (culture) string order: letters alphabetically ignoring
    // case, then lower case before upper case.
    public static int CompareStrings(String a, String b) {
        if (a == b) return 0;
        if (a == null) return -1;
        if (b == null) return 1;
        int n = java.lang.Math.min(a.length(), b.length());
        for (int i = 0; i < n; i++) {
            char x = a.charAt(i), y = b.charAt(i);
            if (x == y) continue;
            char lx = Character.toLowerCase(x), ly = Character.toLowerCase(y);
            if (lx != ly) {
                int kx = sortKey(lx), ky = sortKey(ly);
                return kx < ky ? -1 : kx > ky ? 1 : (lx < ly ? -1 : 1);
            }
        }
        if (a.length() != b.length()) return a.length() < b.length() ? -1 : 1;
        for (int i = 0; i < n; i++) {
            char x = a.charAt(i), y = b.charAt(i);
            if (x != y) return Character.isLowerCase(x) ? -1 : 1;
        }
        return 0;
    }

    // punctuation and symbols sort before digits, digits before letters
    private static int sortKey(char c) {
        if (Character.isLetter(c)) return 0x30000 + c;
        if (Character.isDigit(c)) return 0x20000 + c;
        if (c == ' ') return c;
        return 0x10000 + c;
    }

    @SuppressWarnings({"unchecked", "rawtypes"})
    public static int CompareTo(Object a, Object b) {
        if (a == b) return 0;
        if (a == null) return -1;
        if (b == null) return 1;
        if (a instanceof String && b instanceof String) return CompareStrings((String) a, (String) b);
        if (a instanceof Comparable) {
            int r = ((Comparable) a).compareTo(b);
            return r < 0 ? -1 : r > 0 ? 1 : 0;
        }
        if (a instanceof IComparable) return ((IComparable) a).CompareTo(b);
        throw new IllegalArgumentException("At least one object must implement IComparable.");
    }

    // ---- enums ----

    public static String EnumName(int v, String[] names, int[] values, boolean flags) {
        for (int i = 0; i < values.length; i++)
            if (values[i] == v) return names[i];
        // combinations of flags
        if (v != 0) {
            StringBuilder sb = new StringBuilder();
            int rest = v;
            for (int i = values.length - 1; i >= 0; i--) {
                int f = values[i];
                if (f != 0 && (rest & f) == f && Integer.bitCount(f) == 1) {
                    rest &= ~f;
                    sb.insert(0, sb.length() > 0 ? names[i] + ", " : names[i]);
                }
            }
            if (rest == 0 && sb.length() > 0 && flags) return sb.toString();
            if (rest == 0 && sb.length() > 0 && allPowersOfTwo(values)) return sb.toString();
        }
        return Integer.toString(v);
    }

    private static boolean allPowersOfTwo(int[] values) {
        int n = 0;
        for (int v : values) {
            if (v != 0 && Integer.bitCount(v) != 1) return false;
            if (v != 0) n++;
        }
        return n > 2;
    }

    // ---- IEnumerable over arrays and strings ----

    public static Iterable<Object> AsEnumerable(final Object o) {
        if (o == null) throw new NullPointerException();
        if (o instanceof Iterable) {
            @SuppressWarnings("unchecked")
            Iterable<Object> it = (Iterable<Object>) o;
            return it;
        }
        final int n = o instanceof String ? ((String) o).length() : java.lang.reflect.Array.getLength(o);
        return new ArrayView(o, n);
    }

    public static Object ArrayGet(Object a, int i) {
        if (a instanceof String) return ((String) a).charAt(i);
        if (a instanceof Object[]) return ((Object[]) a)[i];
        if (a instanceof int[]) return ((int[]) a)[i];
        if (a instanceof long[]) return ((long[]) a)[i];
        if (a instanceof double[]) return ((double[]) a)[i];
        if (a instanceof char[]) return ((char[]) a)[i];
        if (a instanceof boolean[]) return ((boolean[]) a)[i];
        if (a instanceof float[]) return ((float[]) a)[i];
        if (a instanceof short[]) return ((short[]) a)[i];
        if (a instanceof byte[]) return ((byte[]) a)[i] & 0xFF;
        return java.lang.reflect.Array.get(a, i);
    }

    // T[] from generic code (an Object[]) to a C# array of a value type
    public static int[] ToIntArray(Object[] a) {
        int[] r = new int[a.length];
        for (int i = 0; i < a.length; i++) r[i] = ((Number) a[i]).intValue();
        return r;
    }

    public static long[] ToLongArray(Object[] a) {
        long[] r = new long[a.length];
        for (int i = 0; i < a.length; i++) r[i] = ((Number) a[i]).longValue();
        return r;
    }

    public static double[] ToDoubleArray(Object[] a) {
        double[] r = new double[a.length];
        for (int i = 0; i < a.length; i++) r[i] = ((Number) a[i]).doubleValue();
        return r;
    }

    public static char[] ToCharArray(Object[] a) {
        char[] r = new char[a.length];
        for (int i = 0; i < a.length; i++) r[i] = (Character) a[i];
        return r;
    }

    public static boolean[] ToBoolArray(Object[] a) {
        boolean[] r = new boolean[a.length];
        for (int i = 0; i < a.length; i++) r[i] = (java.lang.Boolean) a[i];
        return r;
    }

    public static Object[] CopyArray(Object[] src, Object[] dst) {
        java.lang.System.arraycopy(src, 0, dst, 0, src.length);
        return dst;
    }

    // a C# value-type array passed where generic code wants T[]
    public static Object[] BoxArray(Object a) {
        if (a == null) return null;
        if (a instanceof Object[]) return (Object[]) a;
        int n = java.lang.reflect.Array.getLength(a);
        Object[] r = new Object[n];
        for (int i = 0; i < n; i++) r[i] = ArrayGet(a, i);
        return r;
    }

    // ---- formatting ----

    public static String FormatValue(Object v, String format, int align) {
        String s = Format.FormatOne(v, format);
        return Format.Align(s, align);
    }

    // ---- switch, exit, exceptions ----

    public static RuntimeException SwitchFail(Object v) {
        return new IllegalStateException("Non-exhaustive switch expression failed to match its input. Unmatched value was " + Str(v) + ".");
    }

    public static void Exit(int code) {
        Console.Out.Flush();
        java.lang.System.exit(code);
    }

    public static void Unhandled(Throwable t) {
        Console.Out.Flush();
        java.lang.System.err.println("Unhandled exception. " + ExceptionString(t));
        for (StackTraceElement e : t.getStackTrace())
            java.lang.System.err.println("   at " + e.getClassName() + "." + e.getMethodName() + "()" +
                                         (e.getLineNumber() > 0 ? " in " + e.getFileName() + ":line " + e.getLineNumber() : ""));
        java.lang.System.err.flush();
        java.lang.System.exit(134);
    }
}
