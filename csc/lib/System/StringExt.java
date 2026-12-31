package System;

import java.util.ArrayList;

// string's members: instance methods take the string first
public final class StringExt {
    private StringExt() {}

    public static final String Empty = "";

    // ---- constructors: new string(...) ----
    public static String New(char c, int count) {
        StringBuilder sb = new StringBuilder(count);
        for (int i = 0; i < count; i++) sb.append(c);
        return sb.toString();
    }
    public static String New(char[] chars) { return new String(chars); }
    public static String New(char[] chars, int start, int length) { return new String(chars, start, length); }

    // ---- properties ----
    public static int get_Length(String s) { return s.length(); }
    public static char get_Chars(String s, int i) { return s.charAt(i); }

    // ---- instance methods ----
    public static String Substring(String s, int start) {
        if (start < 0 || start > s.length()) throw new ArgumentOutOfRangeException("startIndex", "startIndex cannot be larger than length of string.");
        return s.substring(start);
    }

    public static String Substring(String s, int start, int length) {
        if (start < 0 || length < 0 || start + length > s.length())
            throw new ArgumentOutOfRangeException("length", "Index and length must refer to a location within the string.");
        return s.substring(start, start + length);
    }

    public static int IndexOf(String s, char c) { return s.indexOf(c); }
    public static int IndexOf(String s, char c, int start) { return s.indexOf(c, start); }
    public static int IndexOf(String s, String v) { return s.indexOf(v); }
    public static int IndexOf(String s, String v, int start) { return s.indexOf(v, start); }
    public static int IndexOf(String s, String v, StringComparison c) {
        return StringComparison.ignoreCase(c) ? s.toLowerCase().indexOf(v.toLowerCase()) : s.indexOf(v);
    }
    public static int IndexOfAny(String s, char[] cs) {
        for (int i = 0; i < s.length(); i++)
            for (char c : cs)
                if (s.charAt(i) == c) return i;
        return -1;
    }
    public static int LastIndexOf(String s, char c) { return s.lastIndexOf(c); }
    public static int LastIndexOf(String s, String v) { return s.lastIndexOf(v); }
    public static int LastIndexOf(String s, char c, int start) { return s.lastIndexOf(c, start); }
    public static boolean Contains(String s, String v) { return s.contains(v); }
    public static boolean Contains(String s, char c) { return s.indexOf(c) >= 0; }
    public static boolean Contains(String s, String v, StringComparison c) {
        return StringComparison.ignoreCase(c) ? s.toLowerCase().contains(v.toLowerCase()) : s.contains(v);
    }
    public static boolean StartsWith(String s, String v) { return s.startsWith(v); }
    public static boolean StartsWith(String s, char c) { return s.length() > 0 && s.charAt(0) == c; }
    public static boolean StartsWith(String s, String v, StringComparison c) {
        return StringComparison.ignoreCase(c) ? s.toLowerCase().startsWith(v.toLowerCase()) : s.startsWith(v);
    }
    public static boolean EndsWith(String s, String v) { return s.endsWith(v); }
    public static boolean EndsWith(String s, char c) { return s.length() > 0 && s.charAt(s.length() - 1) == c; }
    public static boolean EndsWith(String s, String v, StringComparison c) {
        return StringComparison.ignoreCase(c) ? s.toLowerCase().endsWith(v.toLowerCase()) : s.endsWith(v);
    }
    public static String ToUpper(String s) { return s.toUpperCase(); }
    public static String ToLower(String s) { return s.toLowerCase(); }
    public static String ToUpperInvariant(String s) { return s.toUpperCase(); }
    public static String ToLowerInvariant(String s) { return s.toLowerCase(); }

    static boolean ws(char c) {
        return Char.IsWhiteSpace(c);
    }

