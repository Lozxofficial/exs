# small complete programs
def sieve(n)
  is = Array.new(n + 1, true)
  is[0] = is[1] = false
  (2..Math.sqrt(n)).each { |i| (i * i).step(n, i) { |j| is[j] = false } if is[i] }
  is.each_index.select { |i| is[i] }
end
p sieve(50)

def qsort(a)
  return a if a.size <= 1
  pivot, *rest = a
  left, right = rest.partition { |x| x < pivot }
  qsort(left) + [pivot] + qsort(right)
end
p qsort([5, 3, 8, 1, 9, 2, 7])

memo = Hash.new { |h, n| h[n] = n < 2 ? n : h[n - 1] + h[n - 2] }
p memo[90]

class Matrix2
  attr_reader :rows
  def initialize(rows) = @rows = rows
  def *(o) = Matrix2.new(rows.map { |r| o.rows.transpose.map { |c| r.zip(c).sum { |a, b| a * b } } })
  def to_s = rows.map { |r| r.join(" ") }.join("\n")
end
m = Matrix2.new([[1, 2], [3, 4]])
puts m * m

class Account
  class InsufficientFunds < StandardError; end
  attr_reader :balance, :history
  def initialize(owner, balance = 0)
    @owner, @balance, @history = owner, balance, []
  end
  def deposit(amt)
    raise ArgumentError, "amount must be positive" unless amt.positive?
    @balance += amt
    @history << [:deposit, amt]
    self
  end
  def withdraw(amt)
    raise InsufficientFunds, "#{@owner} has only #{@balance}" if amt > @balance
    @balance -= amt
    @history << [:withdraw, amt]
    self
  end
  def to_s = format("%-6s %8.2f", @owner, @balance)
end
acct = Account.new("Ada", 100).deposit(50).withdraw(30)
puts acct
begin
  acct.withdraw(1000)
rescue Account::InsufficientFunds => e
  puts "Error: #{e.message}"
end
p acct.history.map(&:first).tally

text = "the cat and the hat and the bat sat on the mat"
counts = text.split.each_with_object(Hash.new(0)) { |w, h| h[w] += 1 }
counts.sort_by { |w, c| [-c, w] }.first(3).each { |w, c| puts "#{w.ljust(5)} #{'*' * c}" }

def bsearch(a, t)
  lo, hi = 0, a.size - 1
  while lo <= hi
    mid = (lo + hi) / 2
    case a[mid] <=> t
    when 0 then return mid
    when -1 then lo = mid + 1
    else hi = mid - 1
    end
  end
  nil
end
p bsearch([1, 3, 5, 7, 9, 11], 7), bsearch([1, 3], 4)

def hanoi(n, from, to, via, moves = [])
  return moves if n == 0
  hanoi(n - 1, from, via, to, moves)
  moves << "#{from}->#{to}"
  hanoi(n - 1, via, to, from, moves)
end
p hanoi(3, "A", "C", "B")

table = [["Name", "Qty", "Price"], ["apple", 3, 1.5], ["banana", 12, 0.25]]
widths = table.transpose.map { |col| col.map(&:to_s).map(&:size).max }
table.each { |row| puts row.each_with_index.map { |c, i| c.to_s.ljust(widths[i]) }.join(" | ") }

Node = Struct.new(:value, :left, :right)
def insert(node, v)
  return Node.new(v) unless node
  v < node.value ? node.left = insert(node.left, v) : node.right = insert(node.right, v)
  node
end
def inorder(n, &b)
  return unless n
  inorder(n.left, &b)
  b.call(n.value)
  inorder(n.right, &b)
end
root = nil
[50, 30, 70, 20, 40, 60, 80].each { |v| root = insert(root, v) }
out = []
inorder(root) { |v| out << v }
p out

module Shape
  def describe = "#{self.class.name.downcase} with area #{area.round(2)}"
end
class Circle
  include Shape
  def initialize(r) = @r = r
  def area = Math::PI * @r**2
end
class Rect
  include Shape
  def initialize(w, h) = (@w, @h = w, h)
  def area = @w * @h
end
[Circle.new(1), Rect.new(2, 3)].each { puts _1.describe }
p [Circle.new(2), Rect.new(1, 1)].sum(&:area).round(3)

roman = {1000 => "M", 900 => "CM", 500 => "D", 400 => "CD", 100 => "C", 90 => "XC",
         50 => "L", 40 => "XL", 10 => "X", 9 => "IX", 5 => "V", 4 => "IV", 1 => "I"}
to_roman = ->(n) { roman.reduce(+"") { |s, (v, r)| s << r * (n / v) ; n %= v; s } }
p [1994, 2026, 3999].map(&to_roman)
p (1..15).map { |i| i % 15 == 0 ? "FizzBuzz" : i % 3 == 0 ? "Fizz" : i % 5 == 0 ? "Buzz" : i }.join(" ")
words = %w[listen silent enlist google elgoog cat act tac]
p words.group_by { _1.chars.sort.join }.values.select { _1.size > 1 }
p "Hello World".each_char.select { "aeiou".include?(_1.downcase) }.size, "racecar".then { _1 == _1.reverse }
p 100.digits.reverse, 1234.to_s.chars.map(&:to_i).sum, 2**10, 10.downto(7).to_a, 1.upto(4).map { _1 ** 2 }
p (1..4).each_with_object([]) { |i, a| a.unshift(i) }, [1, 2, 3, 4, 5].each_cons(2).map { |a, b| b - a }
