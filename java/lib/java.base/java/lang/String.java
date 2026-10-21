package java.lang;

import java.nio.charset.Charset;
import jdk.internal.exs.Utf8;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.Formatter;
import java.util.Iterator;
import java.util.List;
import java.util.regex.Pattern;
import java.util.stream.IntStream;
import java.util.stream.Stream;

public final class String implements java.io.Serializable, Comparable<String>, CharSequence {
    private final char[] value;
    private int hash;

    public static final Comparator<String> CASE_INSENSITIVE_ORDER = (a, b) -> a.compareToIgnoreCase(b);

    public String() {
        value = new char[0];
    }

    public String(String original) {
        value = original.value;
        hash = original.hash;
    }

    public String(char[] value) {
        this.value = value.clone();
    }

    public String(char[] value, int offset, int count) {
        checkRange(offset, count, value.length);
        this.value = new char[count];
        System.arraycopy(value, offset, this.value, 0, count);
    }

    public String(int[] codePoints, int offset, int count) {
        checkRange(offset, count, codePoints.length);
        StringBuilder sb = new StringBuilder(count);
        for (int i = 0; i < count; i++) sb.appendCodePoint(codePoints[offset + i]);
        value = sb.toString().value;
    }

    public String(byte[] bytes) {
        this(bytes, 0, bytes.length);
    }

    public String(byte[] bytes, int offset, int length) {
        checkRange(offset, length, bytes.length);
        value = Utf8.decode(bytes, offset, length);
    }

    public String(byte[] bytes, Charset charset) {
        this(bytes, 0, bytes.length, charset);
    }

    public String(byte[] bytes, int offset, int length, Charset charset) {
        checkRange(offset, length, bytes.length);
        value = charset.decodeChars(bytes, offset, length);
    }

    public String(byte[] bytes, String charsetName) throws java.io.UnsupportedEncodingException {
        this(bytes, 0, bytes.length, Charset.lookup(charsetName));
    }

    public String(StringBuilder builder) {
        value = builder.toString().value;
    }

    public String(StringBuffer buffer) {
        value = buffer.toString().value;
    }

    // takes the array without copying it
    String(char[] value, boolean share) {
        this.value = value;
    }

    static void checkRange(int offset, int count, int length) {
        if (offset < 0 || count < 0 || offset > length - count)
            throw new StringIndexOutOfBoundsException(
                    "offset " + offset + ", count " + count + ", length " + length);
    }

    static void checkIndex(int index, int length) {
        if (index < 0 || index >= length)
            throw new StringIndexOutOfBoundsException("Index " + index + " out of bounds for length " + length);
    }

    static void checkBoundsBeginEnd(int begin, int end, int length) {
        if (begin < 0 || begin > end || end > length)
            throw new StringIndexOutOfBoundsException(
                    "begin " + begin + ", end " + end + ", length " + length);
    }

    char[] value() {
        return value;
    }

    public int length() {
        return value.length;
    }

    public boolean isEmpty() {
        return value.length == 0;
    }

    public char charAt(int index) {
        checkIndex(index, value.length);
        return value[index];
    }

    public int codePointAt(int index) {
        checkIndex(index, value.length);
        return Character.codePointAt(value, index);
    }

    public int codePointCount(int beginIndex, int endIndex) {
        checkBoundsBeginEnd(beginIndex, endIndex, value.length);
        int n = 0;
        for (int i = beginIndex; i < endIndex; i++) {
            if (Character.isHighSurrogate(value[i]) && i + 1 < endIndex && Character.isLowSurrogate(value[i + 1])) i++;
            n++;
        }
        return n;
    }

    public void getChars(int srcBegin, int srcEnd, char[] dst, int dstBegin) {
        checkBoundsBeginEnd(srcBegin, srcEnd, value.length);
        System.arraycopy(value, srcBegin, dst, dstBegin, srcEnd - srcBegin);
    }

    public byte[] getBytes() {
        return Utf8.encode(value, 0, value.length);
    }

    public byte[] getBytes(Charset charset) {
        return charset.encodeChars(value, 0, value.length);
    }

