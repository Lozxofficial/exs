package java.io;

import java.nio.charset.Charset;

// Decodes UTF-8 (or Latin-1/ASCII) from a byte stream.
public class InputStreamReader extends Reader {
    private final InputStream in;
    private final Charset charset;
    private final byte[] bytes = new byte[8192];
    private int bpos, blen;
    private int pendingLow = -1;

    public InputStreamReader(InputStream in) {
        this(in, Charset.defaultCharset());
    }

    public InputStreamReader(InputStream in, String charsetName) throws UnsupportedEncodingException {
        this(in, Charset.lookup(charsetName));
    }

    public InputStreamReader(InputStream in, Charset cs) {
        super(in);
        this.in = in;
        this.charset = cs;
    }

    public String getEncoding() {
        return charset.name();
    }

    private int nextByte() throws IOException {
        if (bpos >= blen) {
            blen = in.read(bytes, 0, bytes.length);
            bpos = 0;
            if (blen <= 0) {
                blen = 0;
                return -1;
            }
        }
        return bytes[bpos++] & 0xFF;
    }

    private int readChar() throws IOException {
        if (pendingLow >= 0) {
            int c = pendingLow;
            pendingLow = -1;
            return c;
        }
        int b = nextByte();
        if (b < 0x80 || !charset.isUtf8()) return b;
        int need, cp;
        if ((b & 0xE0) == 0xC0) {
            need = 1;
            cp = b & 0x1F;
        } else if ((b & 0xF0) == 0xE0) {
            need = 2;
            cp = b & 0x0F;
        } else if ((b & 0xF8) == 0xF0) {
            need = 3;
            cp = b & 0x07;
        } else {
            return 0xFFFD;
        }
        for (int i = 0; i < need; i++) {
            int c = nextByte();
            if (c < 0 || (c & 0xC0) != 0x80) {
                if (c >= 0) bpos--;
                return 0xFFFD;
            }
            cp = cp << 6 | (c & 0x3F);
        }
        if (cp >= 0x10000) {
            pendingLow = Character.lowSurrogate(cp);
            return Character.highSurrogate(cp);
        }
        return cp;
    }

    public int read() throws IOException {
        return readChar();
    }

    public int read(char[] cbuf, int off, int len) throws IOException {
        java.util.Objects.checkFromIndexSize(off, len, cbuf.length);
        if (len == 0) return 0;
        int n = 0;
        while (n < len) {
            int c = readChar();
            if (c < 0) break;
            cbuf[off + n++] = (char) c;
            if (bpos >= blen && pendingLow < 0) break; // don't block for more than is there
        }
        return n == 0 ? -1 : n;
    }

    public boolean ready() throws IOException {
        return bpos < blen || pendingLow >= 0 || in.available() > 0;
    }

    public void close() throws IOException {
        in.close();
    }
}
