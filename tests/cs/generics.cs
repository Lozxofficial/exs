using System;
using System.Collections.Generic;
using System.Linq;

interface IStack<T> : IEnumerable<T>
{
    void Push(T item);
    T Pop();
    int Count { get; }
}

class Stack<T> : IStack<T>
{
    private T[] items = new T[2];
    private int count;

    public int Count => count;

    public void Push(T item)
    {
        if (count == items.Length)
            Array.Resize(ref items, items.Length * 2);
        items[count++] = item;
    }

    public T Pop()
    {
        if (count == 0) throw new InvalidOperationException("Stack is empty");
        return items[--count];
    }

    public T Peek() => items[count - 1];

    public IEnumerator<T> GetEnumerator()
    {
        for (int i = count - 1; i >= 0; i--)
            yield return items[i];
    }
}

class Pair<TKey, TValue>
{
    public TKey Key { get; }
    public TValue Value { get; set; }
    public Pair(TKey key, TValue value) { Key = key; Value = value; }
    public override string ToString() => $"{Key}={Value}";
}

static class Util
{
    public static T Max<T>(T a, T b) where T : IComparable<T> => a.CompareTo(b) >= 0 ? a : b;

    public static List<TOut> Map<TIn, TOut>(IEnumerable<TIn> items, Func<TIn, TOut> f)
    {
        var result = new List<TOut>();
        foreach (var x in items) result.Add(f(x));
        return result;
    }

    public static int Sum(params int[] xs)
    {
        int s = 0;
        foreach (var x in xs) s += x;
        return s;
    }

    public static string Greet(string name, string greeting = "Hello", int times = 1)
    {
        var parts = new List<string>();
        for (int i = 0; i < times; i++) parts.Add($"{greeting}, {name}!");
        return string.Join(" ", parts);
    }
}

class Vector
{
    public double X { get; }
    public double Y { get; }
    public Vector(double x, double y) { X = x; Y = y; }
    public static Vector operator +(Vector a, Vector b) => new Vector(a.X + b.X, a.Y + b.Y);
    public static Vector operator *(Vector a, double k) => new Vector(a.X * k, a.Y * k);
    public static bool operator ==(Vector a, Vector b) => a.X == b.X && a.Y == b.Y;
    public static bool operator !=(Vector a, Vector b) => !(a == b);
    public double Length => Math.Sqrt(X * X + Y * Y);
    public override bool Equals(object o) => o is Vector v && this == v;
    public override int GetHashCode() => X.GetHashCode() ^ Y.GetHashCode();
    public override string ToString() => $"<{X}, {Y}>";
}

class Matrix
{
    private readonly int[,] cells;
    public Matrix(int rows, int cols) { cells = new int[rows, cols]; }
    public int this[int r, int c]
    {
        get => cells[r, c];
        set => cells[r, c] = value;
    }
}

class Grid
{
    private readonly Dictionary<string, int> values = new Dictionary<string, int>();
    public int this[string key]
    {
        get => values.TryGetValue(key, out var v) ? v : -1;
        set => values[key] = value;
    }
}

abstract class Animal
{
    protected string name;
    protected Animal(string name) { this.name = name; }
    public abstract string Sound();
    public virtual string Describe() => $"{name} says {Sound()}";
}

class Dog : Animal
{
    public Dog(string name) : base(name) { }
    public override string Sound() => "Woof";
}

class Puppy : Dog
{
    public Puppy(string name) : base(name) { }
    public override string Sound() => "Yip";
    public override string Describe() => base.Describe() + " (a puppy)";
}

class Resource : IDisposable
{
    private readonly string name;
    public Resource(string name) { this.name = name; Console.WriteLine($"open {name}"); }
    public void Dispose() => Console.WriteLine($"close {name}");
}

class NotFoundException : Exception
{
    public string Key { get; }
    public NotFoundException(string key) : base($"Key '{key}' not found") { Key = key; }
}

class Counter
{
    public static int Instances { get; private set; }
    public int Id { get; }
    public Counter() { Id = ++Instances; }
}

