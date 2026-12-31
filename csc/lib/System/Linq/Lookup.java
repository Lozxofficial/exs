package System.Linq;

import java.util.Iterator;
import java.util.LinkedHashMap;

final class Lookup<K, T> implements ILookup<K, T> {
    final LinkedHashMap<Object, Grouping<K, T>> m = new LinkedHashMap<>();
    static final Object NULL = new Object();

    Grouping<K, T> group(K k) {
        Object key = k == null ? NULL : k;
        Grouping<K, T> g = m.get(key);
        if (g == null) m.put(key, g = new Grouping<>(k));
        return g;
    }

    public Iterable<T> get_Item(K k) {
        Grouping<K, T> g = m.get(k == null ? NULL : k);
        return g == null ? new java.util.ArrayList<T>() : g;
    }

    public int get_Count() { return m.size(); }
    public boolean Contains(K k) { return m.containsKey(k == null ? NULL : k); }

    public Iterator<IGrouping<K, T>> iterator() {
        final Iterator<Grouping<K, T>> it = m.values().iterator();
        return new Iterator<IGrouping<K, T>>() {
            public boolean hasNext() { return it.hasNext(); }
            public IGrouping<K, T> next() { return it.next(); }
        };
    }
}
