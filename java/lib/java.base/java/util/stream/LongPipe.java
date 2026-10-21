package java.util.stream;

import java.util.Iterator;
import java.util.NoSuchElementException;
import java.util.Objects;
import java.util.OptionalLong;
import java.util.OptionalDouble;
import java.util.PrimitiveIterator;
import java.util.LongSummaryStatistics;
import java.util.function.BiConsumer;
import java.util.function.LongBinaryOperator;
import java.util.function.LongConsumer;
import java.util.function.LongFunction;
import java.util.function.LongPredicate;
import java.util.function.LongSupplier;
import java.util.function.LongUnaryOperator;
import java.util.function.ObjLongConsumer;
import java.util.function.Supplier;
import java.util.function.LongToIntFunction;
import java.util.function.LongToDoubleFunction;
import java.util.function.LongFunction;

// A stream of longs, pulled through iterators like RefPipe's.
final class LongPipe implements LongStream {
    private final PrimitiveIterator.OfLong source;
    private boolean used;
    final Closer closer;

    LongPipe(PrimitiveIterator.OfLong source, Closer closer) {
        this.source = source;
        this.closer = closer;
    }

    PrimitiveIterator.OfLong take() {
        if (used) throw RefPipe.linked();
        used = true;
        return source;
    }

    private LongStream chain(PrimitiveIterator.OfLong it) {
        return new LongPipe(it, closer);
    }

    // a primitive iterator that computes its next element when asked
    abstract static class AheadLong implements PrimitiveIterator.OfLong {
        long item;
        private int state;

        abstract boolean compute();

        public boolean hasNext() {
            if (state == 0) state = compute() ? 1 : 2;
            return state == 1;
        }

        public long nextLong() {
            if (!hasNext()) throw new NoSuchElementException();
            state = 0;
            return item;
        }
    }

    public LongStream filter(LongPredicate predicate) {
        Objects.requireNonNull(predicate);
        PrimitiveIterator.OfLong up = take();
        return chain(new AheadLong() {
            boolean compute() {
                while (up.hasNext()) {
                    long v = up.nextLong();
                    if (predicate.test(v)) {
                        item = v;
                        return true;
                    }
                }
                return false;
            }
        });
    }

    public LongStream map(LongUnaryOperator mapper) {
        Objects.requireNonNull(mapper);
        PrimitiveIterator.OfLong up = take();
        return chain(new PrimitiveIterator.OfLong() {
            public boolean hasNext() {
                return up.hasNext();
            }

            public long nextLong() {
                return mapper.applyAsLong(up.nextLong());
            }
        });
    }

    public <U> Stream<U> mapToObj(LongFunction<? extends U> mapper) {
        Objects.requireNonNull(mapper);
        PrimitiveIterator.OfLong up = take();
        return new RefPipe<U>(new Iterator<U>() {
            public boolean hasNext() {
                return up.hasNext();
            }

            public U next() {
                return mapper.apply(up.nextLong());
            }
        }, closer);
    }

    public IntStream mapToInt(LongToIntFunction mapper) {
        Objects.requireNonNull(mapper);
        PrimitiveIterator.OfLong up = take();
        return new IntPipe(new PrimitiveIterator.OfInt() {
            public boolean hasNext() {
                return up.hasNext();
            }

            public int nextInt() {
                return mapper.applyAsInt(up.nextLong());
            }
        }, closer);
    }

    public DoubleStream mapToDouble(LongToDoubleFunction mapper) {
        Objects.requireNonNull(mapper);
        PrimitiveIterator.OfLong up = take();
        return new DoublePipe(new PrimitiveIterator.OfDouble() {
            public boolean hasNext() {
                return up.hasNext();
            }

            public double nextDouble() {
                return mapper.applyAsDouble(up.nextLong());
            }
        }, closer);
    }