    public static String Trim(String s) {
        int a = 0, b = s.length();
        while (a < b && ws(s.charAt(a))) a++;
        while (b > a && ws(s.charAt(b - 1))) b--;
        return s.substring(a, b);
    }
    public static String TrimStart(String s) {
        int a = 0;
        while (a < s.length() && ws(s.charAt(a))) a++;
        return s.substring(a);
    }
    public static String TrimEnd(String s) {
        int b = s.length();
        while (b > 0 && ws(s.charAt(b - 1))) b--;
        return s.substring(0, b);
    }
    static boolean in(char c, char[] cs) {
        for (char x : cs)
            if (x == c) return true;
        return false;
    }
    public static String Trim(String s, char... cs) {
        if (cs.length == 0) return Trim(s);
        int a = 0, b = s.length();
        while (a < b && in(s.charAt(a), cs)) a++;
        while (b > a && in(s.charAt(b - 1), cs)) b--;
        return s.substring(a, b);
    }
    public static String TrimStart(String s, char... cs) {
        if (cs.length == 0) return TrimStart(s);
        int a = 0;
        while (a < s.length() && in(s.charAt(a), cs)) a++;
        return s.substring(a);
    }
    public static String TrimEnd(String s, char... cs) {
        if (cs.length == 0) return TrimEnd(s);
        int b = s.length();
        while (b > 0 && in(s.charAt(b - 1), cs)) b--;
        return s.substring(0, b);
    }
    public static String Replace(String s, String a, String b) {
        if (a == null) throw new ArgumentNullException("oldValue");
        if (a.isEmpty()) throw new IllegalArgumentException("String cannot be of zero length. (Parameter 'oldValue')");
        return s.replace(a, b == null ? "" : b);
    }
    public static String Replace(String s, char a, char b) { return s.replace(a, b); }
    public static String Insert(String s, int i, String v) { return s.substring(0, i) + v + s.substring(i); }
    public static String Remove(String s, int i) { return s.substring(0, i); }
    public static String Remove(String s, int i, int n) { return s.substring(0, i) + s.substring(i + n); }
    public static String PadLeft(String s, int n) { return PadLeft(s, n, ' '); }
    public static String PadLeft(String s, int n, char c) {
        if (s.length() >= n) return s;
        return New(c, n - s.length()) + s;
    }
    public static String PadRight(String s, int n) { return PadRight(s, n, ' '); }
    public static String PadRight(String s, int n, char c) {
        if (s.length() >= n) return s;
        return s + New(c, n - s.length());
    }
    public static char[] ToCharArray(String s) { return s.toCharArray(); }
    public static boolean Equals(String s, String o) { return s.equals(o); }
    public static boolean Equals(String s, Object o) { return s.equals(o); }
    public static boolean Equals(String s, String o, StringComparison c) {
        return StringComparison.ignoreCase(c) ? s.equalsIgnoreCase(o) : s.equals(o);
    }
    public static int CompareTo(String s, String o) { return Rt.CompareStrings(s, o); }
    public static int GetHashCode(String s) { return s.hashCode(); }
    public static String ToString(String s) { return s; }
    public static String Clone(String s) { return s; }
    public static boolean IsNormalized(String s) { return true; }

    // ---- Split ----
    static String[] finish(ArrayList<String> parts, int options) {
        ArrayList<String> r = new ArrayList<>();
        for (String p : parts) {
            if ((options & 2) != 0) p = Trim(p);
            if ((options & 1) != 0 && p.isEmpty()) continue;
            r.add(p);
        }
        return r.toArray(new String[0]);
    }

    public static String[] Split(String s, char... seps) {
        return Split(s, seps, Integer.MAX_VALUE, 0);
    }
    public static String[] Split(String s, char sep, StringSplitOptions o) {
        return Split(s, new char[] {sep}, Integer.MAX_VALUE, o.Value());
    }
    public static String[] Split(String s, char[] seps, StringSplitOptions o) {
        return Split(s, seps, Integer.MAX_VALUE, o.Value());
    }
    public static String[] Split(String s, char[] seps, int count) {
        return Split(s, seps, count, 0);
    }
    static String[] Split(String s, char[] seps, int count, int options) {
        ArrayList<String> parts = new ArrayList<>();
        int start = 0;
        for (int i = 0; i < s.length() && parts.size() < count - 1; i++) {
            char c = s.charAt(i);
            boolean hit = seps.length == 0 ? ws(c) : in(c, seps);
            if (hit) {
                parts.add(s.substring(start, i));
                start = i + 1;
            }
        }
        parts.add(s.substring(start));
        return finish(parts, options);
    }
    public static String[] Split(String s, String sep) {
        return Split(s, new String[] {sep}, 0);
    }
    public static String[] Split(String s, String sep, StringSplitOptions o) {
        return Split(s, new String[] {sep}, o.Value());
    }
    public static String[] Split(String s, String[] seps, StringSplitOptions o) {
        return Split(s, seps, o.Value());
    }
    static String[] Split(String s, String[] seps, int options) {
        ArrayList<String> parts = new ArrayList<>();
        int start = 0, i = 0;
        outer:
        while (i < s.length()) {
            for (String sep : seps) {
                if (sep != null && !sep.isEmpty() && s.startsWith(sep, i)) {
                    parts.add(s.substring(start, i));
                    i += sep.length();
                    start = i;
                    continue outer;
                }
            }
            i++;
        }
        parts.add(s.substring(start));
        return finish(parts, options);
    }

