package jdk.internal.exs;

// UTF-8 encoding and decoding for String and the I/O classes.
public final class Utf8 {
    private Utf8() {}

    public static char[] decode(byte[] b, int off, int len) {
        char[] out = new char[len];
        int n = 0, end = off + len;
        for (int i = off; i < end;) {
            int c = b[i++] & 0xFF;
            if (c < 0x80) {
                out[n++] = (char) c;
                continue;
            }
            int need, cp;
            if ((c & 0xE0) == 0xC0) {
                need = 1;
                cp = c & 0x1F;
            } else if ((c & 0xF0) == 0xE0) {
                need = 2;
                cp = c & 0x0F;
            } else if ((c & 0xF8) == 0xF0) {
                need = 3;
                cp = c & 0x07;
            } else {
                out[n++] = '�';
                continue;
            }
            boolean ok = i + need <= end;
            for (int k = 0; ok && k < need; k++) {
                int cc = b[i + k] & 0xFF;
                if ((cc & 0xC0) != 0x80) ok = false;
                else cp = cp << 6 | (cc & 0x3F);
            }
            if (!ok) {
                out[n++] = '�';
                continue;
            }
            i += need;
            if (cp >= 0x10000) {
                if (n + 2 > out.length) out = java.util.Arrays.copyOf(out, out.length * 2 + 2);
                out[n++] = Character.highSurrogate(cp);
                out[n++] = Character.lowSurrogate(cp);
            } else {
                out[n++] = (char) cp;
            }
        }
        return n == out.length ? out : java.util.Arrays.copyOf(out, n);
    }

    public static byte[] encode(char[] c, int off, int len) {
        byte[] out = new byte[len * 3];
        int n = 0, end = off + len;
        for (int i = off; i < end; i++) {
            int cp = c[i];
            if (Character.isHighSurrogate(c[i]) && i + 1 < end && Character.isLowSurrogate(c[i + 1])) {
                cp = Character.toCodePoint(c[i], c[++i]);
            } else if (Character.isSurrogate(c[i])) {
                cp = '?';
            }
            if (cp < 0x80) {
                out[n++] = (byte) cp;
            } else if (cp < 0x800) {
                out[n++] = (byte) (0xC0 | cp >> 6);
                out[n++] = (byte) (0x80 | (cp & 0x3F));
            } else if (cp < 0x10000) {
                out[n++] = (byte) (0xE0 | cp >> 12);
                out[n++] = (byte) (0x80 | (cp >> 6 & 0x3F));
                out[n++] = (byte) (0x80 | (cp & 0x3F));
            } else {
                out[n++] = (byte) (0xF0 | cp >> 18);
                out[n++] = (byte) (0x80 | (cp >> 12 & 0x3F));
                out[n++] = (byte) (0x80 | (cp >> 6 & 0x3F));
                out[n++] = (byte) (0x80 | (cp & 0x3F));
            }
        }
        return java.util.Arrays.copyOf(out, n);
    }
}
