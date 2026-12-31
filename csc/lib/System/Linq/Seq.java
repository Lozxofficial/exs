package System.Linq;

import java.util.Iterator;
import java.util.NoSuchElementException;

// a lazy sequence: each enumeration asks the supplier for a new iterator
final class Seq<T> implements Iterable<T> {
    interface Source<T> {
        Iterator<T> get();
    }

    private final Source<T> src;

    Seq(Source<T> src) {
        this.src = src;
    }

    public Iterator<T> iterator() {
        return src.get();
    }

    // an iterator written as a "compute next" function
    abstract static class Gen<T> implements Iterator<T> {
        private T next;
        private int state; // 0 unknown, 1 ready, 2 done

        // set the next value with yield(v) and return true, or return false at the end
        abstract boolean step();

        final boolean yield(T v) {
            next = v;
            return true;
        }

        public final boolean hasNext() {
            if (state == 0) state = step() ? 1 : 2;
            return state == 1;
        }

        public final T next() {
            if (!hasNext()) throw new NoSuchElementException();
            state = 0;
            T v = next;
            next = null;
            return v;
        }
    }
}
