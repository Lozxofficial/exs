package jdk.internal.exs;

// The operating system calls the class library needs (native.c).
public final class OS {
    private OS() {}

    public static native int write(int fd, byte[] b, int off, int len);

    // bytes read, -1 at the end, -2 on an error
    public static native int read(int fd, byte[] b, int off, int len);

    // mode 0 read, 1 write (create or truncate), 2 append; -1 on an error
    public static native int open(String path, int mode);

    public static native int close(int fd);

    public static native String errorMessage();

    public static native boolean isatty(int fd);

    // -1 missing, 0 file, 1 directory
    public static native int kind(String path);

    public static native long length(String path);

    public static native long lastModified(String path);

    public static native boolean delete(String path);

    public static native boolean mkdir(String path);

    public static native boolean rename(String from, String to);

    public static native String[] list(String path);

    public static native String cwd();

    // "digits:exponent", the value being 0.digits * 10^exponent
    public static native String shortestDigits(double d, boolean isFloat);
}
