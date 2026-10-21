package java.io;

import java.util.ArrayList;
import java.util.List;
import java.util.stream.Stream;

public class BufferedReader extends Reader {
    private final Reader in;
    private char[] cb;
    private int nChars, nextChar;
    private boolean skipLF;
    private int markedChar = -1;

    public BufferedReader(Reader in) {
        this(in, 8192);
    }

    public BufferedReader(Reader in, int sz) {
        super(in);
        if (sz <= 0) throw new IllegalArgumentException("Buffer size <= 0");
        this.in = in;
        cb = new char[sz];
    }

    private boolean fill() throws IOException {
        int start = 0;
        if (markedChar >= 0) {
            int keep = nChars - markedChar;
            if (markedChar > 0) System.arraycopy(cb, markedChar, cb, 0, keep);
            else if (keep >= cb.length) cb = java.util.Arrays.copyOf(cb, cb.length * 2);
            nextChar -= markedChar;
            markedChar = 0;
            start = keep;
        }
        int n = in.read(cb, start, cb.length - start);
        if (n > 0) {
            nChars = start + n;
            if (markedChar < 0) nextChar = 0;
            return true;
        }
        nChars = start;
        return false;
    }

    public int read() throws IOException {
        for (;;) {
            if (nextChar >= nChars && !fill()) return -1;
            if (skipLF) {
                skipLF = false;
                if (cb[nextChar] == '\n') {
                    nextChar++;
                    continue;
                }
            }
            return cb[nextChar++];
        }
    }

    public int read(char[] cbuf, int off, int len) throws IOException {
        java.util.Objects.checkFromIndexSize(off, len, cbuf.length);
        if (len == 0) return 0;
        int c = read();
        if (c < 0) return -1;
        cbuf[off] = (char) c;
        int n = 1;
        while (n < len && nextChar < nChars) cbuf[off + n++] = cb[nextChar++];
        return n;
    }

    public String readLine() throws IOException {
        StringBuilder sb = null;
        for (;;) {
            if (nextChar >= nChars && !fill()) return sb == null ? null : sb.toString();
            if (skipLF) {
                skipLF = false;
                if (cb[nextChar] == '\n') {
                    nextChar++;
                    continue;
                }
            }
            int start = nextChar, i = start;
            while (i < nChars && cb[i] != '\n' && cb[i] != '\r') i++;
            if (sb == null) sb = new StringBuilder();
            sb.append(cb, start, i - start);
            if (i < nChars) {
                char c = cb[i];
                nextChar = i + 1;
                if (c == '\r') skipLF = true;
                return sb.toString();
            }
            nextChar = i;
        }
    }

    public long skip(long n) throws IOException {
        long done = 0;
        while (done < n && read() >= 0) done++;
        return done;
    }

    public boolean ready() throws IOException {
        return nextChar < nChars || in.ready();
    }

    public boolean markSupported() {
        return true;
    }

    public void mark(int readAheadLimit) throws IOException {
        markedChar = nextChar;
    }

    public void reset() throws IOException {
        if (markedChar < 0) throw new IOException("Stream not marked");
        nextChar = markedChar;
    }

    public void close() throws IOException {
        in.close();
    }

    public Stream<String> lines() {
        List<String> list = new ArrayList<>();
        try {
            String line;
            while ((line = readLine()) != null) list.add(line);
        } catch (IOException e) {
            throw new UncheckedIOException(e);
        }
        return list.stream();
    }
}
