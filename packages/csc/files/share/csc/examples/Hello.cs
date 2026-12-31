// csc -run Hello.cs -- you   (or: csc Hello.cs, then java -jar Hello.jar you)
using System;
using System.Linq;

record Planet(string Name, double Moons);

class Hello
{
    static void Main(string[] args)
    {
        string who = args.Length > 0 ? string.Join(" ", args) : "world";
        Console.WriteLine($"Hello, {who}!");
        var planets = new[] { new Planet("Mars", 2), new Planet("Earth", 1), new Planet("Jupiter", 95) };
        foreach (var p in planets.OrderBy(p => p.Moons))
            Console.WriteLine($"{p.Name,-8} {p.Moons,3}");
        Console.WriteLine($"Total moons: {planets.Sum(p => p.Moons)}");
    }
}
