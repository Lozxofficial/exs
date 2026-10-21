package java.io;

// Java primitives in big-endian order, and strings in modified UTF-8.
public class DataOutputStream extends FilterOutputStream implements DataOutput {
    protected int written;

    public DataOutputStream(OutputStream out) {
        super(out);
    }

    private void inc(int n) {
        written += n;
        if (written < 0) written = Integer.MAX_VALUE;
    }

    public void write(int b) throws IOException {
        out.write(b);
        inc(1);
    }

    public void write(byte[] b, int off, int len) throws IOException {
        out.write(b, off, len);
        inc(len);
    }

    public void flush() throws IOException {
        out.flush();
    }

    public final void writeBoolean(boolean v) throws IOException {
        write(v ? 1 : 0);
    }

    public final void writeByte(int v) throws IOException {
        write(v);
    }

    public final void writeShort(int v) throws IOException {
        write(new byte[] {(byte) (v >>> 8), (byte) v}, 0, 2);
    }

    public final void writeChar(int v) throws IOException {
        writeShort(v);
    }

    public final void writeInt(int v) throws IOException {
        write(new byte[] {(byte) (v >>> 24), (byte) (v >>> 16), (byte) (v >>> 8), (byte) v}, 0, 4);
    }

    public final void writeLong(long v) throws IOException {
        byte[] b = new byte[8];
        for (int i = 0; i < 8; i++) b[i] = (byte) (v >>> (56 - 8 * i));
        write(b, 0, 8);
    }

    public final void writeFloat(float v) throws IOException {
        writeInt(Float.floatToIntBits(v));
    }

    public final void writeDouble(double v) throws IOException {
        writeLong(Double.doubleToLongBits(v));
    }

    public final void writeBytes(String s) throws IOException {
        for (int i = 0; i < s.length(); i++) write((byte) s.charAt(i));
    }

    public final void writeChars(String s) throws IOException {
        for (int i = 0; i < s.length(); i++) writeChar(s.charAt(i));
    }

    public final void writeUTF(String s) throws IOException {
        ByteArrayOutputStream b = new ByteArrayOutputStream(s.length() + 2);
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c >= 1 && c < 0x80) {
                b.write(c);
            } else if (c < 0x800) {
                b.write(0xC0 | c >> 6);
                b.write(0x80 | (c & 0x3F));
            } else {
                b.write(0xE0 | c >> 12);
                b.write(0x80 | (c >> 6 & 0x3F));
                b.write(0x80 | (c & 0x3F));
            }
        }
        if (b.size() > 65535) throw new UTFDataFormatException("encoded string (" + s.substring(0, 8) + "..." + ") too long: " + b.size() + " bytes");
        writeShort(b.size());
        write(b.toByteArray(), 0, b.size());
    }

    public final int size() {
        return written;
    }
}
