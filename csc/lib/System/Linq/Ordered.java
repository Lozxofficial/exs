package System.Linq;

import java.util.ArrayList;
import java.util.Comparator;
import java.util.Iterator;

final class Ordered<T> implements IOrderedEnumerable<T> {
    final Iterable<T> src;
    final Comparator<T> cmp;

    Ordered(Iterable<T> src, Comparator<T> cmp) {
        this.src = src;
        this.cmp = cmp;
    }

    public Comparator<T> comparer() { return cmp; }
    public Iterable<T> source() { return src; }

    public Iterator<T> iterator() {
        ArrayList<T> a = new ArrayList<>();
        for (T t : src) a.add(t);
        a.sort(cmp); // stable, as LINQ's OrderBy is
        return a.iterator();
    }
}
