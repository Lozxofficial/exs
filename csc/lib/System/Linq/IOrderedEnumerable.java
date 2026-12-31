package System.Linq;

public interface IOrderedEnumerable<T> extends Iterable<T> {
    java.util.Comparator<T> comparer();
    Iterable<T> source();
}
