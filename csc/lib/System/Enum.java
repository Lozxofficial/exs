package System;

// The base of every C# enum. Enum values are ints; a boxed value (an enum
// stored as object, or in a List<E>) is an instance of the enum's class.
public abstract class Enum implements Comparable<Enum> {
    private final int value;

    protected Enum(int value) {
        this.value = value;
    }

    public final int Value() {
        return value;
    }

    @Override
    public boolean equals(Object o) {
        return o != null && o.getClass() == getClass() && ((Enum) o).value == value;
    }

    @Override
    public int hashCode() {
        return value;
    }

    public int compareTo(Enum o) {
        return Integer.compare(value, o.value);
    }

    public boolean HasFlag(Enum flag) {
        return (value & flag.value) == flag.value;
    }

    public String ToString(String format) {
        if (format != null && (format.equals("D") || format.equals("d"))) return Integer.toString(value);
        if (format != null && (format.equals("X") || format.equals("x"))) return String.format("%08X", value);
        return toString();
    }
}
