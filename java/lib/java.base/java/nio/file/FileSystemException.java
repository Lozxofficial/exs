package java.nio.file;

public class FileSystemException extends java.io.IOException {
    private final String file, other, reason;

    public FileSystemException(String file) {
        this(file, null, null);
    }

    public FileSystemException(String file, String other, String reason) {
        super((String) null);
        this.file = file;
        this.other = other;
        this.reason = reason;
    }

    public String getFile() {
        return file;
    }

    public String getOtherFile() {
        return other;
    }

    public String getReason() {
        return reason;
    }

    public String getMessage() {
        if (file == null && other == null) return reason;
        StringBuilder sb = new StringBuilder();
        if (file != null) sb.append(file);
        if (other != null) sb.append(" -> ").append(other);
        if (reason != null) sb.append(": ").append(reason);
        return sb.toString();
    }
}
