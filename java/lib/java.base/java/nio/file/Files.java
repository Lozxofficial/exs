package java.nio.file;

import java.io.BufferedReader;
import java.io.BufferedWriter;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.io.OutputStreamWriter;
import java.nio.charset.Charset;
import java.nio.charset.StandardCharsets;
import java.nio.file.attribute.FileAttribute;
import java.util.ArrayList;
import java.util.List;
import java.util.stream.Stream;
import jdk.internal.exs.OS;

public final class Files {
    private Files() {}

    private static String p(Path path) {
        return path.toString();
    }

    private static boolean has(OpenOption[] options, OpenOption o) {
        for (OpenOption x : options)
            if (x == o) return true;
        return false;
    }

    public static InputStream newInputStream(Path path, OpenOption... options) throws IOException {
        if (OS.kind(p(path)) < 0) throw new NoSuchFileException(p(path));
        return new FileInputStream(p(path));
    }

    public static OutputStream newOutputStream(Path path, OpenOption... options) throws IOException {
        boolean append = has(options, StandardOpenOption.APPEND);
        if (has(options, StandardOpenOption.CREATE_NEW) && exists(path)) throw new FileAlreadyExistsException(p(path));
        if (options.length > 0 && !has(options, StandardOpenOption.CREATE) && !has(options, StandardOpenOption.CREATE_NEW)
                && !exists(path))
            throw new NoSuchFileException(p(path));
        return new FileOutputStream(p(path), append);
    }

    public static byte[] readAllBytes(Path path) throws IOException {
        try (InputStream in = newInputStream(path)) {
            return in.readAllBytes();
        }
    }

    public static String readString(Path path) throws IOException {
        return readString(path, StandardCharsets.UTF_8);
    }

    public static String readString(Path path, Charset cs) throws IOException {
        return new String(readAllBytes(path), cs);
    }

    public static List<String> readAllLines(Path path) throws IOException {
        return readAllLines(path, StandardCharsets.UTF_8);
    }

    public static List<String> readAllLines(Path path, Charset cs) throws IOException {
        try (BufferedReader r = newBufferedReader(path, cs)) {
            List<String> lines = new ArrayList<>();
            String line;
            while ((line = r.readLine()) != null) lines.add(line);
            return lines;
        }
    }

    public static Stream<String> lines(Path path) throws IOException {
        return readAllLines(path).stream();
    }

    public static Stream<String> lines(Path path, Charset cs) throws IOException {
        return readAllLines(path, cs).stream();
    }

    public static BufferedReader newBufferedReader(Path path) throws IOException {
        return newBufferedReader(path, StandardCharsets.UTF_8);
    }

    public static BufferedReader newBufferedReader(Path path, Charset cs) throws IOException {
        return new BufferedReader(new InputStreamReader(newInputStream(path), cs));
    }

    public static BufferedWriter newBufferedWriter(Path path, OpenOption... options) throws IOException {
        return newBufferedWriter(path, StandardCharsets.UTF_8, options);
    }

    public static BufferedWriter newBufferedWriter(Path path, Charset cs, OpenOption... options) throws IOException {
        return new BufferedWriter(new OutputStreamWriter(newOutputStream(path, options), cs));
    }

    public static Path write(Path path, byte[] bytes, OpenOption... options) throws IOException {
        try (OutputStream out = newOutputStream(path, options)) {
            out.write(bytes);
        }
        return path;
    }

    public static Path write(Path path, Iterable<? extends CharSequence> lines, OpenOption... options)
            throws IOException {
        return write(path, lines, StandardCharsets.UTF_8, options);
    }

    public static Path write(Path path, Iterable<? extends CharSequence> lines, Charset cs, OpenOption... options)
            throws IOException {
        StringBuilder sb = new StringBuilder();
        for (CharSequence l : lines) sb.append(l).append('\n');
        return write(path, sb.toString().getBytes(cs), options);
    }

    public static Path writeString(Path path, CharSequence csq, OpenOption... options) throws IOException {
        return write(path, csq.toString().getBytes(StandardCharsets.UTF_8), options);
    }

    public static Path writeString(Path path, CharSequence csq, Charset cs, OpenOption... options) throws IOException {
        return write(path, csq.toString().getBytes(cs), options);
    }

    public static boolean exists(Path path, LinkOption... options) {
        return OS.kind(p(path)) >= 0;
    }

    public static boolean notExists(Path path, LinkOption... options) {
        return !exists(path);
    }

    public static boolean isDirectory(Path path, LinkOption... options) {
        return OS.kind(p(path)) == 1;
    }

    public static boolean isRegularFile(Path path, LinkOption... options) {
        return OS.kind(p(path)) == 0;
    }

    public static boolean isReadable(Path path) {
        return exists(path);
    }

    public static boolean isWritable(Path path) {
        return exists(path);
    }

    public static boolean isExecutable(Path path) {
        return exists(path);
    }

    public static boolean isHidden(Path path) {
        Path n = path.getFileName();
        return n != null && n.toString().startsWith(".");
    }

