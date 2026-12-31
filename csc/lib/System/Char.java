package System;

public final class Char {
    private Char() {}

    public static final char MaxValue = '\uffff';
    public static final char MinValue = '\0';

    public static boolean IsDigit(char c) { return c >= '0' && c <= '9' || (c > 127 && Character.isDigit(c)); }
    public static boolean IsLetter(char c) { return Character.isLetter(c); }
    public static boolean IsLetterOrDigit(char c) { return Character.isLetterOrDigit(c); }
    public static boolean IsWhiteSpace(char c) { return c == ' ' || (c >= '\t' && c <= '\r') || c == '\u00a0' || c == '\u0085' || Character.isSpaceChar(c); }
    public static boolean IsUpper(char c) { return Character.isUpperCase(c); }
    public static boolean IsLower(char c) { return Character.isLowerCase(c); }
    public static boolean IsPunctuation(char c) {
        return "!\"#%&'()*,-./:;?@[\\]_{}\u00a1\u00a7\u00ab\u00b6\u00b7\u00bb\u00bf".indexOf(c) >= 0;
    }
    public static boolean IsSymbol(char c) { return "$+<=>^`|~\u00a2\u00a3\u00a4\u00a5\u00a6\u00a8\u00a9\u00ac\u00ae\u00af\u00b0\u00b1\u00b4\u00b8\u00d7\u00f7".indexOf(c) >= 0; }
    public static boolean IsControl(char c) { return c < 32 || (c >= 127 && c < 160); }
    public static boolean IsNumber(char c) { return IsDigit(c); }
    public static boolean IsSeparator(char c) { return c == ' ' || c == '\u00a0'; }
    public static boolean IsAscii(char c) { return c < 128; }
    public static char ToUpper(char c) { return Character.toUpperCase(c); }
    public static char ToLower(char c) { return Character.toLowerCase(c); }
    public static char ToUpperInvariant(char c) { return Character.toUpperCase(c); }
    public static char ToLowerInvariant(char c) { return Character.toLowerCase(c); }
    public static double GetNumericValue(char c) { return IsDigit(c) ? c - '0' : -1; }
    public static boolean IsDigit(String s, int i) { return IsDigit(s.charAt(i)); }
    public static boolean IsLetter(String s, int i) { return IsLetter(s.charAt(i)); }
    public static boolean IsWhiteSpace(String s, int i) { return IsWhiteSpace(s.charAt(i)); }
    public static boolean IsUpper(String s, int i) { return IsUpper(s.charAt(i)); }
    public static boolean IsLower(String s, int i) { return IsLower(s.charAt(i)); }

    public static char Parse(String s) {
        if (s == null) throw new ArgumentNullException("s");
        if (s.length() != 1) throw new FormatException("String must be exactly one character long.");
        return s.charAt(0);
    }

    public static boolean TryParse(String s, char[] r) {
        if (s == null || s.length() != 1) {
            r[0] = 0;
            return false;
        }
        r[0] = s.charAt(0);
        return true;
    }

    public static String ToString(char c) { return String.valueOf(c); }
    public static int CompareTo(char a, char b) { return a - b; }
    public static boolean Equals(char a, char b) { return a == b; }
    public static int GetHashCode(char c) { return c | (c << 16); }
    public static String ConvertFromUtf32(int cp) { return new String(Character.toChars(cp)); }

    // Nullable<char>.GetValueOrDefault on a box
    public static char GetValueOrDefault(Character v) { return v == null ? '\0' : v; }
    public static char GetValueOrDefault(Character v, char d) { return v == null ? d : v; }
}
