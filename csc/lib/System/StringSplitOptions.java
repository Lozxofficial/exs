package System;

public final class StringSplitOptions extends Enum {
    public static final int None = 0;
    public static final int RemoveEmptyEntries = 1;
    public static final int TrimEntries = 2;
    static final String[] $names = {"None", "RemoveEmptyEntries", "TrimEntries"};
    static final int[] $values = {0, 1, 2};

    public StringSplitOptions(int v) {
        super(v);
    }

    public static String $name(int v) {
        return Rt.EnumName(v, $names, $values, true);
    }

    @Override
    public String toString() {
        return $name(Value());
    }
}
