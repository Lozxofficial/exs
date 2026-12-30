# error messages and edge cases
def try
  yield
rescue Exception => e
  puts "#{e.class}: #{e.message}"
end
try { nil.upcase }
try { 1 + nil }
try { 1 / 0 }
try { Integer("abc") }
try { [1, 2].fetch(10) }
try { {a: 1}.fetch(:b) }
try { undefined_thing }
try { Object.new.foo(1) }
try { "x".frozen_thing }
try { raise "plain" }
try { raise ArgumentError }
try { def m(a, b) = a; m(1) }
try { ->(x) {}.call }
try { "abc".freeze << "d" }
try { FOO_BAR }
try { [3, "a"].sort }
try { :sym + 1 }
try { Float("1.5x") }
try { throw :nope }
try { loop { raise StopIteration }; puts "loop done" }
try { x = 5; x.() }
try { raise TypeError.new("custom type") }
try { [1, 2, 3].first(-1) }
try { exit 3 }
class Foo
  def method_missing(name, *args)
    return "ghost #{name}(#{args.join(',')})" if name.to_s.start_with?("ghost")
    super
  end
  def respond_to_missing?(n, p = false) = n.to_s.start_with?("ghost") || super
end
f = Foo.new
puts f.ghost_walk(1, 2), f.respond_to?(:ghost_x), f.respond_to?(:other)
try { f.other }
def deep(n) = n == 0 ? 0 : 1 + deep(n - 1)
puts deep(5000)
def inf(n) = inf(n + 1)
try { inf(0) }
e = RuntimeError.new("boom")
p e, e.message
begin
  begin
    raise "inner"
  rescue => e
    raise ArgumentError, "outer"
  end
rescue => e
  puts "#{e.message} caused by #{e.cause.message}"
end
x = begin
  Integer("42")
rescue
  0
end
p x
def ensure_order
  yield
ensure
  puts "cleanup"
end
p(ensure_order { 7 })
r = [1, 2, 3].each do |v|
  break v * 100 if v == 2
end
p r
p (1..3).map { |v| next 0 if v == 2; v }
p [1, 2, 3].frozen?, "lit".frozen?, :a.frozen?, 1.frozen?, nil.to_a, nil.to_s, nil.inspect
p defined?(foo), defined?(puts), defined?(String), defined?(@x), defined?(x)
p 10.divmod(3), -7.divmod(2), 7.0.floor, -7.5.round, 2.5.round, 3.5.round
