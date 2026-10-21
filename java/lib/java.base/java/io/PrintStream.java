package java.io;

import java.nio.charset.Charset;
import java.util.Formatter;
import java.util.Locale;

public class PrintStream extends FilterOutputStream implements Appendable, Closeable {
    private final boolean autoFlush;
    private boolean trouble, closing;
    private final Charset charset;

    public PrintStream(OutputStream out) {
        this(out, false);
    }

    public PrintStream(OutputStream out, boolean autoFlush) {
        this(out, autoFlush, Charset.defaultCharset());
    }

    public PrintStream(OutputStream out, boolean autoFlush, String encoding) throws UnsupportedEncodingException {
        this(out, autoFlush, Charset.lookup(encoding));
    }

    public PrintStream(OutputStream out, boolean autoFlush, Charset charset) {
        super(java.util.Objects.requireNonNull(out, "Null output stream"));
        this.autoFlush = autoFlush;
        this.charset = charset;
    }

    public PrintStream(String fileName) throws FileNotFoundException {
        this(new BufferedOutputStream(new FileOutputStream(fileName)), false);
    }

    public PrintStream(File file) throws FileNotFoundException {
        this(new BufferedOutputStream(new FileOutputStream(file)), false);
    }

    public Charset charset() {
        return charset;
    }

    public void flush() {
        try {
            out.flush();
        } catch (IOException e) {
            trouble = true;
        }
    }

    public void close() {
        if (closing) return;
        closing = true;
        try {
            out.close();
        } catch (IOException e) {
            trouble = true;
        }
    }

    public boolean checkError() {
        flush();
        return trouble;
    }

    protected void setError() {
        trouble = true;
    }

    protected void clearError() {
        trouble = false;
    }

    public void write(int b) {
        try {
            out.write(b);
            if (b == '\n' && autoFlush) out.flush();
        } catch (IOException e) {
            trouble = true;
        }
    }

    public void write(byte[] buf, int off, int len) {
        try {
            out.write(buf, off, len);
            if (autoFlush) out.flush();
        } catch (IOException e) {
            trouble = true;
        }
    }

    public void write(byte[] buf) throws IOException {
        write(buf, 0, buf.length);
    }

    public void writeBytes(byte[] buf) {
        write(buf, 0, buf.length);
    }

    private void writeText(String s) {
        try {
            byte[] b = charset.encodeChars(s.toCharArray(), 0, s.length());
            out.write(b, 0, b.length);
            if (autoFlush && s.indexOf('\n') >= 0) out.flush();
        } catch (IOException e) {
            trouble = true;
        }
    }

    public void print(boolean b) {
        writeText(String.valueOf(b));
    }

    public void print(char c) {
        writeText(String.valueOf(c));
    }

    public void print(int i) {
        writeText(String.valueOf(i));
    }

    public void print(long l) {
        writeText(String.valueOf(l));
    }

    public void print(float f) {
        writeText(String.valueOf(f));
    }

    public void print(double d) {
        writeText(String.valueOf(d));
    }

    public void print(char[] s) {
        writeText(new String(s));
    }

    public void print(String s) {
        writeText(String.valueOf(s));
    }

    public void print(Object obj) {
        writeText(String.valueOf(obj));
    }

    public void println() {
        writeText("\n");
    }

    public void println(boolean x) {
        writeText(String.valueOf(x) + "\n");
    }

    public void println(char x) {
        writeText(String.valueOf(x) + "\n");
    }

    public void println(int x) {
        writeText(String.valueOf(x) + "\n");
    }

    public void println(long x) {
        writeText(String.valueOf(x) + "\n");
    }

    public void println(float x) {
        writeText(String.valueOf(x) + "\n");
    }

    public void println(double x) {
        writeText(String.valueOf(x) + "\n");
    }

    public void println(char[] x) {
        writeText(new String(x) + "\n");
    }

    public void println(String x) {
        writeText(String.valueOf(x) + "\n");
    }

    public void println(Object x) {
        writeText(String.valueOf(x) + "\n");
    }

    public PrintStream printf(String format, Object... args) {
        return format(format, args);
    }

    public PrintStream printf(Locale l, String format, Object... args) {
        return format(format, args);
    }

    public PrintStream format(String format, Object... args) {
        writeText(new Formatter().format(format, args).toString());
        return this;
    }

    public PrintStream format(Locale l, String format, Object... args) {
        return format(format, args);
    }

    public PrintStream append(CharSequence csq) {
        print(String.valueOf(csq));
        return this;
    }

    public PrintStream append(CharSequence csq, int start, int end) {
        if (csq == null) csq = "null";
        return append(csq.subSequence(start, end));
    }

    public PrintStream append(char c) {
        print(c);
        return this;
    }
}
