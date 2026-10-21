package java.util;

public class DuplicateFormatFlagsException extends IllegalFormatException {
    private final String flags;
    public DuplicateFormatFlagsException(String f) {
        this.flags = f;
    }

    public String getMessage() {
        return String.format("Flags = '%s'", flags);
    }
}
