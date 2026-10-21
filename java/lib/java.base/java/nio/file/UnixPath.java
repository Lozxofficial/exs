package java.nio.file;

import java.io.File;
import java.util.ArrayList;
import java.util.Iterator;
import java.util.List;

// Paths on exs's one file system.
final class UnixPath implements Path {
    private final String path;

    UnixPath(String p) {
        path = p;
    }

    static Path of(String first, String... more) {
        StringBuilder sb = new StringBuilder(first);
        for (String m : more) {
            if (m.isEmpty()) continue;
            if (sb.length() > 0 && sb.charAt(sb.length() - 1) != '/') sb.append('/');
            sb.append(m);
        }
        String p = sb.toString().replaceAll("/+", "/");
        if (p.length() > 1 && p.endsWith("/")) p = p.substring(0, p.length() - 1);
        return new UnixPath(p);
    }

    public boolean isAbsolute() {
        return path.startsWith("/");
    }

    public Path getRoot() {
        return isAbsolute() ? new UnixPath("/") : null;
    }

    public Path getFileName() {
        if (path.isEmpty()) return this;
        if (path.equals("/")) return null;
        int i = path.lastIndexOf('/');
        return new UnixPath(path.substring(i + 1));
    }

    public Path getParent() {
        int i = path.lastIndexOf('/');
        if (i < 0) return null;
        if (i == 0) return path.length() > 1 ? new UnixPath("/") : null;
        return new UnixPath(path.substring(0, i));
    }

    private String[] names() {
        List<String> l = new ArrayList<>();
        for (String s : path.split("/"))
            if (!s.isEmpty()) l.add(s);
        return l.toArray(new String[0]);
    }

    public int getNameCount() {
        return path.isEmpty() ? 1 : names().length;
    }

    public Path getName(int index) {
        return new UnixPath(names()[index]);
    }

    public Path subpath(int beginIndex, int endIndex) {
        String[] n = names();
        StringBuilder sb = new StringBuilder();
        for (int i = beginIndex; i < endIndex; i++) {
            if (i > beginIndex) sb.append('/');
            sb.append(n[i]);
        }
        return new UnixPath(sb.toString());
    }

    public boolean startsWith(Path other) {
        if (other.isAbsolute() != isAbsolute()) return false;
        String[] a = names(), b = ((UnixPath) other).names();
        if (b.length > a.length) return false;
        for (int i = 0; i < b.length; i++)
            if (!a[i].equals(b[i])) return false;
        return true;
    }

    public boolean startsWith(String other) {
        return startsWith(UnixPath.of(other));
    }

    public boolean endsWith(Path other) {
        if (other.isAbsolute()) return equals(other);
        String[] a = names(), b = ((UnixPath) other).names();
        if (b.length > a.length) return false;
        for (int i = 0; i < b.length; i++)
            if (!a[a.length - b.length + i].equals(b[i])) return false;
        return true;
    }

    public boolean endsWith(String other) {
        return endsWith(UnixPath.of(other));
    }

    public Path normalize() {
        List<String> out = new ArrayList<>();
        for (String s : names()) {
            if (s.equals(".")) continue;
            if (s.equals("..") && !out.isEmpty() && !out.get(out.size() - 1).equals("..")) out.remove(out.size() - 1);
            else if (!(s.equals("..") && isAbsolute())) out.add(s);
        }
        return new UnixPath((isAbsolute() ? "/" : "") + String.join("/", out));
    }

    public Path resolve(Path other) {
        if (other.isAbsolute()) return other;
        if (other.toString().isEmpty()) return this;
        if (path.isEmpty()) return other;
        return UnixPath.of(path, other.toString());
    }

    public Path resolve(String other) {
        return resolve(UnixPath.of(other));
    }

    public Path resolveSibling(String other) {
        Path parent = getParent();
        return parent == null ? UnixPath.of(other) : parent.resolve(other);
    }

    public Path relativize(Path other) {
        String[] a = names(), b = ((UnixPath) other).names();
        int common = 0;
        while (common < a.length && common < b.length && a[common].equals(b[common])) common++;
        List<String> out = new ArrayList<>();
        for (int i = common; i < a.length; i++) out.add("..");
        for (int i = common; i < b.length; i++) out.add(b[i]);
        return new UnixPath(String.join("/", out));
    }

    public Path toAbsolutePath() {
        return isAbsolute() ? this : UnixPath.of(jdk.internal.exs.OS.cwd(), path);
    }

    public Path toRealPath(LinkOption... options) throws java.io.IOException {
        Path p = toAbsolutePath().normalize();
        if (!Files.exists(p)) throw new NoSuchFileException(p.toString());
        return p;
    }

    public File toFile() {
        return new File(path);
    }

    public Iterator<Path> iterator() {
        List<Path> l = new ArrayList<>();
        for (String s : names()) l.add(new UnixPath(s));
        return l.iterator();
    }

    public int compareTo(Path other) {
        return path.compareTo(other.toString());
    }

    public boolean equals(Object other) {
        return other instanceof UnixPath p && p.path.equals(path);
    }

    public int hashCode() {
        return path.hashCode();
    }

    public String toString() {
        return path;
    }
}
