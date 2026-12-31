package System.Collections.Generic;

import System.Comparison;
import System.Rt;

public final class Comparer<T> implements java.util.Comparator<T> {
    private final Comparison<T> c;

    private Comparer(Comparison<T> c) { this.c = c; }

    public static <T> Comparer<T> get_Default() { return new Comparer<T>(null); }

    public static <T> Comparer<T> Create(Comparison<T> c) { return new Comparer<T>(c); }

    public int compare(T a, T b) { return c == null ? Rt.CompareTo(a, b) : c.Invoke(a, b); }
}
