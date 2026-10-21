package java.io;

import jdk.internal.exs.OS;

public class FileOutputStream extends OutputStream {
    private final FileDescriptor fd;
    private boolean closed;

    public FileOutputStream(String name) throws FileNotFoundException {
        this(new File(name), false);
    }

    public FileOutputStream(String name, boolean append) throws FileNotFoundException {
        this(new File(name), append);
    }

    public FileOutputStream(File file) throws FileNotFoundException {
        this(file, false);
    }

    public FileOutputStream(File file, boolean append) throws FileNotFoundException {
        int f = OS.open(file.getPath(), append ? 2 : 1);
        if (f < 0) throw new FileNotFoundException(file.getPath() + " (" + OS.errorMessage() + ")");
        fd = new FileDescriptor(f);
    }

    public FileOutputStream(FileDescriptor fdObj) {
        fd = fdObj;
    }

    public void write(int b) throws IOException {
        write(new byte[] {(byte) b}, 0, 1);
    }

    public void write(byte[] b, int off, int len) throws IOException {
        if (closed) throw new IOException("Stream Closed");
        if (OS.write(fd.fd, b, off, len) < 0) throw new IOException(OS.errorMessage());
    }

    public final FileDescriptor getFD() {
        return fd;
    }

    public void close() throws IOException {
        if (!closed && fd.fd > 2) OS.close(fd.fd);
        closed = true;
    }
}
