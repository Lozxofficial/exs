package System.Collections.Generic;

public interface ICollection<T> extends IReadOnlyCollection<T> {
    void Add(T item);
    boolean Remove(T item);
    boolean Contains(T item);
    void Clear();
}
