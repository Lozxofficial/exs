package System.IO;

import System.IDisposable;

import java.io.IOException;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import System.Format;
import System.Rt;

// Console.Out and Console.Error: buffered UTF-8 text, flushed at newlines
// when interactive and always at exit.
public class TextWriter implements IDisposable {
    private final OutputStream out;
    private final byte[] buf = new byte[8192];
    private int len;
    private final boolean autoFlush;
    public static String NewLine = "\n";

    public TextWriter(OutputStream out, boolean autoFlush) {
        this.out = out;
        this.autoFlush = autoFlush;
    }

    protected TextWriter() {
        this.out = null;
        this.autoFlush = false;
    }

    protected void WriteString(String s) {
        byte[] b = s.getBytes(StandardCharsets.UTF_8);
        if (len + b.length > buf.length) Flush();
        if (b.length > buf.length) {
            try {
                out.write(b);
            } catch (IOException e) {
            }
            return;
        }
        java.lang.System.arraycopy(b, 0, buf, len, b.length);
        len += b.length;
        if (autoFlush && s.indexOf('\n') >= 0) Flush();
    }

    public void Flush() {
        if (out == null) return;
        try {
            out.write(buf, 0, len);
            out.flush();
        } catch (IOException e) {
        }
        len = 0;
    }

    public void Dispose() {
        Flush();
    }

    public void Close() {
        Flush();
    }

    public void Write(String s) { WriteString(Rt.Str(s)); }
    public void Write(Object o) { WriteString(Rt.Str(o)); }
    public void Write(int v) { WriteString(Integer.toString(v)); }
    public void Write(long v) { WriteString(Long.toString(v)); }
    public void Write(double v) { WriteString(Rt.Str(v)); }
    public void Write(float v) { WriteString(Rt.Str(v)); }
    public void Write(boolean v) { WriteString(Rt.Str(v)); }
    public void Write(char v) { WriteString(String.valueOf(v)); }
    public void Write(char[] v) { WriteString(v == null ? "" : new String(v)); }
    public void Write(String format, Object... args) { WriteString(Format.Composite(format, args)); }

    public void WriteLine() { WriteString("\n"); }
    public void WriteLine(String s) { WriteString(Rt.Str(s) + "\n"); }
    public void WriteLine(Object o) { WriteString(Rt.Str(o) + "\n"); }
    public void WriteLine(int v) { WriteString(Integer.toString(v) + "\n"); }
    public void WriteLine(long v) { WriteString(Long.toString(v) + "\n"); }
    public void WriteLine(double v) { WriteString(Rt.Str(v) + "\n"); }
    public void WriteLine(float v) { WriteString(Rt.Str(v) + "\n"); }
    public void WriteLine(boolean v) { WriteString(Rt.Str(v) + "\n"); }
    public void WriteLine(char v) { WriteString(v + "\n"); }
    public void WriteLine(char[] v) { WriteString((v == null ? "" : new String(v)) + "\n"); }
    public void WriteLine(String format, Object... args) { WriteString(Format.Composite(format, args) + "\n"); }
}
