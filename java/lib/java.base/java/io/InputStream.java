package java.io;

import java.util.Arrays;
import java.util.Objects;

public abstract class InputStream implements Closeable {
    public InputStream() {}

    public static InputStream nullInputStream() {
        return new InputStream() {
            public int read() {
                return -1;
            }
        };
    }

    public abstract int read() throws IOException;

    public int read(byte[] b) throws IOException {
        return read(b, 0, b.length);
    }

    public int read(byte[] b, int off, int len) throws IOException {
        Objects.checkFromIndexSize(off, len, b.length);
        if (len == 0) return 0;
        int c = read();
        if (c == -1) return -1;
        b[off] = (byte) c;
        int i = 1;
        for (; i < len; i++) {
            c = read();
            if (c == -1) break;
            b[off + i] = (byte) c;
        }
        return i;
    }

    public byte[] readAllBytes() throws IOException {
        byte[] buf = new byte[8192];
        int n = 0, r;
        while ((r = read(buf, n, buf.length - n)) > 0) {
            n += r;
            if (n == buf.length) buf = Arrays.copyOf(buf, buf.length * 2);
        }
        return Arrays.copyOf(buf, n);
    }

    public byte[] readNBytes(int len) throws IOException {
        byte[] buf = new byte[len];
        int n = readNBytes(buf, 0, len);
        return n == len ? buf : Arrays.copyOf(buf, n);
    }

    public int readNBytes(byte[] b, int off, int len) throws IOException {
        int n = 0;
        while (n < len) {
            int r = read(b, off + n, len - n);
            if (r < 0) break;
            n += r;
        }
        return n;
    }

    public long skip(long n) throws IOException {
        long done = 0;
        while (done < n && read() >= 0) done++;
        return done;
    }

    public void skipNBytes(long n) throws IOException {
        if (skip(n) < n) throw new EOFException();
    }

    public int available() throws IOException {
        return 0;
    }

    public void close() throws IOException {}

    public void mark(int readlimit) {}

    public void reset() throws IOException {
        throw new IOException("mark/reset not supported");
    }

    public boolean markSupported() {
        return false;
    }

    public long transferTo(OutputStream out) throws IOException {
        byte[] buf = new byte[8192];
        long total = 0;
        int r;
        while ((r = read(buf)) > 0) {
            out.write(buf, 0, r);
            total += r;
        }
        return total;
    }
}
