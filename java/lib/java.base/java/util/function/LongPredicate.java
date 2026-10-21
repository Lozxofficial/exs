package java.util.function;

@FunctionalInterface
public interface LongPredicate {
    boolean test(long value);

    default LongPredicate negate() {
        return (value) -> !test(value);
    }
}
