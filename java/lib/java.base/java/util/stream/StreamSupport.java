package java.util.stream;

import java.util.Collection;
import java.util.Iterator;
import java.util.NoSuchElementException;
import java.util.PrimitiveIterator;

// Where streams start: collections, arrays and iterators.
public final class StreamSupport {
    private StreamSupport() {}

    public static <T> Stream<T> stream(Collection<T> c) {
        return new RefPipe<>(c.iterator(), new Closer());
    }

    public static <T> Stream<T> fromIterator(Iterator<T> it) {
        return new RefPipe<>(it, new Closer());
    }

    public static <T> Stream<T> ofArray(T[] a, int from, int to) {
        return new RefPipe<>(new Iterator<T>() {
            int i = from;

            public boolean hasNext() {
                return i < to;
            }

            public T next() {
                if (i >= to) throw new NoSuchElementException();
                return a[i++];
            }
        }, new Closer());
    }

    public static IntStream ofInts(int[] a, int from, int to) {
        return new IntPipe(new PrimitiveIterator.OfInt() {
            int i = from;

            public boolean hasNext() {
                return i < to;
            }

            public int nextInt() {
                if (i >= to) throw new NoSuchElementException();
                return a[i++];
            }
        }, new Closer());
    }

    public static LongStream ofLongs(long[] a, int from, int to) {
        return new LongPipe(new PrimitiveIterator.OfLong() {
            int i = from;

            public boolean hasNext() {
                return i < to;
            }

            public long nextLong() {
                if (i >= to) throw new NoSuchElementException();
                return a[i++];
            }
        }, new Closer());
    }

    public static DoubleStream ofDoubles(double[] a, int from, int to) {
        return new DoublePipe(new PrimitiveIterator.OfDouble() {
            int i = from;

            public boolean hasNext() {
                return i < to;
            }

            public double nextDouble() {
                if (i >= to) throw new NoSuchElementException();
                return a[i++];
            }
        }, new Closer());
    }

    public static IntStream intStream(PrimitiveIterator.OfInt it) {
        return new IntPipe(it, new Closer());
    }
}
