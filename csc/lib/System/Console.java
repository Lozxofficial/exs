package System;

import System.IO.TextReader;
import System.IO.TextWriter;

public final class Console {
    private Console() {}

    public static final TextWriter Out = new TextWriter(new java.io.FileOutputStream(java.io.FileDescriptor.out), false);
    public static final TextWriter Error = new TextWriter(new java.io.FileOutputStream(java.io.FileDescriptor.err), true);
    public static final TextReader In = new TextReader(new java.io.FileInputStream(java.io.FileDescriptor.in));

    static {
        Runtime.getRuntime().addShutdownHook(new Thread(() -> { Out.Flush(); Error.Flush(); }));
    }

    public static TextWriter get_Out() { return Out; }
    public static TextWriter get_Error() { return Error; }
    public static TextReader get_In() { return In; }

    public static void Write(String s) { Out.Write(s); }
    public static void Write(Object o) { Out.Write(o); }
    public static void Write(int v) { Out.Write(v); }
    public static void Write(long v) { Out.Write(v); }
    public static void Write(double v) { Out.Write(v); }
    public static void Write(float v) { Out.Write(v); }
    public static void Write(boolean v) { Out.Write(v); }
    public static void Write(char v) { Out.Write(v); }
    public static void Write(char[] v) { Out.Write(v); }
    public static void Write(String format, Object... args) { Out.Write(format, args); }

    public static void WriteLine() { Out.WriteLine(); }
    public static void WriteLine(String s) { Out.WriteLine(s); }
    public static void WriteLine(Object o) { Out.WriteLine(o); }
    public static void WriteLine(int v) { Out.WriteLine(v); }
    public static void WriteLine(long v) { Out.WriteLine(v); }
    public static void WriteLine(double v) { Out.WriteLine(v); }
    public static void WriteLine(float v) { Out.WriteLine(v); }
    public static void WriteLine(boolean v) { Out.WriteLine(v); }
    public static void WriteLine(char v) { Out.WriteLine(v); }
    public static void WriteLine(char[] v) { Out.WriteLine(v); }
    public static void WriteLine(String format, Object... args) { Out.WriteLine(format, args); }

    public static String ReadLine() { return In.ReadLine(); }
    public static int Read() { return In.Read(); }

    public static void Clear() {
        Out.Write("\033[2J\033[H");
    }

    public static void set_Title(String s) {}
    public static void ResetColor() {}
    public static boolean get_IsOutputRedirected() { return false; }
}
