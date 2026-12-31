package System.Linq;

import java.util.ArrayList;
import java.util.Iterator;
import System.Collections.Generic.IReadOnlyCollection;

final class Grouping<K, T> implements IGrouping<K, T>, IReadOnlyCollection<T> {
    final K key;
    final ArrayList<T> items = new ArrayList<>();

    Grouping(K key) {
        this.key = key;
    }

    public K get_Key() { return key; }
    public int get_Count() { return items.size(); }
    public Iterator<T> iterator() { return items.iterator(); }
}
