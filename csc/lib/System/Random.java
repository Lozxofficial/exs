package System;

public class Random {
    private final java.util.Random r;

    public Random() { r = new java.util.Random(); }
    public Random(int seed) { r = new java.util.Random(seed); }

    public static final Random Shared = new Random();

    public static Random get_Shared() { return Shared; }

    public int Next() { return r.nextInt(Integer.MAX_VALUE); }
    public int Next(int max) {
        if (max < 0) throw new ArgumentOutOfRangeException("maxValue", "'maxValue' must be greater than zero.");
        return max == 0 ? 0 : r.nextInt(max);
    }
    public int Next(int min, int max) {
        if (min > max) throw new ArgumentOutOfRangeException("minValue", "'minValue' cannot be greater than maxValue.");
        long range = (long) max - min;
        return range == 0 ? min : (int) (min + (long) (r.nextDouble() * range));
    }
    public long NextInt64() { return r.nextLong() & Long.MAX_VALUE; }
    public long NextInt64(long min, long max) { return min + (long) (r.nextDouble() * (max - min)); }
    public double NextDouble() { return r.nextDouble(); }
    public float NextSingle() { return r.nextFloat(); }
    public void NextBytes(byte[] b) { r.nextBytes(b); }

    public <T> void Shuffle(T[] a) {
        for (int i = a.length - 1; i > 0; i--) {
            int j = r.nextInt(i + 1);
            T t = a[i];
            a[i] = a[j];
            a[j] = t;
        }
    }
}
