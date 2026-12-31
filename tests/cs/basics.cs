using System;
using System.Collections.Generic;
using System.Linq;
using System.Text;

namespace Demo
{
    enum Color { Red, Green = 5, Blue }

    interface IShape
    {
        double Area();
        string Name { get; }
    }

    abstract class Shape : IShape
    {
        public abstract double Area();
        public virtual string Name => GetType().Name;
        public override string ToString() => $"{Name} with area {Area():F2}";
    }

    class Circle : Shape
    {
        public double Radius { get; }
        public Circle(double r) { Radius = r; }
        public override double Area() => Math.PI * Radius * Radius;
    }

    class Rect : Shape
    {
        public double W { get; set; }
        public double H { get; set; }
        public override double Area() => W * H;
        public override string Name => "Rectangle";
    }

    struct Point
    {
        public int X, Y;
        public Point(int x, int y) { X = x; Y = y; }
        public override string ToString() => $"({X}, {Y})";
    }

    record Person(string First, string Last, int Age);

    static class Ext
    {
        public static int Squared(this int x) => x * x;
        public static string Shout(this string s) => s.ToUpper() + "!";
    }

    class Counter
    {
        private int count;
        public event Action<int> Changed;
        public void Inc()
        {
            count++;
            Changed?.Invoke(count);
        }
    }

    class Program
    {
        static int Fib(int n) => n < 2 ? n : Fib(n - 1) + Fib(n - 2);

        static IEnumerable<int> Evens(int max)
        {
            for (int i = 0; i <= max; i += 2)
                yield return i;
        }

        static void Swap<T>(ref T a, ref T b)
        {
            T t = a;
            a = b;
            b = t;
        }

        static bool TryHalf(int n, out int half)
        {
            if (n % 2 == 0) { half = n / 2; return true; }
            half = 0;
            return false;
        }

        static string Describe(object o) => o switch
        {
            int i when i > 100 => "big int",
            int i => $"int {i}",
            string s => $"string of {s.Length}",
            null => "null",
            _ => "something else"
        };

