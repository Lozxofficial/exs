package System;

public final class StringComparison extends Enum {
    public static final int CurrentCulture = 0;
    public static final int CurrentCultureIgnoreCase = 1;
    public static final int InvariantCulture = 2;
    public static final int InvariantCultureIgnoreCase = 3;
    public static final int Ordinal = 4;
    public static final int OrdinalIgnoreCase = 5;
    static final String[] $names = {"CurrentCulture", "CurrentCultureIgnoreCase", "InvariantCulture",
                                    "InvariantCultureIgnoreCase", "Ordinal", "OrdinalIgnoreCase"};
    static final int[] $values = {0, 1, 2, 3, 4, 5};

    public StringComparison(int v) {
        super(v);
    }

    public static String $name(int v) {
        return Rt.EnumName(v, $names, $values, false);
    }

    @Override
    public String toString() {
        return $name(Value());
    }

    static boolean ignoreCase(StringComparison c) {
        int v = c.Value();
        return v == 1 || v == 3 || v == 5;
    }
}