    public byte[] getBytes(String charsetName) throws java.io.UnsupportedEncodingException {
        return getBytes(Charset.lookup(charsetName));
    }

    public boolean equals(Object anObject) {
        if (this == anObject) return true;
        if (!(anObject instanceof String s)) return false;
        char[] a = value, b = s.value;
        if (a.length != b.length) return false;
        for (int i = 0; i < a.length; i++)
            if (a[i] != b[i]) return false;
        return true;
    }

    public boolean contentEquals(CharSequence cs) {
        if (cs.length() != value.length) return false;
        for (int i = 0; i < value.length; i++)
            if (value[i] != cs.charAt(i)) return false;
        return true;
    }

    public boolean contentEquals(StringBuffer sb) {
        return contentEquals((CharSequence) sb);
    }

    public boolean equalsIgnoreCase(String other) {
        return other != null && other.value.length == value.length && regionMatches(true, 0, other, 0, value.length);
    }

    public int compareTo(String other) {
        char[] a = value, b = other.value;
        int n = Math.min(a.length, b.length);
        for (int i = 0; i < n; i++)
            if (a[i] != b[i]) return a[i] - b[i];
        return a.length - b.length;
    }

    public int compareToIgnoreCase(String other) {
        char[] a = value, b = other.value;
        int n = Math.min(a.length, b.length);
        for (int i = 0; i < n; i++) {
            char x = a[i], y = b[i];
            if (x != y) {
                x = Character.toLowerCase(Character.toUpperCase(x));
                y = Character.toLowerCase(Character.toUpperCase(y));
                if (x != y) return x - y;
            }
        }
        return a.length - b.length;
    }

    public boolean regionMatches(int toffset, String other, int ooffset, int len) {
        return regionMatches(false, toffset, other, ooffset, len);
    }

    public boolean regionMatches(boolean ignoreCase, int toffset, String other, int ooffset, int len) {
        if (ooffset < 0 || toffset < 0 || toffset > (long) value.length - len || ooffset > (long) other.value.length - len)
            return false;
        for (int i = 0; i < len; i++) {
            char a = value[toffset + i], b = other.value[ooffset + i];
            if (a == b) continue;
            if (!ignoreCase) return false;
            char ua = Character.toUpperCase(a), ub = Character.toUpperCase(b);
            if (ua != ub && Character.toLowerCase(ua) != Character.toLowerCase(ub)) return false;
        }
        return true;
    }

    public boolean startsWith(String prefix, int toffset) {
        if (toffset < 0 || toffset > value.length - prefix.value.length) return false;
        for (int i = 0; i < prefix.value.length; i++)
            if (value[toffset + i] != prefix.value[i]) return false;
        return true;
    }

    public boolean startsWith(String prefix) {
        return startsWith(prefix, 0);
    }

    public boolean endsWith(String suffix) {
        return startsWith(suffix, value.length - suffix.value.length);
    }

    public int hashCode() {
        int h = hash;
        if (h == 0) {
            for (char c : value) h = 31 * h + c;
            hash = h;
        }
        return h;
    }

    public int indexOf(int ch) {
        return indexOf(ch, 0);
    }

    public int indexOf(int ch, int fromIndex) {
        if (fromIndex < 0) fromIndex = 0;
        if (ch >= Character.MIN_SUPPLEMENTARY_CODE_POINT) return indexOf(new String(Character.toChars(ch)), fromIndex);
        for (int i = fromIndex; i < value.length; i++)
            if (value[i] == ch) return i;
        return -1;
    }

    public int indexOf(int ch, int beginIndex, int endIndex) {
        checkBoundsBeginEnd(beginIndex, endIndex, value.length);
        for (int i = beginIndex; i < endIndex; i++)
            if (value[i] == ch) return i;
        return -1;
    }

    public int lastIndexOf(int ch) {
        return lastIndexOf(ch, value.length - 1);
    }

    public int lastIndexOf(int ch, int fromIndex) {
        if (ch >= Character.MIN_SUPPLEMENTARY_CODE_POINT)
            return lastIndexOf(new String(Character.toChars(ch)), fromIndex);
        for (int i = Math.min(fromIndex, value.length - 1); i >= 0; i--)
            if (value[i] == ch) return i;
        return -1;
    }

