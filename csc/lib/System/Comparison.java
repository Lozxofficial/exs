package System;

@FunctionalInterface
public interface Comparison<T> {
    int Invoke(T x, T y);
}
