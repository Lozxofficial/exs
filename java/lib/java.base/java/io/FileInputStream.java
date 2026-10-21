package java.io;

import jdk.internal.exs.OS;

public class FileInputStream extends InputStream {
    private final FileDescriptor fd;
    private boolean closed;

    public FileInputStream(String name) throws FileNotFoundException {
        this(new File(name));
    }

    public FileInputStream(File file) throws FileNotFoundException {
        int f = OS.open(file.getPath(), 0);
        if (f < 0) throw new FileNotFoundException(file.getPath() + " (" + OS.errorMessage() + ")");
        fd = new FileDescriptor(f);
    }

    public FileInputStream(FileDescriptor fdObj) {
        fd = fdObj;
    }

    public int read() throws IOException {
        byte[] b = new byte[1];
        return read(b, 0, 1) <= 0 ? -1 : b[0] & 0xFF;
    }

    public int read(byte[] b, int off, int len) throws IOException {
        if (closed) throw new IOException("Stream Closed");
        if (len == 0) return 0;
        if (fd.fd == 0) System.out.flush(); // a prompt shows before the program waits for input
        int n = OS.read(fd.fd, b, off, len);
        if (n == -2) throw new IOException(OS.errorMessage());
        return n;
    }

    public final FileDescriptor getFD() {
        return fd;
    }

    public void close() throws IOException {
        if (!closed && fd.fd > 2) OS.close(fd.fd);
        closed = true;
    }
}