    public int indexOf(String str) {
        return indexOf(str, 0);
    }

    public int indexOf(String str, int fromIndex) {
        return indexOf(value, value.length, str.value, fromIndex);
    }

    static int indexOf(char[] src, int srcLen, char[] target, int fromIndex) {
        if (fromIndex < 0) fromIndex = 0;
        int n = target.length;
        if (n == 0) return Math.min(fromIndex, srcLen);
        outer:
        for (int i = fromIndex; i <= srcLen - n; i++) {
            for (int k = 0; k < n; k++)
                if (src[i + k] != target[k]) continue outer;
            return i;
        }
        return -1;
    }

    public int lastIndexOf(String str) {
        return lastIndexOf(str, value.length);
    }

    public int lastIndexOf(String str, int fromIndex) {
        return lastIndexOf(value, value.length, str.value, fromIndex);
    }

    static int lastIndexOf(char[] src, int srcLen, char[] target, int fromIndex) {
        int n = target.length;
        int start = Math.min(fromIndex, srcLen - n);
        outer:
        for (int i = start; i >= 0; i--) {
            for (int k = 0; k < n; k++)
                if (src[i + k] != target[k]) continue outer;
            return i;
        }
        return -1;
    }

    public String substring(int beginIndex) {
        return substring(beginIndex, value.length);
    }

    public String substring(int beginIndex, int endIndex) {
        checkBoundsBeginEnd(beginIndex, endIndex, value.length);
        if (beginIndex == 0 && endIndex == value.length) return this;
        char[] c = new char[endIndex - beginIndex];
        System.arraycopy(value, beginIndex, c, 0, c.length);
        return new String(c, true);
    }

    public CharSequence subSequence(int beginIndex, int endIndex) {
        return substring(beginIndex, endIndex);
    }

    public String concat(String str) {
        if (str.isEmpty()) return this;
        char[] c = new char[value.length + str.value.length];
        System.arraycopy(value, 0, c, 0, value.length);
        System.arraycopy(str.value, 0, c, value.length, str.value.length);
        return new String(c, true);
    }

    public String replace(char oldChar, char newChar) {
        if (oldChar == newChar || indexOf(oldChar) < 0) return this;
        char[] c = value.clone();
        for (int i = 0; i < c.length; i++)
            if (c[i] == oldChar) c[i] = newChar;
        return new String(c, true);
    }

    public String replace(CharSequence target, CharSequence replacement) {
        String t = target.toString(), r = replacement.toString();
        int i = indexOf(t);
        if (i < 0) return this;
        StringBuilder sb = new StringBuilder();
        int from = 0;
        if (t.isEmpty()) {
            for (int k = 0; k < value.length; k++) sb.append(r).append(value[k]);
            return sb.append(r).toString();
        }
        while (i >= 0) {
            sb.append(value, from, i - from).append(r);
            from = i + t.length();
            i = indexOf(t, from);
        }
        sb.append(value, from, value.length - from);
        return sb.toString();
    }

    public boolean matches(String regex) {
        return Pattern.matches(regex, this);
    }

    public boolean contains(CharSequence s) {
        return indexOf(s.toString()) >= 0;
    }

    public String replaceFirst(String regex, String replacement) {
        return Pattern.compile(regex).matcher(this).replaceFirst(replacement);
    }

    public String replaceAll(String regex, String replacement) {
        return Pattern.compile(regex).matcher(this).replaceAll(replacement);
    }

    public String[] split(String regex) {
        return split(regex, 0);
    }

    public String[] split(String regex, int limit) {
        // the fast path for a one-character literal, as the JDK has
        char ch;
        if ((regex.value.length == 1 && ".$|()[{^?*+\\".indexOf(ch = regex.charAt(0)) == -1)
                || (regex.length() == 2 && regex.charAt(0) == '\\' && ((ch = regex.charAt(1)) - '0' | '9' - ch) < 0
                        && (ch - 'a' | 'z' - ch) < 0 && (ch - 'A' | 'Z' - ch) < 0)) {
            ArrayList<String> list = new ArrayList<>();
            int off = 0, next;
            boolean limited = limit > 0;
            while ((next = indexOf(ch, off)) != -1) {
                if (!limited || list.size() < limit - 1) {
                    list.add(substring(off, next));
                    off = next + 1;
                } else {
                    break;
                }
            }
            if (off == 0) return new String[] {this};
            if (!limited || list.size() < limit) list.add(substring(off, value.length));
            int size = list.size();
            if (limit == 0)
                while (size > 0 && list.get(size - 1).isEmpty()) size--;
            String[] result = new String[size];
            return list.subList(0, size).toArray(result);
        }
        return Pattern.compile(regex).split(this, limit);
    }

