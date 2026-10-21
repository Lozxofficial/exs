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

public interface LongStream extends BaseStream<Long, LongStream> {
    LongStream filter(LongPredicate predicate);

    LongStream map(LongUnaryOperator mapper);

    <U> Stream<U> mapToObj(LongFunction<? extends U> mapper);

    IntStream mapToInt(LongToIntFunction mapper);

    DoubleStream mapToDouble(LongToDoubleFunction mapper);

    LongStream flatMap(LongFunction<? extends LongStream> mapper);

    LongStream distinct();

    LongStream sorted();

    LongStream peek(LongConsumer action);

    LongStream limit(long maxSize);

    LongStream skip(long n);

    LongStream takeWhile(LongPredicate predicate);

    LongStream dropWhile(LongPredicate predicate);

    void forEach(LongConsumer action);

    void forEachOrdered(LongConsumer action);

    long[] toArray();

    long reduce(long identity, LongBinaryOperator op);

    OptionalLong reduce(LongBinaryOperator op);

    <R> R collect(Supplier<R> supplier, ObjLongConsumer<R> accumulator, BiConsumer<R, R> combiner);

    long sum();

    OptionalLong min();

    OptionalLong max();

    long count();

    OptionalDouble average();

    LongSummaryStatistics summaryStatistics();

    boolean anyMatch(LongPredicate predicate);

    boolean allMatch(LongPredicate predicate);

    boolean noneMatch(LongPredicate predicate);

    OptionalLong findFirst();

    OptionalLong findAny();

    DoubleStream asDoubleStream();

    Stream<Long> boxed();

    PrimitiveIterator.OfLong iterator();

    public static Builder builder() {
        return new LongPipe.PBuilder();
    }

    public static LongStream empty() {
        return of(new long[0]);
    }

    public static LongStream of(long t) {
        return of(new long[] {t});
    }

    public static LongStream of(long... values) {
        return java.util.Arrays.stream(values);
    }

    public static LongStream iterate(final long seed, final LongUnaryOperator f) {
        Objects.requireNonNull(f);
        return new LongPipe(new PrimitiveIterator.OfLong() {
            boolean started;
            long prev;

            public boolean hasNext() {
                return true;
            }

            public long nextLong() {
                prev = started ? f.applyAsLong(prev) : seed;
                started = true;
                return prev;
            }
        }, new Closer());
    }

    public static LongStream iterate(long seed, LongPredicate hasNext, LongUnaryOperator next) {
        Objects.requireNonNull(next);
        Objects.requireNonNull(hasNext);
        return new LongPipe(new PrimitiveIterator.OfLong() {
            boolean started, finished, ready;
            long prev, item;

            public boolean hasNext() {
                if (ready) return true;
                if (finished) return false;
                long v = started ? next.applyAsLong(prev) : seed;
                started = true;
                if (!hasNext.test(v)) {
                    finished = true;
                    return false;
                }
                item = prev = v;
                ready = true;
                return true;
            }

            public long nextLong() {
                if (!hasNext()) throw new NoSuchElementException();
                ready = false;
                return item;
            }
        }, new Closer());
    }

    public static LongStream generate(LongSupplier s) {
        Objects.requireNonNull(s);
        return new LongPipe(new PrimitiveIterator.OfLong() {
            public boolean hasNext() {
                return true;
            }

            public long nextLong() {
                return s.getAsLong();
            }
        }, new Closer());
    }

    public static LongStream range(long startInclusive, long endExclusive) {
        if (startInclusive >= endExclusive) return empty();
        return new LongPipe(new PrimitiveIterator.OfLong() {
            long next = startInclusive;

            public boolean hasNext() {
                return next < endExclusive;
            }

            public long nextLong() {
                if (next >= endExclusive) throw new NoSuchElementException();
                return next++;
            }
        }, new Closer());
    }

    public static LongStream rangeClosed(long startInclusive, long endInclusive) {
        if (startInclusive > endInclusive) return empty();
        return new LongPipe(new PrimitiveIterator.OfLong() {
            long next = startInclusive;
            boolean done;

            public boolean hasNext() {
                return !done;
            }

            public long nextLong() {
                if (done) throw new NoSuchElementException();
                long v = next;
                if (v == endInclusive) done = true;
                else next++;
                return v;
            }
        }, new Closer());
    }

    public static LongStream concat(LongStream a, LongStream b) {
        Objects.requireNonNull(a);
        Objects.requireNonNull(b);
        PrimitiveIterator.OfLong ia = a.iterator(), ib = b.iterator();
        return new LongPipe(new PrimitiveIterator.OfLong() {
            public boolean hasNext() {
                return ia.hasNext() || ib.hasNext();
            }

            public long nextLong() {
                return ia.hasNext() ? ia.nextLong() : ib.nextLong();
            }
        }, Closer.both(RefPipe.closerOf(a), RefPipe.closerOf(b)));
    }

    public interface Builder extends LongConsumer {
        void accept(long t);

        default Builder add(long t) {
            accept(t);
            return this;
        }

        LongStream build();
    }
}
