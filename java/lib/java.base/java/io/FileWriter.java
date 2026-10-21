package java.io;

import java.nio.charset.Charset;

public class FileWriter extends OutputStreamWriter {
    public FileWriter(String fileName) throws IOException {
        super(new BufferedOutputStream(new FileOutputStream(fileName)));
    }

    public FileWriter(String fileName, boolean append) throws IOException {
        super(new BufferedOutputStream(new FileOutputStream(fileName, append)));
    }

    public FileWriter(File file) throws IOException {
        super(new BufferedOutputStream(new FileOutputStream(file)));
    }

    public FileWriter(File file, boolean append) throws IOException {
        super(new BufferedOutputStream(new FileOutputStream(file, append)));
    }

    public FileWriter(String fileName, Charset charset) throws IOException {
        super(new BufferedOutputStream(new FileOutputStream(fileName)), charset);
    }

    public FileWriter(File file, Charset charset, boolean append) throws IOException {
        super(new BufferedOutputStream(new FileOutputStream(file, append)), charset);
    }
}
