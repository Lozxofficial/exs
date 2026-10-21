package java.io;

public class StringReader extends Reader {
    private final String str;
    private int next, mark;

    public StringReader(String s) {
        str = s;
    }

    public int read() throws IOException {
        return next < str.length() ? str.charAt(next++) : -1;
    }

    public int read(char[] cbuf, int off, int len) throws IOException {
        java.util.Objects.checkFromIndexSize(off, len, cbuf.length);
        if (len == 0) return 0;
        if (next >= str.length()) return -1;
        int n = Math.min(str.length() - next, len);
        str.getChars(next, next + n, cbuf, off);
        next += n;
        return n;
    }

    public boolean ready() {
        return true;
    }

    public boolean markSupported() {
        return true;
    }

    public void mark(int readAheadLimit) {
        mark = next;
    }

    public void reset() {
        next = mark;
    }

    public void close() {}
}