    public static String join(CharSequence delimiter, CharSequence... elements) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < elements.length; i++) {
            if (i > 0) sb.append(delimiter);
            sb.append(elements[i]);
        }
        return sb.toString();
    }

    public static String join(CharSequence delimiter, Iterable<? extends CharSequence> elements) {
        StringBuilder sb = new StringBuilder();
        boolean first = true;
        for (CharSequence cs : elements) {
            if (!first) sb.append(delimiter);
            sb.append(cs);
            first = false;
        }
        return sb.toString();
    }

    public String toLowerCase() {
        char[] c = null;
        for (int i = 0; i < value.length; i++) {
            char l = Character.toLowerCase(value[i]);
            if (l != value[i]) {
                if (c == null) c = value.clone();
                c[i] = l;
            }
        }
        return c == null ? this : new String(c, true);
    }

    public String toLowerCase(java.util.Locale locale) {
        return toLowerCase();
    }

    public String toUpperCase() {
        StringBuilder sb = null;
        for (int i = 0; i < value.length; i++) {
            char ch = value[i];
            if (ch == 'ß') { // sharp s
                if (sb == null) sb = new StringBuilder().append(value, 0, i);
                sb.append("SS");
                continue;
            }
            char u = Character.toUpperCase(ch);
            if (sb == null && u != ch) sb = new StringBuilder().append(value, 0, i);
            if (sb != null) sb.append(u);
        }
        return sb == null ? this : sb.toString();
    }

    public String toUpperCase(java.util.Locale locale) {
        return toUpperCase();
    }

    public String trim() {
        int st = 0, len = value.length;
        while (st < len && value[st] <= ' ') st++;
        while (st < len && value[len - 1] <= ' ') len--;
        return st > 0 || len < value.length ? substring(st, len) : this;
    }

    public String strip() {
        int st = 0, len = value.length;
        while (st < len && Character.isWhitespace(value[st])) st++;
        while (st < len && Character.isWhitespace(value[len - 1])) len--;
        return substring(st, len);
    }

    public String stripLeading() {
        int st = 0;
        while (st < value.length && Character.isWhitespace(value[st])) st++;
        return substring(st);
    }

    public String stripTrailing() {
        int len = value.length;
        while (len > 0 && Character.isWhitespace(value[len - 1])) len--;
        return substring(0, len);
    }

    public boolean isBlank() {
        for (char c : value)
            if (!Character.isWhitespace(c)) return false;
        return true;
    }

    public Stream<String> lines() {
        List<String> list = new ArrayList<>();
        int start = 0, n = value.length;
        for (int i = 0; i < n; i++) {
            char c = value[i];
            if (c == '\n' || c == '\r') {
                list.add(substring(start, i));
                if (c == '\r' && i + 1 < n && value[i + 1] == '\n') i++;
                start = i + 1;
            }
        }
        if (start < n) list.add(substring(start, n));
        return list.stream();
    }

    public String indent(int n) {
        if (isEmpty()) return "";
        StringBuilder sb = new StringBuilder();
        Iterator<String> it = lines().iterator();
        while (it.hasNext()) {
            String line = it.next();
            if (n > 0) sb.append(" ".repeat(n)).append(line);
            else if (n < 0) {
                int strip = 0;
                while (strip < -n && strip < line.length() && Character.isWhitespace(line.charAt(strip))) strip++;
                sb.append(line, strip, line.length());
            } else sb.append(line);
            sb.append('\n');
        }
        return sb.toString();
    }

    public String stripIndent() {
        List<String> lines = new ArrayList<>();
        lines().forEach(lines::add);
        boolean lastBlank = !isEmpty() && (value[value.length - 1] == '\n' || value[value.length - 1] == '\r');
        if (lastBlank) lines.add("");
        int min = Integer.MAX_VALUE;
        for (int i = 0; i < lines.size(); i++) {
            String l = lines.get(i);
            if (l.isBlank() && i != lines.size() - 1) continue;
            int k = 0;
            while (k < l.length() && Character.isWhitespace(l.charAt(k))) k++;
            min = Math.min(min, k);
        }
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < lines.size(); i++) {
            String l = lines.get(i);
            if (i > 0) sb.append('\n');
            sb.append(l.isBlank() ? "" : l.substring(Math.min(min, l.length())).stripTrailing());
        }
        return sb.toString();
    }

    public String translateEscapes() {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < value.length; i++) {
            char c = value[i];
            if (c != '\\' || i + 1 >= value.length) {
                sb.append(c);
                continue;
            }
            c = value[++i];
            switch (c) {
                case 'b' -> sb.append('\b');
                case 'f' -> sb.append('\f');
                case 'n' -> sb.append('\n');
                case 'r' -> sb.append('\r');
                case 's' -> sb.append(' ');
                case 't' -> sb.append('\t');
                case '\'', '"', '\\' -> sb.append(c);
                case '\n' -> {}
                default -> {
                    if (c >= '0' && c <= '7') {
                        int v = c - '0';
                        int limit = c <= '3' ? 2 : 1;
                        while (limit-- > 0 && i + 1 < value.length && value[i + 1] >= '0' && value[i + 1] <= '7')
                            v = v * 8 + (value[++i] - '0');
                        sb.append((char) v);
                    } else {
                        throw new IllegalArgumentException("Invalid escape sequence: \\" + c);
                    }
                }
            }
        }
        return sb.toString();
    }

    public <R> R transform(java.util.function.Function<? super String, ? extends R> f) {
        return f.apply(this);
    }

    public String repeat(int count) {
        if (count < 0) throw new IllegalArgumentException("count is negative: " + count);
        if (count == 1) return this;
        if ((long) value.length * count > Integer.MAX_VALUE)
            throw new OutOfMemoryError("Required length exceeds implementation limit");
        char[] c = new char[value.length * count];
        for (int i = 0; i < count; i++) System.arraycopy(value, 0, c, i * value.length, value.length);
        return new String(c, true);
    }

    public IntStream chars() {
        int[] a = new int[value.length];
        for (int i = 0; i < a.length; i++) a[i] = value[i];
        return IntStream.of(a);
    }

    public IntStream codePoints() {
        int[] a = new int[codePointCount(0, value.length)];
        for (int i = 0, k = 0; i < value.length; k++) {
            int cp = Character.codePointAt(value, i);
            a[k] = cp;
            i += Character.charCount(cp);
        }
        return IntStream.of(a);
    }

    public char[] toCharArray() {
        return value.clone();
    }

    public String toString() {
        return this;
    }

    public static String format(String format, Object... args) {
        return new Formatter().format(format, args).toString();
    }

    public static String format(java.util.Locale l, String format, Object... args) {
        return format(format, args);
    }

    public String formatted(Object... args) {
        return format(this, args);
    }

    public static String valueOf(Object obj) {
        return obj == null ? "null" : obj.toString();
    }

    public static String valueOf(char[] data) {
        return new String(data);
    }

    public static String valueOf(char[] data, int offset, int count) {
        return new String(data, offset, count);
    }

    public static String copyValueOf(char[] data, int offset, int count) {
        return new String(data, offset, count);
    }

    public static String copyValueOf(char[] data) {
        return new String(data);
    }

    public static String valueOf(boolean b) {
        return b ? "true" : "false";
    }

    public static String valueOf(char c) {
        return new String(new char[] {c}, true);
    }

    public static String valueOf(int i) {
        return Integer.toString(i);
    }

    public static String valueOf(long l) {
        return Long.toString(l);
    }

    public static String valueOf(float f) {
        return Float.toString(f);
    }

    public static String valueOf(double d) {
        return Double.toString(d);
    }

    public native String intern();
}
