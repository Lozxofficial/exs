# basics: literals, control flow, strings, methods
x = 10
y = 3
puts x + y, x - y, x * y, x / y, x % y, x ** y, -7 / 2, -7 % 2, 7.fdiv(2)
puts 2**100, (2**64) / 3, 10.0 / 3, 1e20.to_i, 0.1 + 0.2, 1.0 / 0
puts 255.to_s(2), "ff".to_i(16), 3.7.round, 3.14159.round(2), -3.7.truncate, 10.gcd(4)
s = "Hello, World"
puts s.length, s.upcase, s.downcase, s.reverse, s[0, 5], s[-5..], s.sub("World", "Ruby")
puts s.include?("World"), s.start_with?("Hell"), s.index("o"), s.count("l"), s * 2
puts "%05.2f|%-5s|%x|%08b" % [3.14159, "ab", 255, 5]
puts "a,b,,c".split(","), "a b  c".split.inspect, "abc".chars.inspect, "  pad ".strip + "!"
name = "Ruby"
puts "Hello #{name}! #{1 + 2} #{[1, 2].map { |v| v * 10 }}"
if x > 5 && y < 5
  puts "both"
elsif x > 5
  puts "x"
else
  puts "none"
end
puts(x > 100 ? "big" : "small")
puts "unless" unless x == 3
i = 0
while i < 3
  print i, " "
  i += 1
end
puts
until i == 0
  i -= 1
end
puts i
for k in 1..3 do print k end
puts
case 5
when 1..3 then puts "low"
when 4..6 then puts "mid"
else puts "high"
end
case "hello"
when /^h/ then puts "starts with h"
end
def greet(name, greeting = "Hi", *rest, punct: "!", **opts, &blk)
  s = "#{greeting}, #{name}#{punct}"
  s += " #{rest.inspect}" unless rest.empty?
  s += " #{opts.keys.inspect}" unless opts.empty?
  s = blk.call(s) if blk
  s
end
puts greet("Bob"), greet("Ann", "Hello", 1, 2, punct: "?", extra: true)
puts greet("Zed") { |t| t.upcase }
def fact(n) = n <= 1 ? 1 : n * fact(n - 1)
puts fact(20), fact(30)
a, b, *c = [1, 2, 3, 4]
p a, b, c
a, b = b, a
p [a, b]
h = {one: 1, "two" => 2, 3 => [3]}
p h, h[:one], h["two"], h.fetch(3), h.size, h.key?(:one)
p :sym, nil, true, 1.5, 1..4, "q\"uote\n"
p 1.0, 100.0, 1e100, 1.5e-7, 123456789.123456789, -0.0, 2.0**70
