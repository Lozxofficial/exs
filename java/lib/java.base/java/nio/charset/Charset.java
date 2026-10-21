package java.nio.charset;

import java.util.Locale;
import jdk.internal.exs.Utf8;

// UTF-8, ISO-8859-1 and US-ASCII.
public abstract class Charset implements Comparable<Charset> {
    private final String name;
    private final String[] aliases;

    static final Charset UTF8 = new Charset("UTF-8", "utf8") {
        public char[] decodeChars(byte[] b, int off, int len) {
            return Utf8.decode(b, off, len);
        }

        public byte[] encodeChars(char[] c, int off, int len) {
            return Utf8.encode(c, off, len);
        }

        public boolean isUtf8() {
            return true;
        }
    };
    static final Charset LATIN1 = new Charset("ISO-8859-1", "latin1", "iso8859-1", "iso_8859_1") {
        public char[] decodeChars(byte[] b, int off, int len) {
            char[] c = new char[len];
            for (int i = 0; i < len; i++) c[i] = (char) (b[off + i] & 0xFF);
            return c;
        }

        public byte[] encodeChars(char[] c, int off, int len) {
            byte[] b = new byte[len];
            for (int i = 0; i < len; i++) b[i] = c[off + i] < 256 ? (byte) c[off + i] : (byte) '?';
            return b;
        }
    };
    static final Charset ASCII = new Charset("US-ASCII", "ascii", "us_ascii") {
        public char[] decodeChars(byte[] b, int off, int len) {
            char[] c = new char[len];
            for (int i = 0; i < len; i++) c[i] = b[off + i] >= 0 ? (char) b[off + i] : '�';
            return c;
        }

        public byte[] encodeChars(char[] c, int off, int len) {
            byte[] b = new byte[len];
            for (int i = 0; i < len; i++) b[i] = c[off + i] < 128 ? (byte) c[off + i] : (byte) '?';
            return b;
        }
    };

    protected Charset(String canonicalName, String... aliases) {
        this.name = canonicalName;
        this.aliases = aliases;
    }

    public abstract char[] decodeChars(byte[] b, int off, int len);

    public abstract byte[] encodeChars(char[] c, int off, int len);

    public boolean isUtf8() {
        return false;
    }

    public static Charset defaultCharset() {
        return UTF8;
    }

    public static Charset forName(String charsetName) {
        Charset c = find(charsetName);
        if (c == null) throw new UnsupportedCharsetException(charsetName);
        return c;
    }

    public static Charset forName(String charsetName, Charset fallback) {
        Charset c = find(charsetName);
        return c == null ? fallback : c;
    }

    // for the classes that throw UnsupportedEncodingException
    public static Charset lookup(String charsetName) throws java.io.UnsupportedEncodingException {
        if (charsetName == null) throw new NullPointerException("charsetName");
        Charset c = find(charsetName);
        if (c == null) throw new java.io.UnsupportedEncodingException(charsetName);
        return c;
    }

    private static Charset find(String n) {
        for (Charset c : new Charset[] {UTF8, LATIN1, ASCII}) {
            if (c.name.equalsIgnoreCase(n)) return c;
            for (String a : c.aliases)
                if (a.equalsIgnoreCase(n)) return c;
        }
        return null;
    }

    public static boolean isSupported(String charsetName) {
        return find(charsetName) != null;
    }

    public final String name() {
        return name;
    }

    public String displayName() {
        return name;
    }

    public String displayName(Locale locale) {
        return name;
    }

    public final int compareTo(Charset that) {
        return name.compareToIgnoreCase(that.name);
    }

    public final String toString() {
        return name;
    }
}
