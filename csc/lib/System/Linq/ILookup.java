package System.Linq;

public interface ILookup<K, T> extends Iterable<IGrouping<K, T>> {
    Iterable<T> get_Item(K key);
    int get_Count();
    boolean Contains(K key);
}
