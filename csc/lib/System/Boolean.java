package System;

public final class Boolean {
    private Boolean() {}

    public static final String TrueString = "True";
    public static final String FalseString = "False";

    public static boolean Parse(String s) {
        if (s == null) throw new ArgumentNullException("value");
        String t = s.trim();
        if (t.equalsIgnoreCase("true")) return true;
        if (t.equalsIgnoreCase("false")) return false;
        throw new FormatException("String '" + s + "' was not recognized as a valid Boolean.");
    }

    public static boolean TryParse(String s, boolean[] r) {
        try {
            r[0] = Parse(s);
            return true;
        } catch (RuntimeException e) {
            r[0] = false;
            return false;
        }
    }

    public static String ToString(boolean b) { return b ? "True" : "False"; }
    public static int CompareTo(boolean a, boolean b) { return a == b ? 0 : a ? 1 : -1; }
    public static boolean Equals(boolean a, boolean b) { return a == b; }
    public static int GetHashCode(boolean b) { return b ? 1 : 0; }

    // Nullable<boolean>.GetValueOrDefault on a box
    public static boolean GetValueOrDefault(java.lang.Boolean v) { return v == null ? false : v; }
    public static boolean GetValueOrDefault(java.lang.Boolean v, boolean d) { return v == null ? d : v; }
}
