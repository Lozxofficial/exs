package System.Collections.Generic;

public interface IList<T> extends ICollection<T>, IReadOnlyList<T> {
    void set_Item(int index, T value);
    int IndexOf(T item);
    void Insert(int index, T item);
    void RemoveAt(int index);
}
