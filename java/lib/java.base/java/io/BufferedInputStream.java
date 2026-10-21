package java.io;

public class BufferedInputStream extends FilterInputStream {
    protected byte[] buf;
    protected int count, pos, markpos = -1, marklimit;

    public BufferedInputStream(InputStream in) {
        this(in, 8192);
    }

    public BufferedInputStream(InputStream in, int size) {
        super(in);
        if (size <= 0) throw new IllegalArgumentException("Buffer size <= 0");
        buf = new byte[size];
    }

    private boolean fill() throws IOException {
        if (markpos < 0) {
            pos = 0;
            count = 0;
        } else if (pos >= buf.length) {
            if (markpos > 0) {
                System.arraycopy(buf, markpos, buf, 0, pos - markpos);
                pos -= markpos;
                count = pos;
                markpos = 0;
            } else if (buf.length < marklimit) {
                buf = java.util.Arrays.copyOf(buf, Math.min(buf.length * 2, marklimit));
            } else {
                markpos = -1;
                pos = count = 0;
            }
        }
        int n = in.read(buf, pos, buf.length - pos);
        if (n > 0) count = pos + n;
        return n > 0;
    }

    public int read() throws IOException {
        if (pos >= count && !fill()) return -1;
        return buf[pos++] & 0xff;
    }

    public int read(byte[] b, int off, int len) throws IOException {
        java.util.Objects.checkFromIndexSize(off, len, b.length);
        if (len == 0) return 0;
        int avail = count - pos;
        if (avail <= 0) {
            if (len >= buf.length && markpos < 0) return in.read(b, off, len);
            if (!fill()) return -1;
            avail = count - pos;
        }
        int n = Math.min(avail, len);
        System.arraycopy(buf, pos, b, off, n);
        pos += n;
        return n;
    }

    public int available() throws IOException {
        return count - pos + in.available();
    }

    public void mark(int readlimit) {
        marklimit = readlimit;
        markpos = pos;
    }

    public void reset() throws IOException {
        if (markpos < 0) throw new IOException("Resetting to invalid mark");
        pos = markpos;
    }

    public boolean markSupported() {
        return true;
    }
}
