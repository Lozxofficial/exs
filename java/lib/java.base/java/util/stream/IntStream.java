package java.util.stream;

import java.util.Iterator;
import java.util.NoSuchElementException;
import java.util.Objects;
import java.util.OptionalInt;
import java.util.OptionalDouble;
import java.util.PrimitiveIterator;
import java.util.IntSummaryStatistics;
import java.util.function.BiConsumer;
import java.util.function.IntBinaryOperator;
import java.util.function.IntConsumer;
import java.util.function.IntFunction;
import java.util.function.IntPredicate;
import java.util.function.IntSupplier;
import java.util.function.IntUnaryOperator;
import java.util.function.ObjIntConsumer;
import java.util.function.Supplier;
import java.util.function.IntToLongFunction;
import java.util.function.IntToDoubleFunction;

public interface IntStream extends BaseStream<Integer, IntStream> {
    IntStream filter(IntPredicate predicate);

    IntStream map(IntUnaryOperator mapper);

    <U> Stream<U> mapToObj(IntFunction<? extends U> mapper);

    LongStream mapToLong(IntToLongFunction mapper);

    DoubleStream mapToDouble(IntToDoubleFunction mapper);

    IntStream flatMap(IntFunction<? extends IntStream> mapper);

    IntStream distinct();

    IntStream sorted();

    IntStream peek(IntConsumer action);

    IntStream limit(long maxSize);

    IntStream skip(long n);

    IntStream takeWhile(IntPredicate predicate);

    IntStream dropWhile(IntPredicate predicate);

    void forEach(IntConsumer action);

    void forEachOrdered(IntConsumer action);

    int[] toArray();

    int reduce(int identity, IntBinaryOperator op);

    OptionalInt reduce(IntBinaryOperator op);

    <R> R collect(Supplier<R> supplier, ObjIntConsumer<R> accumulator, BiConsumer<R, R> combiner);

    int sum();

    OptionalInt min();

    OptionalInt max();

    long count();

    OptionalDouble average();

    IntSummaryStatistics summaryStatistics();

    boolean anyMatch(IntPredicate predicate);

    boolean allMatch(IntPredicate predicate);

    boolean noneMatch(IntPredicate predicate);

    OptionalInt findFirst();

    OptionalInt findAny();

    LongStream asLongStream();

    DoubleStream asDoubleStream();

    Stream<Integer> boxed();

    PrimitiveIterator.OfInt iterator();

    public static Builder builder() {
        return new IntPipe.PBuilder();
    }

    public static IntStream empty() {
        return of(new int[0]);
    }

    public static IntStream of(int t) {
        return of(new int[] {t});
    }

    public static IntStream of(int... values) {
        return java.util.Arrays.stream(values);
    }

    public static IntStream iterate(final int seed, final IntUnaryOperator f) {
        Objects.requireNonNull(f);
        return new IntPipe(new PrimitiveIterator.OfInt() {
            boolean started;
            int prev;

            public boolean hasNext() {
                return true;
            }

            public int nextInt() {
                prev = started ? f.applyAsInt(prev) : seed;
                started = true;
                return prev;
            }
        }, new Closer());
    }

    public static IntStream iterate(int seed, IntPredicate hasNext, IntUnaryOperator next) {
        Objects.requireNonNull(next);
        Objects.requireNonNull(hasNext);
        return new IntPipe(new PrimitiveIterator.OfInt() {
            boolean started, finished, ready;
            int prev, item;

            public boolean hasNext() {
                if (ready) return true;
                if (finished) return false;
                int v = started ? next.applyAsInt(prev) : seed;
                started = true;
                if (!hasNext.test(v)) {
                    finished = true;
                    return false;
                }
                item = prev = v;
                ready = true;
                return true;
            }

            public int nextInt() {
                if (!hasNext()) throw new NoSuchElementException();
                ready = false;
                return item;
            }
        }, new Closer());
    }

    public static IntStream generate(IntSupplier s) {
        Objects.requireNonNull(s);
        return new IntPipe(new PrimitiveIterator.OfInt() {
            public boolean hasNext() {
                return true;
            }

            public int nextInt() {
                return s.getAsInt();
            }
        }, new Closer());
    }

    public static IntStream range(int startInclusive, int endExclusive) {
        if (startInclusive >= endExclusive) return empty();
        return new IntPipe(new PrimitiveIterator.OfInt() {
            int next = startInclusive;

            public boolean hasNext() {
                return next < endExclusive;
            }

            public int nextInt() {
                if (next >= endExclusive) throw new NoSuchElementException();
                return next++;
            }
        }, new Closer());
    }

    public static IntStream rangeClosed(int startInclusive, int endInclusive) {
        if (startInclusive > endInclusive) return empty();
        return new IntPipe(new PrimitiveIterator.OfInt() {
            int next = startInclusive;
            boolean done;

            public boolean hasNext() {
                return !done;
            }

            public int nextInt() {
                if (done) throw new NoSuchElementException();
                int v = next;
                if (v == endInclusive) done = true;
                else next++;
                return v;
            }
        }, new Closer());
    }

    public static IntStream concat(IntStream a, IntStream b) {
        Objects.requireNonNull(a);
        Objects.requireNonNull(b);
        PrimitiveIterator.OfInt ia = a.iterator(), ib = b.iterator();
        return new IntPipe(new PrimitiveIterator.OfInt() {
            public boolean hasNext() {
                return ia.hasNext() || ib.hasNext();
            }

            public int nextInt() {
                return ia.hasNext() ? ia.nextInt() : ib.nextInt();
            }
        }, Closer.both(RefPipe.closerOf(a), RefPipe.closerOf(b)));
    }

    public interface Builder extends IntConsumer {
        void accept(int t);

        default Builder add(int t) {
            accept(t);
            return this;
        }

        IntStream build();
    }
}
