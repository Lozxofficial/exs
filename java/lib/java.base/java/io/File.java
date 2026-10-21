package java.io;

import java.util.ArrayList;
import java.util.List;
import jdk.internal.exs.OS;

public class File implements Serializable, Comparable<File> {
    public static final char separatorChar = '/';
    public static final String separator = "/";
    public static final char pathSeparatorChar = ':';
    public static final String pathSeparator = ":";

    private final String path;

    public File(String pathname) {
        if (pathname == null) throw new NullPointerException();
        path = normalize(pathname);
    }

    public File(String parent, String child) {
        if (child == null) throw new NullPointerException();
        path = parent == null ? normalize(child) : join(normalize(parent), normalize(child));
    }

    public File(File parent, String child) {
        this(parent == null ? null : parent.path, child);
    }

    private static String normalize(String p) {
        StringBuilder sb = new StringBuilder();
        char prev = 0;
        for (int i = 0; i < p.length(); i++) {
            char c = p.charAt(i);
            if (c == '/' && prev == '/') continue;
            sb.append(c);
            prev = c;
        }
        if (sb.length() > 1 && sb.charAt(sb.length() - 1) == '/') sb.setLength(sb.length() - 1);
        return sb.toString();
    }

    private static String join(String parent, String child) {
        if (parent.isEmpty()) return "/" + child;
        if (child.startsWith("/")) child = child.substring(1);
        return parent.endsWith("/") ? parent + child : parent + "/" + child;
    }

    public String getName() {
        int i = path.lastIndexOf('/');
        return i < 0 ? path : path.substring(i + 1);
    }

    public String getParent() {
        int i = path.lastIndexOf('/');
        if (i < 0) return null;
        if (i == 0) return path.length() > 1 ? "/" : null;
        return path.substring(0, i);
    }

    public File getParentFile() {
        String p = getParent();
        return p == null ? null : new File(p);
    }

    public String getPath() {
        return path;
    }

    public boolean isAbsolute() {
        return path.startsWith("/");
    }

    public String getAbsolutePath() {
        if (isAbsolute()) return path;
        String cwd = OS.cwd();
        return path.isEmpty() ? cwd : join(cwd, path);
    }

    public File getAbsoluteFile() {
        return new File(getAbsolutePath());
    }

    public String getCanonicalPath() throws IOException {
        String[] parts = getAbsolutePath().split("/");
        List<String> out = new ArrayList<>();
        for (String s : parts) {
            if (s.isEmpty() || s.equals(".")) continue;
            if (s.equals("..")) {
                if (!out.isEmpty()) out.remove(out.size() - 1);
            } else {
                out.add(s);
            }
        }
        return "/" + String.join("/", out);
    }

    public File getCanonicalFile() throws IOException {
        return new File(getCanonicalPath());
    }

    public java.nio.file.Path toPath() {
        return java.nio.file.Path.of(path);
    }

    public boolean exists() {
        return OS.kind(path) >= 0;
    }

    public boolean isDirectory() {
        return OS.kind(path) == 1;
    }

    public boolean isFile() {
        return OS.kind(path) == 0;
    }

    public boolean isHidden() {
        return getName().startsWith(".");
    }

    public boolean canRead() {
        return exists();
    }

    public boolean canWrite() {
        return exists();
    }

    public boolean canExecute() {
        return exists();
    }

    public long lastModified() {
        return OS.lastModified(path);
    }

    public long length() {
        return OS.length(path);
    }

    public boolean createNewFile() throws IOException {
        if (exists()) return false;
        int fd = OS.open(path, 1);
        if (fd < 0) throw new IOException(OS.errorMessage());
        OS.close(fd);
        return true;
    }

    public boolean delete() {
        return OS.delete(path);
    }

    public void deleteOnExit() {}

    public String[] list() {
        return OS.list(path);
    }

    public String[] list(FilenameFilter filter) {
        String[] names = list();
        if (names == null || filter == null) return names;
        List<String> out = new ArrayList<>();
        for (String n : names)
            if (filter.accept(this, n)) out.add(n);
        return out.toArray(new String[0]);
    }

    public File[] listFiles() {
        String[] names = list();
        if (names == null) return null;
        File[] files = new File[names.length];
        for (int i = 0; i < names.length; i++) files[i] = new File(this, names[i]);
        return files;
    }

    public File[] listFiles(FileFilter filter) {
        File[] files = listFiles();
        if (files == null || filter == null) return files;
        List<File> out = new ArrayList<>();
        for (File f : files)
            if (filter.accept(f)) out.add(f);
        return out.toArray(new File[0]);
    }

    public File[] listFiles(FilenameFilter filter) {
        File[] files = listFiles();
        if (files == null || filter == null) return files;
        List<File> out = new ArrayList<>();
        for (File f : files)
            if (filter.accept(this, f.getName())) out.add(f);
        return out.toArray(new File[0]);
    }

    public boolean mkdir() {
        return OS.mkdir(path);
    }

    public boolean mkdirs() {
        if (exists()) return false;
        if (mkdir()) return true;
        File parent = getParentFile();
        return parent != null && (parent.mkdirs() || parent.exists()) && mkdir();
    }

    public boolean renameTo(File dest) {
        return OS.rename(path, dest.path);
    }

    public int compareTo(File pathname) {
        return path.compareTo(pathname.path);
    }

    public boolean equals(Object obj) {
        return obj instanceof File f && f.path.equals(path);
    }

    public int hashCode() {
        return path.hashCode() ^ 1234321;
    }

    public String toString() {
        return path;
    }
}
