package System.Collections.Generic;

import System.Comparison;
import System.Rt;

final class Comparers {
    private Comparers() {}

    static <T> java.util.Comparator<T> of(final Comparison<T> c) {
        return (a, b) -> c.Invoke(a, b);
    }

    static <T> java.util.Comparator<T> natural() {
        return (a, b) -> Rt.CompareTo(a, b);
    }

    static <T> java.util.Comparator<T> of(final java.util.Comparator<T> c) {
        return c == null ? natural() : c;
    }
}
