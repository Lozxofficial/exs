# strings, regexps, hashes, structs, sets, pattern matching, enumerators
text = <<~EOS
  The quick brown fox
  jumps over the lazy dog.
  Ruby 3.4 on exs!
EOS
puts text.lines.size, text.split.size, text.scan(/\b\w{5}\b/).inspect
words = text.downcase.scan(/[a-z]+/)
freq = words.tally.sort_by { |w, c| [-c, w] }.first(3)
p freq
puts text.gsub(/o/) { |m| m.upcase }.lines.first
puts text.sub(/(\w+) (\w+)/, '\2 \1').lines.first
if (m = text.match(/(?<lang>Ruby) (?<ver>[\d.]+)/))
  puts m[:lang], m["ver"], m.pre_match.size, m.begin(0)
end
puts "2026-12-30" =~ /(\d+)-(\d+)-(\d+)/, $1, $2.to_i + $3.to_i, $~[0]
p "a1b22c333".scan(/[a-z]\d+/), "a-b_c d".tr("-_", "  ").split, "hello world".capitalize, "snake_case_word".split("_").map(&:capitalize).join
p "x".ord, 97.chr, "%s and %p" % ["str", "str"], "abc".succ, "az".succ, "zz".succ, "a".ljust(3, ".") + "|", "7".rjust(3, "0")
p "hello"[1..3], "hello".each_char.to_a.last(2), "héllo wörld".length, "héllo".upcase, "日本語".reverse, "ab\tc".inspect
p "CamelCaseString".gsub(/([A-Z])/) { "_" + $1.downcase }.sub(/^_/, ""), "a,b;c".split(/[,;]/), "aaa".squeeze, "hello world".delete("l")
p "%-8s|%8.3f|%+d|%e" % ["left", 3.14159, 5, 12345.678], format("%03d", 7), "abc" <=> "abd", "b" * 3
h = Hash.new(0)
"mississippi".each_char { |ch| h[ch] += 1 }
p h, h.max_by { |_, v| v }, h.sort_by { |k, v| [-v, k] }.to_h, h.select { |_, v| v > 1 }.keys, h.sum { |_, v| v }
nested = Hash.new { |hash, k| hash[k] = [] }
%w[apple avocado banana blueberry cherry].each { |f| nested[f[0]] << f }
p nested, nested.transform_values(&:size), nested.to_a.flatten.size, nested.any? { |k, v| v.size > 2 }
h2 = {b: 2, a: 1}
p h2.merge({c: 3}) { |k, a, b| a + b }, h2.min_by { |k, v| v }, h2.to_a.transpose, h2.invert, h2.find { |k, v| v == 2 }
p h2.each_with_object({}) { |(k, v), acc| acc[v] = k }, h2.reduce(0) { |s, (k, v)| s + v }, h2.dig(:a), {a: {b: {c: 42}}}.dig(:a, :b, :c)
Point = Struct.new(:x, :y) do
  def dist = Math.sqrt(x**2 + y**2)
end
pt = Point.new(3, 4)
p pt, pt.dist, pt.to_a, pt == Point.new(3, 4), pt.x
pt.x = 6
p pt.to_h
Coord = Data.define(:lat, :lng)
c = Coord.new(lat: 1.5, lng: 2)
p c, c.with(lng: 3), c.lat
require "set"
s = Set.new([1, 2, 3])
s << 2 << 4
p s.size, s.include?(4), (s & Set[2, 3, 9]).to_a, (s | [7]).size, s.subset?(Set[1, 2, 3, 4, 5]), s.map { _1 * 2 }.sort
def describe(x)
  case x
  in Integer => n if n > 100 then "big int #{n}"
  in Integer | Float => n then "number #{n}"
  in String => s then "string #{s}"
  in [] then "empty array"
  in [first, *rest] then "array starting #{first} (+#{rest.size})"
  in {name: String => name, age: Integer => age} then "person #{name} #{age}"
  in {type: :circle, r:} then "circle r=#{r}"
  in nil then "nil"
  else "other"
  end
end
[150, 3, 2.5, "hi", [], [1, 2, 3], {name: "Al", age: 30}, {type: :circle, r: 2}, nil, :sym].each { puts describe(_1) }
config = {db: {user: "admin", port: 5432}}
config => {db: {user:, port:}}
puts user, port
p((1 in Integer), (([1, [2, 3]] in [_, [_, x]]) && x))
e = [1, 2, 3].each
p e.next, e.next, e.next
begin
  e.next
rescue StopIteration
  puts "stop"
end
fib = Enumerator.new do |y|
  a, b = 0, 1
  loop do
    y << a
    a, b = b, a + b
  end
end
p fib.take(10), fib.lazy.select(&:even?).first(5), fib.each_with_index.first(2)
p [4, 5].each_with_index.to_a, %w[a b c].each.with_index(1).map { |ch, i| "#{i}:#{ch}" }, [1, 2, 3].map.with_index { |v, i| v * i }
p (1..10).step(3).to_a, 1.step(10, 4).to_a, (1..3).flat_map { [_1] * _1 }, (1..6).each_slice(2).map(&:sum), (1..4).each_cons(2).to_a
p [3, 1, 2].sort { |a, b| b <=> a }, %w[pear fig apple].sort_by(&:size), [1, 2, 3, 4].sum / 4.0, [0.1] * 3, [0.1, 0.2, 0.3].sum
p [1, [2, [3, [4]]]].flatten, [1, [2, [3, [4]]]].flatten(1), [1, 2, 2, 3, 3, 3].uniq, [nil, 1, false, 2].compact, [1, 2, 3].combination(2).to_a
p [1, 2, 3].permutation.count, [1, 2] + [3], [1, 2, 3] - [2], [1, 2] * 2, [[1, 2], [3, 4]].to_h, [5, 3, 9].minmax, (1..5).reduce(:*)
p [1, 2, 3, 4, 5].partition(&:odd?), %w[a b c d].each_slice(2).to_h, [1, 2, 3].cycle.first(7), [3, 5, 2].max(2), (1..20).find { _1 % 7 == 0 }
