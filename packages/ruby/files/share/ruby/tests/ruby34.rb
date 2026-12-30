# Ruby 3.4 behaviour: `it`, new Hash#inspect, quoted error messages, backtrace labels
p [1, 2, 3].map { it * 10 }
p({name: "exs", "key" => 1, nil => [it = 5]})
p({"my key": 1, a?: 2})
class Greeter
  def hello(name) = raise(ArgumentError, "bad name: #{name}")
end
begin
  Greeter.new.hello("x")
rescue => e
  puts e.message
  puts e.backtrace.first
end
begin
  nil.length
rescue NoMethodError => e
  puts e.message
end
h = Hash.new { |hash, key| hash[key] = key.to_s * 2 }
p h[:ab], h
puts format("%.3e|%10.4f|%-6d|%s", 12345.6789, Math::PI, 42, [1, :b])
def kw(a:, b: 2, **rest) = [a, b, rest]
p kw(a: 1), kw(a: 1, b: 3, c: 4)
begin
  kw(b: 1)
rescue ArgumentError => e
  puts e.message
end
Greeter.new.hello("final")
