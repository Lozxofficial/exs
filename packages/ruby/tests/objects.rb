# classes, modules, inheritance, mixins, exceptions, blocks
module Greeter
  def greet = "Hi, I'm #{name}"
end

class Animal
  include Comparable
  include Greeter
  attr_reader :name, :age
  @@count = 0
  SOUND = "..."

  def initialize(name, age)
    @name = name
    @age = age
    @@count += 1
  end

  def self.count = @@count
  def <=>(other) = age <=> other.age
  def speak = "#{name} says #{self.class::SOUND}"
  def to_s = "#{self.class.name}(#{name}, #{age})"
  def inspect = "#<#{self.class} #{name}>"
end

class Dog < Animal
  SOUND = "Woof"
  def initialize(name, age, breed)
    super(name, age)
    @breed = breed
  end
  def speak = super + "!"
end

class Cat < Animal
  SOUND = "Meow"
  protected def secret = 42
  def peek(o) = o.secret
end

d = Dog.new("Rex", 3, "lab")
c = Cat.new("Tom", 5)
puts d.speak, c.speak, d.greet, d, Animal.count
puts d < c, [c, d].min.name, d.clamp(d, c).name, d.is_a?(Animal), Dog.ancestors.take(4).inspect
puts c.peek(c)
begin
  c.secret
rescue NoMethodError => e
  puts "error: #{e.message}"
end
p d
puts d.respond_to?(:speak), Dog.superclass, Dog.instance_methods(false).sort.inspect
puts d.instance_variables.inspect, d.instance_variable_get(:@breed)

class Stack
  include Enumerable
  def initialize(*items) = @items = items
  def push(x)
    @items.push(x)
    self
  end
  def each(&) = @items.each(&)
end
s = Stack.new(3, 1, 2).push(5)
p s.sort, s.map { _1 * 2 }, s.select(&:odd?), s.include?(5), s.min_by { -_1 }, s.sum, s.each_slice(2).to_a
p s.inject(:+), s.reduce(10) { |a, b| a + b }, s.sort_by { |x| -x }, s.group_by(&:odd?), s.partition(&:even?)
p s.each_with_index.map { |x, i| x * i }, s.zip([9, 8, 7, 6]), s.first, s.first(2), s.to_a.tally, s.minmax

class MyError < StandardError
  def initialize(msg = "custom failure") = super
end

def risky(n)
  raise ArgumentError, "negative" if n < 0
  raise MyError if n == 0
  Integer("x#{n}")
rescue ArgumentError => e
  "rescued #{e.class}: #{e.message}"
else
  "no error"
ensure
  puts "ensure #{n}"
end
p risky(-1)
begin
  risky(0)
rescue => e
  p e, e.message, e.class.ancestors.include?(StandardError)
end
p risky(1)
def retry_it
  tries = 0
  begin
    tries += 1
    raise "fail" if tries < 3
    "ok after #{tries}"
  rescue
    retry
  end
end
p retry_it
x = catch(:done) do
  10.times { |i| throw :done, i * 100 if i == 4 }
  :never
end
p x
add = ->(a, b) { a + b }
sq = proc { |v| v * v }
p add.(1, 2), add[3, 4], sq.call(5), add.curry[1][2], (sq >> ->(v) { v + 1 }).call(3), add.arity, sq.lambda?
counter = 0
inc = proc { counter += 1 }
3.times(&inc)
p counter
def yielder
  yield 1, 2
  yield [3, 4]
end
yielder { |a, b| p [a, b] }
p [[1, [2, 3]]].map { |a, (b, c)| a + b + c }
def m_ret = [1, 2, 3].each { |v| return v * 10 if v == 2 }
p m_ret
p [1, 2, 3].each_with_object([]) { |v, acc| acc << v * 3 }
o = Object.new
def o.hi = "singleton hi"
p o.hi, o.singleton_methods
p 5.then { _1 + 1 }, [3, 1, 2].sort!.reverse, (1..Float::INFINITY).lazy.map { _1 * 2 }.select { _1 % 3 == 0 }.first(3)
