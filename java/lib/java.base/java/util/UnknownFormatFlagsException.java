package java.util;

public class UnknownFormatFlagsException extends IllegalFormatException {
    private final String flags;
    public UnknownFormatFlagsException(String f) {
        this.flags = f;
    }

    public String getMessage() {
        return "Flags = " + flags;
    }
}
