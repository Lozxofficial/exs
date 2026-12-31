package System.Linq;

public interface IGrouping<K, T> extends Iterable<T> {
    K get_Key();
}