    // ---- static methods ----
    public static boolean IsNullOrEmpty(String s) { return s == null || s.isEmpty(); }
    public static boolean IsNullOrWhiteSpace(String s) {
        if (s == null) return true;
        for (int i = 0; i < s.length(); i++)
            if (!ws(s.charAt(i))) return false;
        return true;
    }
    public static String Format(String f, Object... args) { return Fmt.composite(f, args); }
    public static String Join(String sep, String... parts) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < parts.length; i++) {
            if (i > 0) sb.append(sep);
            sb.append(Rt.Str(parts[i]));
        }
        return sb.toString();
    }
    public static <T> String Join(String sep, Iterable<T> parts) {
        StringBuilder sb = new StringBuilder();
        boolean first = true;
        for (Object o : parts) {
            if (!first) sb.append(sep);
            first = false;
            sb.append(Rt.Str(o));
        }
        return sb.toString();
    }
    public static String Join(String sep, Object... parts) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < parts.length; i++) {
            if (i > 0) sb.append(sep);
            sb.append(Rt.Str(parts[i]));
        }
        return sb.toString();
    }
    public static String Join(char sep, String... parts) { return Join(String.valueOf(sep), parts); }
    public static <T> String Join(char sep, Iterable<T> parts) { return Join(String.valueOf(sep), parts); }
    public static String Join(char sep, Object... parts) { return Join(String.valueOf(sep), parts); }
    public static String Join(String sep, int[] parts) { return Join(sep, Rt.AsEnumerable(parts)); }
    public static String Join(String sep, long[] parts) { return Join(sep, Rt.AsEnumerable(parts)); }
    public static String Join(String sep, double[] parts) { return Join(sep, Rt.AsEnumerable(parts)); }
    public static String Join(String sep, char[] parts) { return Join(sep, Rt.AsEnumerable(parts)); }
    public static String Concat(String a, String b) { return Rt.Str(a) + Rt.Str(b); }
    public static String Concat(String a, String b, String c) { return Rt.Str(a) + Rt.Str(b) + Rt.Str(c); }
    public static String Concat(Object... parts) {
        StringBuilder sb = new StringBuilder();
        for (Object o : parts) sb.append(Rt.Str(o));
        return sb.toString();
    }
    public static <T> String Concat(Iterable<T> parts) {
        StringBuilder sb = new StringBuilder();
        for (Object o : parts) sb.append(Rt.Str(o));
        return sb.toString();
    }
    public static int Compare(String a, String b) { return Rt.CompareStrings(a, b); }
    public static int Compare(String a, String b, boolean ignoreCase) {
        return ignoreCase ? Rt.CompareStrings(a == null ? null : a.toLowerCase(), b == null ? null : b.toLowerCase()) : Rt.CompareStrings(a, b);
    }
    public static int Compare(String a, String b, StringComparison c) {
        int v = c.Value();
        if (v == 4) return CompareOrdinal(a, b);
        if (v == 5) return CompareOrdinal(a == null ? null : a.toUpperCase(), b == null ? null : b.toUpperCase());
        return Compare(a, b, StringComparison.ignoreCase(c));
    }
    public static int CompareOrdinal(String a, String b) {
        if (a == null) return b == null ? 0 : -1;
        if (b == null) return 1;
        return a.compareTo(b);
    }
    public static boolean Equals(String a, String b, boolean dummy) { return Rt.StrEq(a, b); }
    public static String Copy(String s) { return s; }
}
