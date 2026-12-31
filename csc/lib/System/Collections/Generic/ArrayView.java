package System.Collections.Generic;

import java.util.Iterator;
import System.Rt;

// an array or string seen as IEnumerable<T> (and IReadOnlyList<T>)
public final class ArrayView implements IReadOnlyList<Object> {
    private final Object a;
    private final int n;

    public ArrayView(Object a, int n) {
        this.a = a;
        this.n = n;
    }

    public int get_Count() { return n; }

    public Object get_Item(int i) {
        if (i < 0 || i >= n) throw new IndexOutOfBoundsException();
        return Rt.ArrayGet(a, i);
    }

    public Iterator<Object> iterator() {
        return new Iterator<Object>() {
            int i;
            public boolean hasNext() { return i < n; }
            public Object next() { return Rt.ArrayGet(a, i++); }
        };
    }
}
