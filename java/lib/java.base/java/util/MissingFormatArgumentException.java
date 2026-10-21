package java.util;

public class MissingFormatArgumentException extends IllegalFormatException {
    private final String s;
    public MissingFormatArgumentException(String s) {
        this.s = s;
    }

    public String getMessage() {
        return "Format specifier '" + s + "'";
    }
}