    public LongStream flatMap(LongFunction<? extends LongStream> mapper) {
        Objects.requireNonNull(mapper);
        PrimitiveIterator.OfLong up = take();
        return chain(new AheadLong() {
            PrimitiveIterator.OfLong inner;
            LongStream innerStream;

            boolean compute() {
                for (;;) {
                    if (inner != null && inner.hasNext()) {
                        item = inner.nextLong();
                        return true;
                    }
                    if (innerStream != null) {
                        innerStream.close();
                        innerStream = null;
                        inner = null;
                    }
                    if (!up.hasNext()) return false;
                    innerStream = mapper.apply(up.nextLong());
                    if (innerStream != null) inner = innerStream.iterator();
                }
            }
        });
    }

    public LongStream distinct() {
        return boxed().distinct().mapToLong(Long::longValue);
    }

    public LongStream sorted() {
        PrimitiveIterator.OfLong up = take();
        return chain(new AheadLong() {
            long[] a;
            int i;

            boolean compute() {
                if (a == null) {
                    long[] buf = new long[16];
                    int n = 0;
                    while (up.hasNext()) {
                        if (n == buf.length) buf = java.util.Arrays.copyOf(buf, n * 2);
                        buf[n++] = up.nextLong();
                    }
                    a = java.util.Arrays.copyOf(buf, n);
                    java.util.Arrays.sort(a);
                }
                if (i >= a.length) return false;
                item = a[i++];
                return true;
            }
        });
    }

    public LongStream peek(LongConsumer action) {
        Objects.requireNonNull(action);
        PrimitiveIterator.OfLong up = take();
        return chain(new PrimitiveIterator.OfLong() {
            public boolean hasNext() {
                return up.hasNext();
            }

            public long nextLong() {
                long v = up.nextLong();
                action.accept(v);
                return v;
            }
        });
    }

    public LongStream limit(long maxSize) {
        if (maxSize < 0) throw new IllegalArgumentException(Long.toString(maxSize));
        PrimitiveIterator.OfLong up = take();
        return chain(new PrimitiveIterator.OfLong() {
            long n;

            public boolean hasNext() {
                return n < maxSize && up.hasNext();
            }

            public long nextLong() {
                if (n >= maxSize) throw new NoSuchElementException();
                n++;
                return up.nextLong();
            }
        });
    }

    public LongStream skip(long n) {
        if (n < 0) throw new IllegalArgumentException(Long.toString(n));
        PrimitiveIterator.OfLong up = take();
        return chain(new AheadLong() {
            long skipped;

            boolean compute() {
                while (skipped < n && up.hasNext()) {
                    up.nextLong();
                    skipped++;
                }
                if (!up.hasNext()) return false;
                item = up.nextLong();
                return true;
            }
        });
    }

    public LongStream takeWhile(LongPredicate predicate) {
        Objects.requireNonNull(predicate);
        PrimitiveIterator.OfLong up = take();
        return chain(new AheadLong() {
            boolean done;

            boolean compute() {
                if (done || !up.hasNext()) return false;
                long v = up.nextLong();
                if (!predicate.test(v)) {
                    done = true;
                    return false;
                }
                item = v;
                return true;
            }
        });
    }

    public LongStream dropWhile(LongPredicate predicate) {
        Objects.requireNonNull(predicate);
        PrimitiveIterator.OfLong up = take();
        return chain(new AheadLong() {
            boolean dropping = true;

            boolean compute() {
                while (up.hasNext()) {
                    long v = up.nextLong();
                    if (dropping && predicate.test(v)) continue;
                    dropping = false;
                    item = v;
                    return true;
                }
                return false;
            }
        });
    }

    public void forEach(LongConsumer action) {
        Objects.requireNonNull(action);
        PrimitiveIterator.OfLong it = take();
        while (it.hasNext()) action.accept(it.nextLong());
    }

    public void forEachOrdered(LongConsumer action) {
        forEach(action);
    }

    public long[] toArray() {
        PrimitiveIterator.OfLong it = take();
        long[] buf = new long[16];
        int n = 0;
        while (it.hasNext()) {
            if (n == buf.length) buf = java.util.Arrays.copyOf(buf, n * 2);
            buf[n++] = it.nextLong();
        }
        return java.util.Arrays.copyOf(buf, n);
    }