class Program
{
    static IEnumerable<int> Primes()
    {
        for (int n = 2; ; n++)
        {
            bool prime = true;
            for (int d = 2; d * d <= n; d++)
                if (n % d == 0) { prime = false; break; }
            if (prime) yield return n;
            if (n > 50) yield break;
        }
    }

    static void Main()
    {
        var s = new Stack<string>();
        s.Push("a"); s.Push("b"); s.Push("c");
        Console.WriteLine($"count {s.Count}, peek {s.Peek()}");
        Console.WriteLine(string.Join(",", s));
        Console.WriteLine(s.Pop() + s.Pop());
        try { s.Pop(); s.Pop(); }
        catch (InvalidOperationException e) { Console.WriteLine(e.Message); }

        var ints = new Stack<int>();
        for (int i = 0; i < 5; i++) ints.Push(i * i);
        Console.WriteLine(ints.Sum());
        Console.WriteLine(string.Join(" ", ints.Where(x => x > 1).OrderBy(x => x)));

        var p = new Pair<string, int>("age", 41);
        p.Value++;
        Console.WriteLine(p);
        var pairs = new List<Pair<string, double>> { new("pi", 3.14), new("e", 2.72) };
        Console.WriteLine(pairs.OrderBy(x => x.Value).First());

        Console.WriteLine(Util.Max(3, 9));
        Console.WriteLine(Util.Max("apple", "banana"));
        Console.WriteLine(string.Join("|", Util.Map(new[] { 1, 2, 3 }, x => x * 1.5)));
        Console.WriteLine(Util.Sum());
        Console.WriteLine(Util.Sum(1, 2, 3, 4));
        Console.WriteLine(Util.Greet("Ann"));
        Console.WriteLine(Util.Greet("Bo", times: 2));
        Console.WriteLine(Util.Greet(greeting: "Hi", name: "Cy"));

        var v = new Vector(3, 4) + new Vector(1, 1) * 2;
        Console.WriteLine($"{v} length {v.Length:F3}");
        Console.WriteLine(new Vector(1, 2) == new Vector(1, 2));
        Console.WriteLine(new Vector(1, 2).Equals(new Vector(2, 1)));

        var m = new Matrix(3, 3);
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 3; c++)
                m[r, c] = r * 3 + c;
        Console.WriteLine(m[2, 1] + m[1, 2]);
        var g = new Grid();
        g["x"] = 10;
        Console.WriteLine($"{g["x"]} {g["y"]}");

        Animal[] zoo = { new Dog("Rex"), new Puppy("Bit") };
        foreach (var a in zoo) Console.WriteLine(a.Describe());
        Console.WriteLine(zoo.Count(a => a is Puppy));

        using (var r1 = new Resource("one"))
        {
            using var r2 = new Resource("two");
            Console.WriteLine("working");
        }

        try { throw new NotFoundException("cfg"); }
        catch (NotFoundException e) { Console.WriteLine($"{e.Message} [{e.Key}]"); }

        var cs = new[] { new Counter(), new Counter(), new Counter() };
        Console.WriteLine($"{Counter.Instances} {cs[2].Id}");

        Console.WriteLine(string.Join(" ", Primes()));
        Console.WriteLine(Primes().Skip(3).Take(4).Aggregate((x, y) => x * y));

        int[] arr = { 5, 1, 4 };
        int[][] jag = { new[] { 1, 2 }, new[] { 3 } };
        Console.WriteLine(jag.Sum(row => row.Length) + arr.Max());
        var lookup = new Dictionary<char, List<string>>();
        foreach (var w in new[] { "apple", "avocado", "banana", "blueberry", "cherry" })
        {
            if (!lookup.ContainsKey(w[0])) lookup[w[0]] = new List<string>();
            lookup[w[0]].Add(w);
        }
        foreach (var kv in lookup)
            Console.WriteLine($"{kv.Key}: {kv.Value.Count} ({string.Join(", ", kv.Value)})");
        var hs = new HashSet<int> { 1, 2, 3 };
        hs.UnionWith(new[] { 3, 4 });
        Console.WriteLine($"{hs.Count} {hs.Contains(4)}");
        var q = new Queue<string>();
        q.Enqueue("x"); q.Enqueue("y");
        Console.WriteLine(q.Dequeue() + q.Peek() + q.Count);
    }
}
