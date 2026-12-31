package System.Text;

import System.Rt;
import System.Format;
import System.StringExt;

public final class StringBuilder {
    private final java.lang.StringBuilder b;

    public StringBuilder() { b = new java.lang.StringBuilder(); }
    public StringBuilder(int capacity) { b = new java.lang.StringBuilder(java.lang.Math.max(capacity, 0)); }
    public StringBuilder(String s) { b = new java.lang.StringBuilder(s == null ? "" : s); }

    public int get_Length() { return b.length(); }
    public void set_Length(int n) { b.setLength(n); }
    public int get_Capacity() { return b.capacity(); }
    public char get_Chars(int i) { return b.charAt(i); }
    public char get_Item(int i) { return b.charAt(i); }
    public void set_Item(int i, char c) { b.setCharAt(i, c); }
    public void set_Chars(int i, char c) { b.setCharAt(i, c); }

    public StringBuilder Append(String s) { if (s != null) b.append(s); return this; }
    public StringBuilder Append(char c) { b.append(c); return this; }
    public StringBuilder Append(char c, int n) { for (int i = 0; i < n; i++) b.append(c); return this; }
    public StringBuilder Append(char[] cs) { b.append(cs); return this; }
    public StringBuilder Append(int v) { b.append(v); return this; }
    public StringBuilder Append(long v) { b.append(v); return this; }
    public StringBuilder Append(boolean v) { b.append(v ? "True" : "False"); return this; }
    public StringBuilder Append(double v) { b.append(Rt.Str(v)); return this; }
    public StringBuilder Append(float v) { b.append(Rt.Str(v)); return this; }
    public StringBuilder Append(Object o) { b.append(Rt.Str(o)); return this; }
    public StringBuilder Append(String s, int start, int count) { b.append(s, start, start + count); return this; }
    public StringBuilder AppendLine() { b.append('\n'); return this; }
    public StringBuilder AppendLine(String s) { if (s != null) b.append(s); b.append('\n'); return this; }
    public StringBuilder AppendFormat(String f, Object... args) { b.append(Format.Composite(f, args)); return this; }
    public StringBuilder AppendJoin(String sep, Object... parts) { b.append(StringExt.Join(sep, parts)); return this; }
    public <T> StringBuilder AppendJoin(String sep, Iterable<T> parts) { b.append(StringExt.Join(sep, parts)); return this; }
    public StringBuilder Insert(int i, String s) { b.insert(i, s); return this; }
    public StringBuilder Insert(int i, char c) { b.insert(i, c); return this; }
    public StringBuilder Insert(int i, Object o) { b.insert(i, Rt.Str(o)); return this; }
    public StringBuilder Remove(int i, int n) { b.delete(i, i + n); return this; }
    public StringBuilder Replace(String a, String c) {
        String s = b.toString().replace(a, c == null ? "" : c);
        b.setLength(0);
        b.append(s);
        return this;
    }
    public StringBuilder Replace(char a, char c) {
        for (int i = 0; i < b.length(); i++)
            if (b.charAt(i) == a) b.setCharAt(i, c);
        return this;
    }
    public StringBuilder Clear() { b.setLength(0); return this; }
    public String ToString(int start, int n) { return b.substring(start, start + n); }
    public boolean Equals(StringBuilder o) { return o != null && b.toString().equals(o.b.toString()); }

    @Override
    public String toString() { return b.toString(); }
}