    public long reduce(long identity, LongBinaryOperator op) {
        PrimitiveIterator.OfLong it = take();
        long r = identity;
        while (it.hasNext()) r = op.applyAsLong(r, it.nextLong());
        return r;
    }

    public OptionalLong reduce(LongBinaryOperator op) {
        Objects.requireNonNull(op);
        PrimitiveIterator.OfLong it = take();
        if (!it.hasNext()) return OptionalLong.empty();
        long r = it.nextLong();
        while (it.hasNext()) r = op.applyAsLong(r, it.nextLong());
        return OptionalLong.of(r);
    }

    public <R> R collect(Supplier<R> supplier, ObjLongConsumer<R> accumulator, BiConsumer<R, R> combiner) {
        Objects.requireNonNull(combiner);
        PrimitiveIterator.OfLong it = take();
        R r = supplier.get();
        while (it.hasNext()) accumulator.accept(r, it.nextLong());
        return r;
    }

    public long sum() {
        PrimitiveIterator.OfLong it = take();
        long s = 0;
        while (it.hasNext()) s += it.nextLong();
        return s;
    }

    public OptionalLong min() {
        return reduce(Math::min);
    }

    public OptionalLong max() {
        return reduce(Math::max);
    }

    public long count() {
        PrimitiveIterator.OfLong it = take();
        long n = 0;
        while (it.hasNext()) {
            it.nextLong();
            n++;
        }
        return n;
    }

    public OptionalDouble average() {
        long count = 0, sum = 0;
        PrimitiveIterator.OfLong it = take();
        while (it.hasNext()) {
            count++;
            sum += it.nextLong();
        }
        return count > 0 ? OptionalDouble.of((double) sum / count) : OptionalDouble.empty();
    }

    public LongSummaryStatistics summaryStatistics() {
        LongSummaryStatistics s = new LongSummaryStatistics();
        PrimitiveIterator.OfLong it = take();
        while (it.hasNext()) s.accept(it.nextLong());
        return s;
    }

    public boolean anyMatch(LongPredicate predicate) {
        PrimitiveIterator.OfLong it = take();
        while (it.hasNext())
            if (predicate.test(it.nextLong())) return true;
        return false;
    }

    public boolean allMatch(LongPredicate predicate) {
        PrimitiveIterator.OfLong it = take();
        while (it.hasNext())
            if (!predicate.test(it.nextLong())) return false;
        return true;
    }

    public boolean noneMatch(LongPredicate predicate) {
        return !anyMatch(predicate);
    }

    public OptionalLong findFirst() {
        PrimitiveIterator.OfLong it = take();
        return it.hasNext() ? OptionalLong.of(it.nextLong()) : OptionalLong.empty();
    }

    public OptionalLong findAny() {
        return findFirst();
    }

    public DoubleStream asDoubleStream() {
        return mapToDouble(i -> (double) i);
    }

    public Stream<Long> boxed() {
        return mapToObj(Long::valueOf);
    }

    public PrimitiveIterator.OfLong iterator() {
        return take();
    }

    public boolean isParallel() {
        return closer.parallel;
    }

    public LongStream sequential() {
        closer.parallel = false;
        return this;
    }

    public LongStream parallel() {
        closer.parallel = true;
        return this;
    }

    public LongStream unordered() {
        return this;
    }

    public LongStream onClose(Runnable closeHandler) {
        Objects.requireNonNull(closeHandler);
        if (used) throw RefPipe.linked();
        closer.add(closeHandler);
        return this;
    }

    public void close() {
        closer.close();
    }

    static final class PBuilder implements LongStream.Builder {
        private long[] items = new long[8];
        private int n;
        private boolean built;

        public void accept(long t) {
            if (built) throw new IllegalStateException();
            if (n == items.length) items = java.util.Arrays.copyOf(items, n * 2);
            items[n++] = t;
        }

        public LongStream build() {
            if (built) throw new IllegalStateException();
            built = true;
            return StreamSupport.ofLongs(items, 0, n);
        }
    }
}
