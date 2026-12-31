package System;

final class Fmt {
    private Fmt() {}

    static String composite(String f, Object[] args) {
        return Format.Composite(f, args);
    }
}
