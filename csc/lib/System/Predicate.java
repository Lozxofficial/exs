package System;

@FunctionalInterface
public interface Predicate<T> {
    boolean Invoke(T obj);
}
