package System;

// an enum compiled by hand: ToEven = 0, AwayFromZero = 1, ToZero = 2,
// ToNegativeInfinity = 3, ToPositiveInfinity = 4
public final class MidpointRounding extends Enum {
    public static final int ToEven = 0;
    public static final int AwayFromZero = 1;
    public static final int ToZero = 2;
    public static final int ToNegativeInfinity = 3;
    public static final int ToPositiveInfinity = 4;
    static final String[] $names = {"ToEven", "AwayFromZero", "ToZero", "ToNegativeInfinity", "ToPositiveInfinity"};
    static final int[] $values = {0, 1, 2, 3, 4};

    public MidpointRounding(int v) {
        super(v);
    }

    public static String $name(int v) {
        return Rt.EnumName(v, $names, $values, false);
    }

    @Override
    public String toString() {
        return $name(Value());
    }
}
