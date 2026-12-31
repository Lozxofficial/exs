package System.Collections.Generic;

public interface IReadOnlyList<T> extends IReadOnlyCollection<T> {
    T get_Item(int index);
}
