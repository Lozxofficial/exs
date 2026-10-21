package java.io;

// Reads what DataOutputStream writes.
public class DataInputStream extends FilterInputStream implements DataInput {
    public DataInputStream(InputStream in) {
        super(in);
    }

    public final int read(byte[] b) throws IOException {
        return in.read(b, 0, b.length);
    }

    public final int read(byte[] b, int off, int len) throws IOException {
        return in.read(b, off, len);
    }

    public final void readFully(byte[] b) throws IOException {
        readFully(b, 0, b.length);
    }

    public final void readFully(byte[] b, int off, int len) throws IOException {
        java.util.Objects.checkFromIndexSize(off, len, b.length);
        int n = 0;
        while (n < len) {
            int count = in.read(b, off + n, len - n);
            if (count < 0) throw new EOFException();
            n += count;
        }
    }

    public final int skipBytes(int n) throws IOException {
        int total = 0, cur;
        while (total < n && (cur = (int) in.skip(n - total)) > 0) total += cur;
        return total;
    }

    private int next() throws IOException {
        int c = in.read();
        if (c < 0) throw new EOFException();
        return c;
    }

    public final boolean readBoolean() throws IOException {
        return next() != 0;
    }

    public final byte readByte() throws IOException {
        return (byte) next();
    }

    public final int readUnsignedByte() throws IOException {
        return next();
    }

    public final short readShort() throws IOException {
        return (short) readUnsignedShort();
    }

    public final int readUnsignedShort() throws IOException {
        int a = next(), b = next();
        return a << 8 | b;
    }

    public final char readChar() throws IOException {
        return (char) readUnsignedShort();
    }

    public final int readInt() throws IOException {
        int a = next(), b = next(), c = next(), d = next();
        return a << 24 | b << 16 | c << 8 | d;
    }

    public final long readLong() throws IOException {
        return (long) readInt() << 32 | (readInt() & 0xFFFFFFFFL);
    }

    public final float readFloat() throws IOException {
        return Float.intBitsToFloat(readInt());
    }

    public final double readDouble() throws IOException {
        return Double.longBitsToDouble(readLong());
    }

    @Deprecated
    public final String readLine() throws IOException {
        StringBuilder sb = new StringBuilder();
        int c = in.read();
        if (c < 0) return null;
        while (c >= 0 && c != '\n') {
            if (c == '\r') {
                if (!in.markSupported()) break;
                in.mark(1);
                if (in.read() != '\n') in.reset();
                break;
            }
            sb.append((char) c);
            c = in.read();
        }
        return sb.toString();
    }

    public final String readUTF() throws IOException {
        return readUTF(this);
    }

    public static final String readUTF(DataInput in) throws IOException {
        int len = in.readUnsignedShort();
        byte[] b = new byte[len];
        in.readFully(b);
        StringBuilder sb = new StringBuilder(len);
        for (int i = 0; i < len;) {
            int c = b[i] & 0xFF;
            if (c < 0x80) {
                sb.append((char) c);
                i++;
            } else if ((c & 0xE0) == 0xC0) {
                if (i + 1 >= len) throw new UTFDataFormatException("malformed input: partial character at end");
                int c2 = b[i + 1];
                if ((c2 & 0xC0) != 0x80) throw new UTFDataFormatException("malformed input around byte " + (i + 1));
                sb.append((char) ((c & 0x1F) << 6 | (c2 & 0x3F)));
                i += 2;
            } else if ((c & 0xF0) == 0xE0) {
                if (i + 2 >= len) throw new UTFDataFormatException("malformed input: partial character at end");
                int c2 = b[i + 1], c3 = b[i + 2];
                if ((c2 & 0xC0) != 0x80 || (c3 & 0xC0) != 0x80)
                    throw new UTFDataFormatException("malformed input around byte " + (i + 2));
                sb.append((char) ((c & 0x0F) << 12 | (c2 & 0x3F) << 6 | (c3 & 0x3F)));
                i += 3;
            } else {
                throw new UTFDataFormatException("malformed input around byte " + i);
            }
        }
        return sb.toString();
    }
}