        static void Main(string[] args)
        {
            // arithmetic and strings
            int a = 17, b = 5;
            Console.WriteLine($"{a} / {b} = {a / b}, {a} % {b} = {a % b}");
            double d = 10.0 / 4;
            Console.WriteLine("d = " + d);
            Console.WriteLine(1.0 / 3);
            Console.WriteLine(string.Format("{0,5}|{1,-5}|{2:X4}", 42, "ab", 255));
            long big = long.MaxValue;
            Console.WriteLine(big);
            Console.WriteLine($"{3.14159:F3} {0.5:P0} {1234567.891:N2}");
            char c = 'A';
            c++;
            Console.WriteLine(c);
            Console.WriteLine((int)'z');

            // control flow
            var sb = new StringBuilder();
            for (int i = 1; i <= 15; i++)
            {
                if (i % 15 == 0) sb.Append("FizzBuzz");
                else if (i % 3 == 0) sb.Append("Fizz");
                else if (i % 5 == 0) sb.Append("Buzz");
                else sb.Append(i);
                sb.Append(' ');
            }
            Console.WriteLine(sb.ToString().TrimEnd());
            Console.WriteLine($"Fib(20) = {Fib(20)}");

            // classes, interfaces, polymorphism
            var shapes = new List<Shape> { new Circle(1.5), new Rect { W = 2, H = 3 } };
            foreach (var s in shapes)
                Console.WriteLine(s);
            Console.WriteLine($"Total area: {shapes.Sum(s => s.Area()):F3}");

            // structs and records
            var p = new Point(1, 2);
            var q = p;
            q.X = 10;
            Console.WriteLine($"{p} {q}");
            var alice = new Person("Alice", "Smith", 30);
            var older = alice with { Age = 31 };
            Console.WriteLine(alice);
            Console.WriteLine(older);
            Console.WriteLine(alice == new Person("Alice", "Smith", 30));

            // enums
            Color col = Color.Blue;
            Console.WriteLine($"{col} = {(int)col}");
            foreach (Color x in new[] { Color.Red, Color.Green })
                Console.WriteLine(x);

            // collections and LINQ
            var nums = new List<int> { 5, 3, 8, 1, 9, 2 };
            nums.Sort();
            Console.WriteLine(string.Join(", ", nums));
            var evens = nums.Where(n => n % 2 == 0).Select(n => n * 10).ToList();
            Console.WriteLine(string.Join(" ", evens));
            Console.WriteLine($"max={nums.Max()} min={nums.Min()} avg={nums.Average():F2} count={nums.Count}");
            var dict = new Dictionary<string, int>();
            foreach (var w in "the quick brown fox jumps over the lazy dog the end".Split(' '))
                dict[w] = dict.TryGetValue(w, out var n) ? n + 1 : 1;
            foreach (var kv in dict.OrderByDescending(kv => kv.Value).ThenBy(kv => kv.Key).Take(3))
                Console.WriteLine($"{kv.Key}: {kv.Value}");
            var people = new[] {
                new Person("Bob", "Jones", 25), new Person("Carol", "White", 35),
                new Person("Dan", "Brown", 25)
            };
            foreach (var g in people.GroupBy(x => x.Age).OrderBy(g => g.Key))
                Console.WriteLine($"{g.Key}: {string.Join(", ", g.Select(x => x.First))}");
            Console.WriteLine(string.Join(",", Evens(10)));
            int[] arr = { 4, 2, 7 };
            Array.Sort(arr);
            Console.WriteLine($"[{string.Join(", ", arr)}] length {arr.Length}");

            // generics, ref/out
            int x1 = 1, x2 = 2;
            Swap(ref x1, ref x2);
            Console.WriteLine($"{x1} {x2}");
            if (TryHalf(42, out int h)) Console.WriteLine($"half is {h}");
            Console.WriteLine(int.TryParse("abc", out _) ? "parsed" : "not a number");

            // lambdas and closures
            int total = 0;
            Action<int> add = v => total += v;
            add(5); add(7);
            Console.WriteLine($"total {total}");
            Func<int, Func<int, int>> adder = m => k => m + k;
            Console.WriteLine(adder(3)(4));
            var counter = new Counter();
            counter.Changed += v => Console.WriteLine($"changed to {v}");
            counter.Inc();
            counter.Inc();

            // extension methods, pattern matching
            Console.WriteLine(7.Squared());
            Console.WriteLine("hello".Shout());
            Console.WriteLine(Describe(5));
            Console.WriteLine(Describe(500));
            Console.WriteLine(Describe("abc"));
            Console.WriteLine(Describe(null));
            Console.WriteLine(Describe(2.5));

            // exceptions
            try
            {
                int zero = 0;
                Console.WriteLine(10 / zero);
            }
            catch (DivideByZeroException e)
            {
                Console.WriteLine($"caught: {e.Message}");
            }
            finally
            {
                Console.WriteLine("finally ran");
            }
            try
            {
                throw new InvalidOperationException("bad state");
            }
            catch (Exception e) when (e is InvalidOperationException)
            {
                Console.WriteLine($"{e.GetType().Name}: {e.Message}");
            }

            // nullable and null operators
            int? maybe = null;
            Console.WriteLine(maybe ?? -1);
            maybe = 3;
            Console.WriteLine(maybe.HasValue ? maybe.Value * 2 : 0);
            string str = null;
            Console.WriteLine(str?.Length ?? 0);

            // local function, switch statement, tuples
            int Twice(int v) => v * 2;
            Console.WriteLine(Twice(21));
            switch (col)
            {
                case Color.Red: Console.WriteLine("red"); break;
                case Color.Blue: Console.WriteLine("blue"); break;
                default: Console.WriteLine("other"); break;
            }
        }
    }
}
