using System;
using System.Text;
using System.Collections.Generic;
using System.Linq;

// top-level statements, string handling and console input
Console.WriteLine("Enter lines (stdin):");
var lines = new List<string>();
string? line;
while ((line = Console.ReadLine()) != null)
    lines.Add(line);
Console.WriteLine($"read {lines.Count} lines");
foreach (var l in lines)
{
    var words = l.Split(' ', StringSplitOptions.RemoveEmptyEntries);
    Console.WriteLine($"'{l.Trim()}' -> {words.Length} words, longest '{words.OrderByDescending(w => w.Length).FirstOrDefault() ?? ""}'");
}

string s = "Hello, World";
Console.WriteLine(s.ToUpper() + " " + s.ToLower());
Console.WriteLine(s.Substring(7) + "|" + s.Substring(0, 5));
Console.WriteLine($"{s.IndexOf('o')} {s.LastIndexOf('o')} {s.IndexOf("World")} {s.Contains("lo, W")}");
Console.WriteLine(s.Replace("World", "C#").PadLeft(15, '*').PadRight(18, '-'));
Console.WriteLine(string.Concat(s.Reverse()));
Console.WriteLine(new string(s.Where(char.IsLetter).ToArray()));
Console.WriteLine(s.StartsWith("Hell") && s.EndsWith("ld"));
Console.WriteLine(string.Join("-", "a,b,,c".Split(',')));
Console.WriteLine("  padded  ".Trim().Length);
Console.WriteLine(string.IsNullOrEmpty("") + " " + string.IsNullOrWhiteSpace("  "));
Console.WriteLine(s[0] + s[s.Length - 1]);
Console.WriteLine($"{s[0]}{s[^1]}");
Console.WriteLine("abc".CompareTo("abd") + " " + string.Compare("b", "a"));
Console.WriteLine(s.ToCharArray().Count(c => "aeiou".Contains(char.ToLower(c))));

var sb = new StringBuilder();
for (char c = 'a'; c <= 'e'; c++) sb.Append(c).Append(',');
sb.Length--;
sb.Insert(0, "[").Append(']');
Console.WriteLine(sb);
Console.WriteLine(sb.ToString().Replace(",", ""));

// numbers and formatting
int n = int.Parse("1234");
double d = double.Parse("3.5");
Console.WriteLine(n * 2 + " " + d * 2);
Console.WriteLine(int.TryParse("12x", out int bad) + " " + bad);
Console.WriteLine($"{n:D6} {n:X} {255:x2} {d:F3} {1e6:N0} {0.125:P1} {-5,4}|{"x",-3}|");
Console.WriteLine(Math.Round(2.5) + " " + Math.Round(3.5) + " " + Math.Round(2.567, 2));
Console.WriteLine(Math.Max(3, 7) + Math.Min(-1, 2) + Math.Abs(-10) + (int)Math.Pow(2, 10));
Console.WriteLine(10 / 3 + " " + 10 % 3 + " " + -7 / 2 + " " + -7 % 2 + " " + 10.0 / 4);
Console.WriteLine(int.MaxValue + " " + int.MinValue + " " + long.MaxValue);
Console.WriteLine((1.0 / 0) + " " + (-1.0 / 0) + " " + double.NaN);
Console.WriteLine(0.1 + 0.2);
Console.WriteLine(100.0 / 3.0);
Console.WriteLine(1.5f * 2);
Console.WriteLine((byte)300 + " " + (sbyte)200 + " " + (short)70000 + " " + (char)66);
Console.WriteLine(unchecked(int.MaxValue + 1));
Console.WriteLine(Convert.ToString(10, 2) + " " + Convert.ToInt32("ff", 16));
Console.WriteLine(5.ToString("000") + " " + 3.14159.ToString("0.00") + " " + 42.ToString());
uint u = 4000000000;
Console.WriteLine(u + " " + (u / 3));
ulong big = ulong.MaxValue;
Console.WriteLine(big.ToString());
decimal money = 19.99m;
Console.WriteLine(money * 3);
char ch = 'x';
Console.WriteLine(char.IsDigit('7') + " " + char.IsUpper(ch) + " " + (char)(ch + 1) + " " + (int)ch);

// switch statements and expressions on strings
foreach (var cmd in new[] { "start", "stop", "pause", "STOP" })
{
    switch (cmd.ToLower())
    {
        case "start":
            Console.WriteLine("starting");
            break;
        case "stop":
        case "halt":
            Console.WriteLine("stopping");
            break;
        default:
            Console.WriteLine($"unknown: {cmd}");
            break;
    }
}
static string Grade(int score) => score switch
{
    >= 90 => "A",
    >= 80 and < 90 => "B",
    >= 70 => "C",
    _ => "F"
};
Console.WriteLine(string.Join(" ", new[] { 95, 85, 72, 10 }.Select(Grade)));

// nullable value types
int? maybe = null;
Console.WriteLine(maybe.HasValue + " " + (maybe ?? 7) + " " + maybe.GetValueOrDefault());
maybe = 5;
maybe += 1;
Console.WriteLine(maybe + " " + (maybe > 3));
int?[] arr = { 1, null, 3 };
Console.WriteLine(arr.Count(x => x.HasValue) + " " + arr.Sum(x => x ?? 0));