    public static boolean isSameFile(Path a, Path b) {
        return a.toAbsolutePath().normalize().equals(b.toAbsolutePath().normalize());
    }

    public static long size(Path path) throws IOException {
        if (!exists(path)) throw new NoSuchFileException(p(path));
        return OS.length(p(path));
    }

    public static Path createFile(Path path, FileAttribute<?>... attrs) throws IOException {
        if (exists(path)) throw new FileAlreadyExistsException(p(path));
        new FileOutputStream(p(path)).close();
        return path;
    }

    public static Path createDirectory(Path path, FileAttribute<?>... attrs) throws IOException {
        if (exists(path)) throw new FileAlreadyExistsException(p(path));
        if (!OS.mkdir(p(path))) throw new FileSystemException(p(path), null, OS.errorMessage());
        return path;
    }

    public static Path createDirectories(Path path, FileAttribute<?>... attrs) throws IOException {
        if (isDirectory(path)) return path;
        Path parent = path.getParent();
        if (parent != null) createDirectories(parent);
        return createDirectory(path);
    }

    private static Path tmpdir() {
        return Path.of(System.getProperty("java.io.tmpdir", "/tmp"));
    }

    private static Path tempName(Path dir, String prefix, String suffix, int i) {
        return dir.resolve((prefix == null ? "" : prefix) + Long.toUnsignedString(System.nanoTime() * 31 + i)
                + (suffix == null ? "" : suffix));
    }

    public static Path createTempFile(Path dir, String prefix, String suffix, FileAttribute<?>... attrs)
            throws IOException {
        if (suffix == null) suffix = ".tmp";
        for (int i = 0;; i++) {
            Path p = tempName(dir, prefix, suffix, i);
            if (!exists(p)) return createFile(p);
        }
    }

    public static Path createTempFile(String prefix, String suffix, FileAttribute<?>... attrs) throws IOException {
        createDirectories(tmpdir());
        return createTempFile(tmpdir(), prefix, suffix);
    }

    public static Path createTempDirectory(Path dir, String prefix, FileAttribute<?>... attrs) throws IOException {
        for (int i = 0;; i++) {
            Path p = tempName(dir, prefix, null, i);
            if (!exists(p)) return createDirectory(p);
        }
    }

    public static Path createTempDirectory(String prefix, FileAttribute<?>... attrs) throws IOException {
        createDirectories(tmpdir());
        return createTempDirectory(tmpdir(), prefix);
    }

    public static void delete(Path path) throws IOException {
        if (!exists(path)) throw new NoSuchFileException(p(path));
        if (isDirectory(path) && OS.list(p(path)).length > 0) throw new DirectoryNotEmptyException(p(path));
        if (!OS.delete(p(path))) throw new FileSystemException(p(path), null, OS.errorMessage());
    }

    public static boolean deleteIfExists(Path path) throws IOException {
        if (!exists(path)) return false;
        delete(path);
        return true;
    }

    public static Path copy(Path source, Path target, CopyOption... options) throws IOException {
        boolean replace = false;
        for (CopyOption o : options)
            if (o == StandardCopyOption.REPLACE_EXISTING) replace = true;
        if (exists(target) && !replace) throw new FileAlreadyExistsException(p(target));
        write(target, readAllBytes(source));
        return target;
    }

    public static long copy(InputStream in, Path target, CopyOption... options) throws IOException {
        try (OutputStream out = newOutputStream(target)) {
            return in.transferTo(out);
        }
    }

    public static Path move(Path source, Path target, CopyOption... options) throws IOException {
        boolean replace = false;
        for (CopyOption o : options)
            if (o == StandardCopyOption.REPLACE_EXISTING) replace = true;
        if (exists(target)) {
            if (!replace) throw new FileAlreadyExistsException(p(target));
            delete(target);
        }
        if (!OS.rename(p(source), p(target))) throw new FileSystemException(p(source), p(target), OS.errorMessage());
        return target;
    }

    public static Stream<Path> list(Path dir) throws IOException {
        String[] names = OS.list(p(dir));
        if (names == null) throw new NotDirectoryException(p(dir));
        List<Path> out = new ArrayList<>();
        for (String n : names) out.add(dir.resolve(n));
        return out.stream();
    }

    public static Stream<Path> walk(Path start, FileVisitOption... options) throws IOException {
        List<Path> out = new ArrayList<>();
        walk(start, out);
        return out.stream();
    }

    private static void walk(Path p, List<Path> out) throws IOException {
        out.add(p);
        if (isDirectory(p))
            for (String n : OS.list(p(p))) walk(p.resolve(n), out);
    }

    public static long mismatch(Path a, Path b) throws IOException {
        byte[] x = readAllBytes(a), y = readAllBytes(b);
        int n = Math.min(x.length, y.length);
        for (int i = 0; i < n; i++)
            if (x[i] != y[i]) return i;
        return x.length == y.length ? -1 : n;
    }
}
