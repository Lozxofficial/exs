package java.util.function;

@FunctionalInterface
public interface DoublePredicate {
    boolean test(double value);

    default DoublePredicate negate() {
        return (value) -> !test(value);
    }
}
