# exs-ruby prelude: the parts of the core library written in Ruby.
# Loaded before every program. Iteration lives here so blocks run in the VM.

module Kernel
  def loop
    return enum_for(:loop) unless block_given?
    begin
      while true
        yield
      end
    rescue StopIteration => e
      e.result
    end
  end

  def tap
    yield self
    self
  end

  def then
    return enum_for(:then) unless block_given?
    yield self
  end
  alias yield_self then

  def instance_variables_hash
    h = {}
    instance_variables.each { |v| h[v] = instance_variable_get(v) }
    h
  end
  private :instance_variables_hash

  def display(port = $stdout)
    port.write(to_s)
    nil
  end
end

module Comparable
  def ==(other)
    return true if equal?(other)
    c = (self <=> other)
    c == 0
  end

  def >(other)
    c = (self <=> other)
    raise ArgumentError, "comparison of #{self.class} with #{other.inspect} failed" if c.nil?
    c > 0
  end

  def >=(other)
    c = (self <=> other)
    raise ArgumentError, "comparison of #{self.class} with #{other.inspect} failed" if c.nil?
    c >= 0
  end

  def <(other)
    c = (self <=> other)
    raise ArgumentError, "comparison of #{self.class} with #{other.inspect} failed" if c.nil?
    c < 0
  end

  def <=(other)
    c = (self <=> other)
    raise ArgumentError, "comparison of #{self.class} with #{other.inspect} failed" if c.nil?
    c <= 0
  end

  def between?(min, max)
    self >= min && self <= max
  end

  def clamp(min, max = nil)
    if max.nil? && min.is_a?(Range)
      max = min.end
      min = min.begin
    end
    raise ArgumentError, "min argument must be less than or equal to max argument" if !min.nil? && !max.nil? && (min <=> max) > 0
    return min if !min.nil? && (self <=> min) < 0
    return max if !max.nil? && (self <=> max) > 0
    self
  end
end

class Integer
  include Comparable
end

class Float
  include Comparable
end

class String
  include Comparable
end

module Enumerable
  def __enum_to_a
    a = []
    each { |*x| a << (x.size <= 1 ? x[0] : x) }
    a
  end

  def to_a(*args)
    a = []
    each(*args) { |*x| a << (x.size <= 1 ? x[0] : x) }
    a
  end
  alias entries to_a

  def __enum_first(n)
    a = []
    return a if n <= 0
    each do |*x|
      a << (x.size <= 1 ? x[0] : x)
      break if a.size >= n
    end
    a
  end

  def first(n = nil)
    return __enum_first(n) if n
    each { |*x| return(x.size <= 1 ? x[0] : x) }
    nil
  end

  def map
    return enum_for(:map) unless block_given?
    a = []
    each { |*x| a << yield(*x) }
    a
  end
  alias collect map

  def flat_map
    return enum_for(:flat_map) unless block_given?
    a = []
    each do |*x|
      r = yield(*x)
      if r.is_a?(Array)
        a.concat(r)
      else
        a << r
      end
    end
    a
  end
  alias collect_concat flat_map

  def select
    return enum_for(:select) unless block_given?
    a = []
    each do |*x|
      v = x.size <= 1 ? x[0] : x
      a << v if yield(*x)
    end
    a
  end
  alias filter select

  def filter_map
    return enum_for(:filter_map) unless block_given?
    a = []
    each do |*x|
      r = yield(*x)
      a << r if r
    end
    a
  end

  def reject
    return enum_for(:reject) unless block_given?
    a = []
    each do |*x|
      v = x.size <= 1 ? x[0] : x
      a << v unless yield(*x)
    end
    a
  end

  def partition
    return enum_for(:partition) unless block_given?
    t = []
    f = []
    each do |*x|
      v = x.size <= 1 ? x[0] : x
      if yield(*x)
        t << v
      else
        f << v
      end
    end
    [t, f]
  end

  def find(ifnone = nil)
    return enum_for(:find) unless block_given?
    each do |*x|
      v = x.size <= 1 ? x[0] : x
      return v if yield(*x)
    end
    ifnone ? ifnone.call : nil
  end
  alias detect find

  def find_index(*args)
    i = 0
    if args.size > 0
      each do |*x|
        return i if (x.size <= 1 ? x[0] : x) == args[0]
        i += 1
      end
    else
      return enum_for(:find_index) unless block_given?
      each do |*x|
        return i if yield(*x)
        i += 1
      end
    end
    nil
  end

  def find_all(&b)
    select(&b)
  end

  def each_with_index(*args)
    return enum_for(:each_with_index) unless block_given?
    i = -1
    each(*args) do |*x|
      i += 1
      yield((x.size <= 1 ? x[0] : x), i)
    end
    self
  end

  def each_with_object(memo)
    return enum_for(:each_with_object, memo) unless block_given?
    each { |*x| yield((x.size <= 1 ? x[0] : x), memo) }
    memo
  end

  def each_entry
    each { |*x| yield(x.size <= 1 ? x[0] : x) }
    self
  end

  def inject(*args)
    op = nil
    acc = nil
    first = true
    if args.size == 2
      acc = args[0]
      op = args[1]
      first = false
    elsif args.size == 1 && !block_given?
      op = args[0]
    elsif args.size == 1
      acc = args[0]
      first = false
    end
    each do |*x|
      v = x.size <= 1 ? x[0] : x
      if first
        acc = v
        first = false
      elsif op
        acc = acc.__send__(op, v)
      else
        acc = yield(acc, v)
      end
    end
    acc
  end
  alias reduce inject

  def sum(init = 0)
    acc = init
    comp = 0.0
    floats = false
    each do |*x|
      v = x.size <= 1 ? x[0] : x
      v = yield(*x) if block_given?
      if floats || (v.is_a?(Float) && (acc.is_a?(Float) || acc.is_a?(Integer)))
        unless floats
          floats = true
          acc = acc.to_f
        end
        if v.is_a?(Numeric)
          t = acc + v
          if acc.abs >= v.abs
            comp += (acc - t) + v
          else
            comp += (v - t) + acc
          end
          acc = t
        else
          acc = (acc + comp) + v
          comp = 0.0
          floats = false
        end
      else
        acc += v
      end
    end
    floats ? acc + comp : acc
  end

  def count(*args)
    n = 0
    if args.size > 0
      each { |*x| n += 1 if (x.size <= 1 ? x[0] : x) == args[0] }
    elsif block_given?
      each { |*x| n += 1 if yield(*x) }
    else
      each { |*x| n += 1 }
    end
    n
  end

  def include?(obj)
    each { |*x| return true if (x.size <= 1 ? x[0] : x) == obj }
    false
  end
  alias member? include?

  def all?(*pat)
    if pat.size > 0
      each { |*x| return false unless pat[0] === (x.size <= 1 ? x[0] : x) }
    elsif block_given?
      each { |*x| return false unless yield(*x) }
    else
      each { |*x| return false unless (x.size <= 1 ? x[0] : x) }
    end
    true
  end

  def any?(*pat)
    if pat.size > 0
      each { |*x| return true if pat[0] === (x.size <= 1 ? x[0] : x) }
    elsif block_given?
      each { |*x| return true if yield(*x) }
    else
      each { |*x| return true if (x.size <= 1 ? x[0] : x) }
    end
    false
  end

  def none?(*pat, &b)
    !any?(*pat, &b)
  end

  def one?(*pat)
    n = 0
    if pat.size > 0
      each { |*x| n += 1 if pat[0] === (x.size <= 1 ? x[0] : x) }
    elsif block_given?
      each { |*x| n += 1 if yield(*x) }
    else
      each { |*x| n += 1 if (x.size <= 1 ? x[0] : x) }
    end
    n == 1
  end

  def min(n = nil, &b)
    return to_a.sort(&b).first(n) if n
    m = nil
    first = true
    each do |*x|
      v = x.size <= 1 ? x[0] : x
      if first
        m = v
        first = false
      elsif b ? b.call(v, m) < 0 : (v <=> m).nil? ? raise(ArgumentError, "comparison of #{v.class} with #{m.inspect} failed") : (v <=> m) < 0
        m = v
      end
    end
    m
  end

  def max(n = nil, &b)
    return to_a.sort(&b).reverse.first(n) if n
    m = nil
    first = true
    each do |*x|
      v = x.size <= 1 ? x[0] : x
      if first
        m = v
        first = false
      elsif b ? b.call(v, m) > 0 : (v <=> m).nil? ? raise(ArgumentError, "comparison of #{v.class} with #{m.inspect} failed") : (v <=> m) > 0
        m = v
      end
    end
    m
  end

  def minmax(&b)
    [min(&b), max(&b)]
  end

  def min_by(n = nil)
    return enum_for(:min_by) unless block_given?
    return sort_by { |x| yield(x) }.first(n) if n
    m = nil
    mk = nil
    first = true
    each do |*x|
      v = x.size <= 1 ? x[0] : x
      k = yield(*x)
      if first || (k <=> mk) < 0
        m = v
        mk = k
        first = false
      end
    end
    m
  end

  def max_by(n = nil)
    return enum_for(:max_by) unless block_given?
    return sort_by { |x| yield(x) }.reverse.first(n) if n
    m = nil
    mk = nil
    first = true
    each do |*x|
      v = x.size <= 1 ? x[0] : x
      k = yield(*x)
      if first || (k <=> mk) > 0
        m = v
        mk = k
        first = false
      end
    end
    m
  end

  def minmax_by(&b)
    [min_by(&b), max_by(&b)]
  end

  def sort(&b)
    to_a.sort(&b)
  end

  def sort_by
    return enum_for(:sort_by) unless block_given?
    pairs = []
    each do |*x|
      v = x.size <= 1 ? x[0] : x
      pairs << [yield(*x), v]
    end
    pairs.sort! { |a, b| a[0] <=> b[0] }
    pairs.map! { |p| p[1] }
    pairs
  end

  def group_by
    return enum_for(:group_by) unless block_given?
    h = {}
    each do |*x|
      v = x.size <= 1 ? x[0] : x
      k = yield(*x)
      (h[k] ||= []) << v
    end
    h
  end

  def chunk_while
    a = []
    cur = nil
    prev = nil
    each do |*x|
      v = x.size <= 1 ? x[0] : x
      if cur.nil?
        cur = [v]
      elsif yield(prev, v)
        cur << v
      else
        a << cur
        cur = [v]
      end
      prev = v
    end
    a << cur if cur
    a.each
  end

  def slice_when
    chunk_while { |a, b| !yield(a, b) }
  end

  def chunk
    return enum_for(:chunk) unless block_given?
    a = []
    each do |*x|
      v = x.size <= 1 ? x[0] : x
      k = yield(v)
      next if k.nil? || k == :_separator
      if k == :_alone || a.empty? || a[-1][0] != k
        a << [k, [v]]
      else
        a[-1][1] << v
      end
    end
    a.each
  end

  def each_slice(n)
    raise ArgumentError, "invalid slice size" if n <= 0
    return enum_for(:each_slice, n) unless block_given?
    cur = []
    each do |*x|
      cur << (x.size <= 1 ? x[0] : x)
      if cur.size == n
        yield cur
        cur = []
      end
    end
    yield cur unless cur.empty?
    self
  end

  def each_cons(n)
    raise ArgumentError, "invalid size" if n <= 0
    return enum_for(:each_cons, n) unless block_given?
    cur = []
    each do |*x|
      cur << (x.size <= 1 ? x[0] : x)
      cur.shift if cur.size > n
      yield cur.dup if cur.size == n
    end
    self
  end

  def zip(*others)
    others = others.map(&:to_a)
    i = -1
    r = map do |*x|
      i += 1
      [x.size <= 1 ? x[0] : x] + others.map { |o| o[i] }
    end
    if block_given?
      r.each { |t| yield t }
      return nil
    end
    r
  end

  def take(n)
    __enum_first(n)
  end

  def take_while
    return enum_for(:take_while) unless block_given?
    a = []
    each do |*x|
      break unless yield(*x)
      a << (x.size <= 1 ? x[0] : x)
    end
    a
  end

  def drop(n)
    raise ArgumentError, "attempt to drop negative size" if n < 0
    a = []
    i = 0
    each do |*x|
      a << (x.size <= 1 ? x[0] : x) if i >= n
      i += 1
    end
    a
  end

  def drop_while
    return enum_for(:drop_while) unless block_given?
    a = []
    dropping = true
    each do |*x|
      dropping = false if dropping && !yield(*x)
      a << (x.size <= 1 ? x[0] : x) unless dropping
    end
    a
  end

  def tally
    h = {}
    each do |*x|
      v = x.size <= 1 ? x[0] : x
      h[v] = (h[v] || 0) + 1
    end
    h
  end

  def uniq(&b)
    to_a.uniq(&b)
  end

  def to_h(&b)
    h = {}
    each do |*x|
      v = x.size <= 1 ? x[0] : x
      v = b.call(v) if b
      raise TypeError, "wrong element type #{v.class} (expected array)" unless v.is_a?(Array)
      raise ArgumentError, "element has wrong array length (expected 2, was #{v.size})" unless v.size == 2
      h[v[0]] = v[1]
    end
    h
  end

  def to_set
    Set.new(self)
  end

  def reverse_each(&b)
    return enum_for(:reverse_each) unless b
    to_a.reverse_each(&b)
    self
  end

  def cycle(n = nil, &b)
    return enum_for(:cycle, n) unless b
    a = to_a
    return nil if a.empty?
    if n
      n.times { a.each(&b) }
    else
      loop { a.each(&b) }
    end
    nil
  end

  def compact
    to_a.compact
  end

  def sum_of(&b)
    sum(&b)
  end

  def lazy
    Enumerator::Lazy.new(self)
  end

  def each_index_pairs
    each_with_index.to_a
  end
  private :each_index_pairs
end

class Array
  def each
    return enum_for(:each) unless block_given?
    i = 0
    while i < size
      yield self[i]
      i += 1
    end
    self
  end

  def each_index
    return enum_for(:each_index) unless block_given?
    i = 0
    while i < size
      yield i
      i += 1
    end
    self
  end

  def each_with_index
    return enum_for(:each_with_index) unless block_given?
    i = 0
    while i < size
      yield self[i], i
      i += 1
    end
    self
  end

  def reverse_each
    return enum_for(:reverse_each) unless block_given?
    i = size - 1
    while i >= 0
      yield self[i]
      i -= 1
      i = size - 1 if i >= size
    end
    self
  end

  def map
    return enum_for(:map) unless block_given?
    a = []
    i = 0
    while i < size
      a << yield(self[i])
      i += 1
    end
    a
  end
  alias collect map

  def map!
    return enum_for(:map!) unless block_given?
    i = 0
    while i < size
      self[i] = yield(self[i])
      i += 1
    end
    self
  end
  alias collect! map!

  def select
    return enum_for(:select) unless block_given?
    a = []
    i = 0
    while i < size
      v = self[i]
      a << v if yield(v)
      i += 1
    end
    a
  end
  alias filter select

  def reject
    return enum_for(:reject) unless block_given?
    a = []
    i = 0
    while i < size
      v = self[i]
      a << v unless yield(v)
      i += 1
    end
    a
  end

  def select!
    return enum_for(:select!) unless block_given?
    n = size
    keep = select { |v| yield v }
    replace(keep)
    n == size ? nil : self
  end
  alias filter! select!

  def keep_if(&b)
    select!(&b)
    self
  end

  def reject!
    return enum_for(:reject!) unless block_given?
    n = size
    keep = reject { |v| yield v }
    replace(keep)
    n == size ? nil : self
  end

  def delete_if(&b)
    reject!(&b)
    self
  end

  def sort_by!(&b)
    replace(sort_by(&b))
  end

  def sum(init = 0, &b)
    if !b && init == 0
      all_int = true
      i = 0
      while i < size
        unless self[i].is_a?(Integer)
          all_int = false
          break
        end
        i += 1
      end
      if all_int
        s = 0
        i = 0
        while i < size
          s += self[i]
          i += 1
        end
        return s
      end
    end
    super
  end

  def count(*args, &b)
    return size if args.empty? && !b
    super
  end

  def first_n(n)
    first(n)
  end
  private :first_n

  def take(n)
    raise ArgumentError, "attempt to take negative size" if n < 0
    first(n)
  end

  def drop(n)
    raise ArgumentError, "attempt to drop negative size" if n < 0
    self[n..] || []
  end

  def min(n = nil, &b)
    return super if n || b
    return nil if empty?
    m = self[0]
    i = 1
    while i < size
      v = self[i]
      c = v <=> m
      raise ArgumentError, "comparison of #{v.class} with #{m.inspect} failed" if c.nil?
      m = v if c < 0
      i += 1
    end
    m
  end

  def max(n = nil, &b)
    return super if n || b
    return nil if empty?
    m = self[0]
    i = 1
    while i < size
      v = self[i]
      c = v <=> m
      raise ArgumentError, "comparison of #{v.class} with #{m.inspect} failed" if c.nil?
      m = v if c > 0
      i += 1
    end
    m
  end

  def to_h(&b)
    h = {}
    each do |v|
      v = b.call(v) if b
      raise TypeError, "wrong element type #{v.class} (expected array)" unless v.is_a?(Array)
      raise ArgumentError, "wrong array length (expected 2, was #{v.size})" unless v.size == 2
      h[v[0]] = v[1]
    end
    h
  end

  def zip(*others, &b)
    others = others.map(&:to_a)
    r = []
    i = 0
    while i < size
      t = [self[i]]
      others.each { |o| t << o[i] }
      r << t
      i += 1
    end
    if b
      r.each(&b)
      return nil
    end
    r
  end

  def cycle(n = nil, &b)
    return enum_for(:cycle, n) unless b
    return nil if empty?
    if n
      n.times { each(&b) }
    else
      loop { each(&b) }
    end
    nil
  end

  def combination(n)
    return enum_for(:combination, n) unless block_given?
    a = dup
    if n == 0
      yield []
    elsif n > 0 && n <= a.size
      idx = (0...n).to_a
      loop do
        yield idx.map { |i| a[i] }
        j = n - 1
        j -= 1 while j >= 0 && idx[j] == a.size - n + j
        break if j < 0
        idx[j] += 1
        ((j + 1)...n).each { |k| idx[k] = idx[k - 1] + 1 }
      end
    end
    self
  end

  def permutation(n = size)
    return enum_for(:permutation, n) unless block_given?
    a = dup
    if n == 0
      yield []
    elsif n > 0 && n <= a.size
      __perm(a, n, [], Array.new(a.size, false)) { |p| yield p }
    end
    self
  end

  def __perm(a, n, cur, used, &b)
    if cur.size == n
      b.call(cur.dup)
      return
    end
    i = 0
    while i < a.size
      unless used[i]
        used[i] = true
        cur << a[i]
        __perm(a, n, cur, used, &b)
        cur.pop
        used[i] = false
      end
      i += 1
    end
  end
  private :__perm

  def repeated_combination(n, &b)
    return enum_for(:repeated_combination, n) unless b
    __rcomb(0, n, [], &b)
    self
  end

  def __rcomb(start, n, cur, &b)
    return b.call(cur.dup) if cur.size == n
    (start...size).each do |i|
      cur << self[i]
      __rcomb(i, n, cur, &b)
      cur.pop
    end
  end
  private :__rcomb

  def each_slice(n, &b)
    return enum_for(:each_slice, n) unless b
    raise ArgumentError, "invalid slice size" if n <= 0
    i = 0
    while i < size
      b.call(self[i, n])
      i += n
    end
    self
  end

  def bsearch
    return enum_for(:bsearch) unless block_given?
    lo = 0
    hi = size
    found = nil
    while lo < hi
      mid = (lo + hi) / 2
      r = yield self[mid]
      if r == true || (r.is_a?(Numeric) && r == 0)
        return self[mid] if r.is_a?(Numeric)
        found = self[mid]
        hi = mid
      elsif r.nil? || r == false
        lo = mid + 1
      elsif r.is_a?(Numeric) && r < 0
        hi = mid
      else
        lo = mid + 1
      end
    end
    found
  end

  def intersect?(other)
    !(self & other).empty?
  end

  def fetch(i, *default)
    j = i < 0 ? i + size : i
    return self[j] if j >= 0 && j < size
    return yield(i) if block_given?
    return default[0] unless default.empty?
    raise IndexError, "index #{i} outside of array bounds: #{-size}...#{size}"
  end

  def minmax(&b)
    [min(&b), max(&b)]
  end

  def sample_n(n)
    shuffle.first(n)
  end
  private :sample_n

  def deconstruct
    self
  end

  def tally
    h = {}
    each { |v| h[v] = (h[v] || 0) + 1 }
    h
  end

  def sum_floats(init)
    init
  end
  private :sum_floats
end

class Hash
  def each
    return enum_for(:each) unless block_given?
    to_a.each { |pair| yield pair }
    self
  end
  alias each_pair each

  def each_key
    return enum_for(:each_key) unless block_given?
    keys.each { |k| yield k }
    self
  end

  def each_value
    return enum_for(:each_value) unless block_given?
    values.each { |v| yield v }
    self
  end

  def each_with_index
    return enum_for(:each_with_index) unless block_given?
    i = 0
    to_a.each do |pair|
      yield pair, i
      i += 1
    end
    self
  end

  def map
    return enum_for(:map) unless block_given?
    to_a.map { |k, v| yield k, v }
  end
  alias collect map

  def flat_map
    return enum_for(:flat_map) unless block_given?
    a = []
    to_a.each do |k, v|
      r = yield(k, v)
      r.is_a?(Array) ? a.concat(r) : a << r
    end
    a
  end

  def filter_map
    return enum_for(:filter_map) unless block_given?
    a = []
    to_a.each do |k, v|
      r = yield(k, v)
      a << r if r
    end
    a
  end

  def select
    return enum_for(:select) unless block_given?
    h = {}
    to_a.each { |k, v| h[k] = v if yield(k, v) }
    h
  end
  alias filter select

  def reject
    return enum_for(:reject) unless block_given?
    h = {}
    to_a.each { |k, v| h[k] = v unless yield(k, v) }
    h
  end

  def select!
    return enum_for(:select!) unless block_given?
    n = size
    to_a.each { |k, v| delete(k) unless yield(k, v) }
    n == size ? nil : self
  end
  alias filter! select!

  def keep_if(&b)
    select!(&b)
    self
  end

  def reject!
    return enum_for(:reject!) unless block_given?
    n = size
    to_a.each { |k, v| delete(k) if yield(k, v) }
    n == size ? nil : self
  end

  def delete_if(&b)
    reject!(&b)
    self
  end

  def find
    return enum_for(:find) unless block_given?
    to_a.each { |k, v| return [k, v] if yield(k, v) }
    nil
  end
  alias detect find

  def partition
    t = []
    f = []
    to_a.each { |k, v| (yield(k, v) ? t : f) << [k, v] }
    [t, f]
  end

  def any?(*pat)
    return !empty? if pat.empty? && !block_given?
    return to_a.any?(*pat) unless pat.empty?
    to_a.each { |k, v| return true if yield(k, v) }
    false
  end

  def all?(*pat)
    return to_a.all?(*pat) unless pat.empty?
    return true unless block_given?
    to_a.each { |k, v| return false unless yield(k, v) }
    true
  end

  def count(*args)
    return size if args.empty? && !block_given?
    return to_a.count(*args) unless args.empty?
    n = 0
    to_a.each { |k, v| n += 1 if yield(k, v) }
    n
  end

  def sum(init = 0)
    return to_a.sum(init) unless block_given?
    to_a.sum(init) { |k, v| yield k, v }
  end

  def min_by(n = nil, &b)
    return enum_for(:min_by) unless b
    to_a.min_by(n) { |k, v| b.call(k, v) }
  end

  def max_by(n = nil, &b)
    return enum_for(:max_by) unless b
    to_a.max_by(n) { |k, v| b.call(k, v) }
  end

  def sort_by(&b)
    return enum_for(:sort_by) unless b
    to_a.sort_by { |k, v| b.call(k, v) }
  end

  def group_by(&b)
    to_a.group_by { |k, v| b.call(k, v) }
  end

  def each_with_object(memo)
    to_a.each { |pair| yield pair, memo }
    memo
  end

  def transform_values
    return enum_for(:transform_values) unless block_given?
    h = {}
    to_a.each { |k, v| h[k] = yield(v) }
    h
  end

  def transform_values!
    to_a.each { |k, v| self[k] = yield(v) }
    self
  end

  def transform_keys(map = nil)
    h = {}
    to_a.each do |k, v|
      nk = if map && map.key?(k)
             map[k]
           elsif block_given?
             yield(k)
           else
             k
           end
      h[nk] = v
    end
    h
  end

  def transform_keys!(map = nil, &b)
    replace(transform_keys(map, &b))
  end

  def to_h
    return self.__to_h unless block_given?
    h = {}
    to_a.each do |k, v|
      r = yield(k, v)
      h[r[0]] = r[1]
    end
    h
  end

  def filter_map_pairs
    to_a
  end
  private :filter_map_pairs

  def first(n = nil)
    n ? __first(n) : __first
  end

  def sort(&b)
    to_a.sort(&b)
  end

  def min_by_value
    min_by { |_, v| v }
  end
  private :min_by_value

  def sum_values
    values.sum
  end
  private :sum_values

  def compact
    reject { |_, v| v.nil? }
  end

  def compact!
    n = size
    delete_if { |_, v| v.nil? }
    n == size ? nil : self
  end

  def deconstruct_keys(keys)
    self
  end

  def find_all(&b)
    to_a.select { |k, v| b.call(k, v) }
  end

  def uniq
    to_a.uniq
  end

  def zip(*o)
    to_a.zip(*o)
  end

  def reduce(*args, &b)
    to_a.reduce(*args, &b)
  end
  alias inject reduce
end

class Integer
  def times
    return enum_for(:times) unless block_given?
    i = 0
    while i < self
      yield i
      i += 1
    end
    self
  end

  def upto(limit)
    return enum_for(:upto, limit) unless block_given?
    i = self
    while i <= limit
      yield i
      i += 1
    end
    self
  end

  def downto(limit)
    return enum_for(:downto, limit) unless block_given?
    i = self
    while i >= limit
      yield i
      i -= 1
    end
    self
  end

  def pow(e, mod = nil)
    return self**e unless mod
    r = 1
    b = self % mod
    while e > 0
      r = r * b % mod if e.odd?
      b = b * b % mod
      e >>= 1
    end
    r
  end

  def allbits?(m) = (self & m) == m
  def anybits?(m) = (self & m) != 0
  def nobits?(m) = (self & m) == 0
  def to_c = self
  def numerator = self
  def denominator = 1
  def to_r = self
  def rationalize(*) = self
end

class Numeric
  def step(limit = nil, step = 1, by: nil, to: nil)
    step = by if by
    limit = to if to
    return enum_for(:step, limit, step) unless block_given?
    raise ArgumentError, "step can't be 0" if step == 0
    if step.is_a?(Float) || limit.is_a?(Float) || is_a?(Float)
      n = ((limit - self) / step.to_f + 1e-9).floor
      i = 0
      while i <= n
        yield self + i * step
        i += 1
      end
    elsif step > 0
      i = self
      while limit.nil? || i <= limit
        yield i
        i += step
      end
    else
      i = self
      while limit.nil? || i >= limit
        yield i
        i += step
      end
    end
    self
  end

  def integer?
    false
  end

  def clamp(*a)
    super
  end
end

class Range
  def each
    return enum_for(:each) unless block_given?
    b = self.begin
    e = self.end
    if b.is_a?(Integer) && (e.is_a?(Integer) || e.nil?)
      i = b
      if e.nil?
        while true
          yield i
          i += 1
        end
      elsif exclude_end?
        while i < e
          yield i
          i += 1
        end
      else
        while i <= e
          yield i
          i += 1
        end
      end
    elsif b.is_a?(Integer) && e.is_a?(Float)
      i = b
      while exclude_end? ? i < e : i <= e
        yield i
        i += 1
      end
    elsif b.is_a?(String)
      return self if e && b.size > e.size
      i = b
      loop do
        break if e && exclude_end? && i == e
        yield i
        break if e && i == e
        i = i.succ
        break if e && i.size > e.size
      end
    elsif b.nil? || !b.respond_to?(:succ)
      raise TypeError, "can't iterate from #{b.class}"
    else
      i = b
      while e.nil? || (exclude_end? ? (i <=> e) < 0 : (i <=> e) <= 0)
        yield i
        i = i.succ
      end
    end
    self
  end

  def reverse_each(&b)
    return enum_for(:reverse_each) unless b
    if self.begin.is_a?(Integer) && self.end.is_a?(Integer)
      i = exclude_end? ? self.end - 1 : self.end
      while i >= self.begin
        b.call(i)
        i -= 1
      end
      self
    else
      to_a.reverse_each(&b)
      self
    end
  end

  def step(n = 1, &b)
    return enum_for(:step, n) unless b
    if self.begin.is_a?(Numeric)
      if n.is_a?(Float) || self.begin.is_a?(Float)
        e = self.end
        k = 0
        loop do
          v = self.begin + k * n
          break if e && (exclude_end? ? v >= e : v > e)
          b.call(v)
          k += 1
        end
      else
        i = self.begin
        e = self.end
        while e.nil? || (exclude_end? ? i < e : i <= e)
          b.call(i)
          i += n
        end
      end
    else
      each_with_index { |v, i| b.call(v) if i % n == 0 }
    end
    self
  end
  alias % step

  def sum(init = 0, &b)
    if !b && self.begin.is_a?(Integer) && self.end.is_a?(Integer)
      last = exclude_end? ? self.end - 1 : self.end
      return init if last < self.begin
      return init + (self.begin + last) * (last - self.begin + 1) / 2
    end
    super
  end

  def count(*a, &b)
    return size if a.empty? && !b && self.begin.is_a?(Integer)
    super
  end

  def min(*a, &b)
    return super if !a.empty? || b || !self.begin.is_a?(Numeric)
    c = self.begin <=> self.end
    return nil if c && (c > 0 || (c == 0 && exclude_end?))
    self.begin
  end

  def max(*a, &b)
    return super if !a.empty? || b || !self.end.is_a?(Numeric)
    raise TypeError, "cannot exclude non Integer end value" if exclude_end? && !self.end.is_a?(Integer)
    c = self.begin <=> self.end
    return nil if c && (c > 0 || (c == 0 && exclude_end?))
    exclude_end? ? self.end - 1 : self.end
  end

  def minmax
    [min, max]
  end

  def overlap?(o)
    !(self.end && o.begin && (exclude_end? ? self.end <= o.begin : self.end < o.begin)) &&
      !(o.end && self.begin && (o.exclude_end? ? o.end <= self.begin : o.end < self.begin))
  end

  def dup
    self
  end
end

class String
  def upto(last, exclusive = false)
    return enum_for(:upto, last, exclusive) unless block_given?
    (exclusive ? (self...last) : (self..last)).each { |s| yield s }
    self
  end

  def each_with_index_char
    chars.each_with_index
  end
  private :each_with_index_char

  def +@
    frozen? ? dup : self
  end

  def -@
    frozen? ? self : dup.freeze
  end
end

class Proc
  def curry(n = nil)
    n ||= arity < 0 ? -arity - 1 : arity
    f = self
    return f if n <= 0
    __curry(f, n, [])
  end

  def __curry(f, n, got)
    lambda do |*a|
      all = got + a
      all.size >= n ? f.call(*all) : __curry(f, n, all)
    end
  end
  private :__curry

  def >>(g)
    f = self
    lambda { |*a, &b| g.call(f.call(*a, &b)) }
  end

  def <<(g)
    f = self
    lambda { |*a, &b| f.call(g.call(*a, &b)) }
  end
end

class Method
  def >>(g)
    to_proc >> g
  end

  def <<(g)
    to_proc << g
  end

  def curry(n = nil)
    to_proc.curry(n)
  end
end

class Enumerator
  include Enumerable

  class Yielder
    def initialize(&b)
      @b = b
    end

    def yield(*x)
      @b.call(*x)
    end
    alias call yield

    def <<(x)
      @b.call(x)
      self
    end

    def to_proc
      b = @b
      lambda { |x| b.call(x) }
    end
  end

  def self.__for(obj, meth, args)
    e = allocate
    e.__send__(:__setup, obj, meth, args, nil)
    e
  end

  def initialize(size = nil, &gen)
    raise ArgumentError, "no block given" unless gen
    @gen = gen
    @size = size
    @pos = 0
  end

  def __setup(obj, meth, args, gen)
    @obj = obj
    @meth = meth
    @args = args
    @gen = gen
    @pos = 0
  end
  private :__setup

  def each(*more, &b)
    return self unless b
    if @gen
      @gen.call(Yielder.new(&b))
    else
      @obj.__send__(@meth, *@args, *more, &b)
    end
  end

  def size
    return @size.respond_to?(:call) ? @size.call : @size if @gen
    case @meth
    when :each, :map, :each_with_index, :select, :reject, :filter_map, :flat_map, :each_entry, :collect,
         :filter, :each_index, :times, :each_char, :chars, :each_key, :each_value, :each_pair
      @obj.respond_to?(:size) ? @obj.size : nil
    when :each_slice
      (@obj.size + @args[0] - 1) / @args[0]
    when :each_cons
      [@obj.size - @args[0] + 1, 0].max
    when :loop, :cycle
      Float::INFINITY
    else
      nil
    end
  end

  def with_index(offset = 0, &b)
    return enum_for(:with_index, offset) unless b
    i = offset - 1
    each do |*x|
      i += 1
      b.call((x.size <= 1 ? x[0] : x), i)
    end
  end

  def each_with_index(&b)
    with_index(0, &b)
  end

  def with_object(memo)
    return enum_for(:with_object, memo) unless block_given?
    each { |*x| yield((x.size <= 1 ? x[0] : x), memo) }
    memo
  end

  def next
    n = @pos
    i = 0
    found = false
    val = nil
    each do |*x|
      if i == n
        val = x.size <= 1 ? x[0] : x
        found = true
        break
      end
      i += 1
    end
    raise StopIteration.new("iteration reached an end") unless found
    @pos += 1
    val
  end

  def peek
    v = self.next
    @pos -= 1
    v
  end

  def rewind
    @pos = 0
    self
  end

  def take(n)
    __enum_first(n)
  end

  def +(other)
    a = self
    Enumerator.new do |y|
      a.each { |v| y << v }
      other.each { |v| y << v }
    end
  end

  def inspect
    if @gen
      "#<Enumerator: #<Enumerator::Generator>:each>"
    else
      args = @args && !@args.empty? ? "(#{@args.map(&:inspect).join(', ')})" : ""
      "#<Enumerator: #{@obj.inspect}:#{@meth}#{args}>"
    end
  end
  alias to_s inspect

  def lazy
    Lazy.new(self)
  end

  def self.produce(init = nil, &b)
    Enumerator.new do |y|
      v = init
      loop do
        y << v
        v = b.call(v)
      end
    end
  end

  class Lazy < Enumerator
    def initialize(src, ops = [])
      @src = src
      @ops = ops
      @pos = 0
    end

    def __add(op)
      Lazy.new(@src, @ops + [op])
    end
    private :__add

    def each(&b)
      return self unless b
      ops = @ops
      taken = ops.map { 0 }
      dropping = ops.map { true }
      catch(:__lazy_stop) do
        @src.each do |*x|
          v = x.size <= 1 ? x[0] : x
          keep = true
          vals = [v]
          ops.each_with_index do |op, k|
            nv = []
            vals.each do |val|
              case op[0]
              when :map then nv << op[1].call(val)
              when :select then nv << val if op[1].call(val)
              when :reject then nv << val unless op[1].call(val)
              when :filter_map
                r = op[1].call(val)
                nv << r if r
              when :flat_map
                r = op[1].call(val)
                r.is_a?(Array) ? nv.concat(r) : nv << r
              when :take_while
                throw :__lazy_stop unless op[1].call(val)
                nv << val
              when :drop_while
                dropping[k] = false if dropping[k] && !op[1].call(val)
                nv << val unless dropping[k]
              when :take
                throw :__lazy_stop if taken[k] >= op[1]
                taken[k] += 1
                nv << val
              when :drop
                taken[k] += 1
                nv << val if taken[k] > op[1]
              when :with_index
                nv << [val, taken[k]]
                taken[k] += 1
              when :compact then nv << val unless val.nil?
              when :uniq
                op[2] ||= {}
                key = op[1] ? op[1].call(val) : val
                unless op[2].key?(key)
                  op[2][key] = true
                  nv << val
                end
              end
            end
            vals = nv
            keep = false if vals.empty?
            break unless keep
          end
          vals.each { |val| b.call(val) } if keep
          # stop right after a take(n) is satisfied
          ops.each_with_index do |op, k|
            throw :__lazy_stop if op[0] == :take && taken[k] >= op[1] && k == ops.size - 1 && false
          end
        end
      end
      self
    end

    def map(&b) = __add([:map, b])
    alias collect map
    def select(&b) = __add([:select, b])
    alias filter select
    def reject(&b) = __add([:reject, b])
    def filter_map(&b) = __add([:filter_map, b])
    def flat_map(&b) = __add([:flat_map, b])
    def take_while(&b) = __add([:take_while, b])
    def drop_while(&b) = __add([:drop_while, b])
    def compact = __add([:compact])
    def uniq(&b) = __add([:uniq, b])

    def take(n)
      return Lazy.new([], []) if n == 0
      __add([:take, n])
    end

    def drop(n) = __add([:drop, n])

    def with_index(&b)
      l = __add([:with_index])
      b ? l.map { |v, i| b.call(v, i) } : l
    end
    alias each_with_index with_index

    def first(n = nil)
      if n
        a = []
        return a if n == 0
        each do |v|
          a << v
          break if a.size >= n
        end
        a
      else
        each { |v| return v }
        nil
      end
    end

    def to_a
      a = []
      each { |v| a << v }
      a
    end
    alias force to_a

    def eager
      to_a.each
    end

    def lazy
      self
    end

    def size
      nil
    end

    def inspect
      "#<Enumerator::Lazy: #{@src.inspect}>"
    end
  end
end

class Struct
  include Enumerable

  def self.new(*fields, keyword_init: nil, &blk)
    name = nil
    name = fields.shift if fields[0].is_a?(String)
    raise ArgumentError, "wrong number of arguments (given 0, expected 1+)" if fields.empty? && name.nil?
    fields = fields.map(&:to_sym)
    klass = Class.new(Struct)
    klass.instance_variable_set(:@__members, fields)
    klass.instance_variable_set(:@__kw, keyword_init)
    fields.each { |f| klass.__send__(:attr_accessor, f) }
    klass.define_singleton_method(:new) do |*args, &b|
      o = allocate
      o.__send__(:initialize, *args, &b)
      o
    end
    klass.define_singleton_method(:[]) { |*args| new(*args) }
    klass.define_singleton_method(:members) { fields }
    klass.define_singleton_method(:keyword_init?) { keyword_init }
    Struct.const_set(name, klass) if name
    klass.class_eval(&blk) if blk
    klass
  end

  def self.__members
    k = self
    k = k.superclass while k && !k.instance_variable_get(:@__members)
    k.instance_variable_get(:@__members)
  end

  def self.__kw
    k = self
    k = k.superclass while k && !k.instance_variable_get(:@__members)
    k.instance_variable_get(:@__kw)
  end

  def initialize(*args)
    ms = self.class.__members
    kw = self.class.__kw
    if (kw || kw.nil?) && args.size == 1 && args[0].is_a?(Hash) && !args[0].empty? &&
       args[0].keys.all? { |k| k.is_a?(Symbol) } && (kw || args[0].keys.all? { |k| ms.include?(k) })
      h = args[0]
      unknown = h.keys - ms
      raise ArgumentError, "unknown keywords: #{unknown.join(', ')}" unless unknown.empty?
      ms.each { |m| instance_variable_set("@#{m}", h[m]) }
    else
      raise ArgumentError, "struct size differs" if args.size > ms.size
      ms.each_with_index { |m, i| instance_variable_set("@#{m}", args[i]) }
    end
  end

  def members
    self.class.__members
  end

  def to_a
    members.map { |m| instance_variable_get("@#{m}") }
  end
  alias deconstruct to_a
  alias values to_a

  def to_h(&b)
    h = {}
    members.each { |m| h[m] = instance_variable_get("@#{m}") }
    b ? h.to_h(&b) : h
  end

  def deconstruct_keys(keys)
    to_h
  end

  def each(&b)
    return enum_for(:each) unless b
    to_a.each(&b)
    self
  end

  def each_pair
    members.each { |m| yield m, instance_variable_get("@#{m}") }
    self
  end

  def [](k)
    if k.is_a?(Integer)
      m = members[k]
      raise IndexError, "offset #{k} too large for struct(size:#{members.size})" unless m
    else
      m = k.to_sym
      raise NameError, "no member '#{k}' in struct" unless members.include?(m)
    end
    instance_variable_get("@#{m}")
  end

  def []=(k, v)
    m = k.is_a?(Integer) ? members[k] : k.to_sym
    raise NameError, "no member '#{k}' in struct" unless m && members.include?(m)
    raise FrozenError, "can't modify frozen #{self.class}: #{inspect}" if frozen?
    instance_variable_set("@#{m}", v)
  end

  def ==(o)
    o.class == self.class && o.to_a == to_a
  end

  def eql?(o)
    o.class == self.class && o.to_a.eql?(to_a)
  end

  def hash
    [self.class, to_a].hash
  end

  def size
    members.size
  end
  alias length size

  def dig(k, *rest)
    v = self[k]
    rest.empty? || v.nil? ? v : v.dig(*rest)
  end

  def values_at(*i)
    to_a.values_at(*i)
  end

  def inspect
    name = self.class.name
    parts = members.map { |m| "#{m}=#{instance_variable_get("@#{m}").inspect}" }
    "#<struct #{name ? name + ' ' : ''}#{parts.join(', ')}>"
  end
  alias to_s inspect
end

class Data
  def self.define(*fields, &blk)
    fields = fields.map(&:to_sym)
    klass = Class.new(Data)
    klass.instance_variable_set(:@__members, fields)
    fields.each { |f| klass.__send__(:attr_reader, f) }
    klass.define_singleton_method(:new) do |*args, **kw|
      o = allocate
      if args.empty?
        o.__send__(:initialize, **kw)
      else
        raise ArgumentError, "wrong number of arguments (given #{args.size}, expected 0..#{fields.size})" if args.size > fields.size
        h = {}
        args.each_with_index { |a, i| h[fields[i]] = a }
        o.__send__(:initialize, **h.merge(kw))
      end
      o.freeze
      o
    end
    klass.define_singleton_method(:[]) { |*args, **kw| new(*args, **kw) }
    klass.define_singleton_method(:members) { fields }
    klass.class_eval(&blk) if blk
    klass
  end

  def self.__members
    k = self
    k = k.superclass while k && !k.instance_variable_get(:@__members)
    k.instance_variable_get(:@__members)
  end

  def initialize(**kw)
    ms = self.class.__members
    missing = ms - kw.keys
    unless missing.empty?
      raise ArgumentError, "missing keyword#{missing.size > 1 ? 's' : ''}: #{missing.map(&:inspect).join(', ')}"
    end
    unknown = kw.keys - ms
    raise ArgumentError, "unknown keyword#{unknown.size > 1 ? 's' : ''}: #{unknown.map(&:inspect).join(', ')}" unless unknown.empty?
    ms.each { |m| instance_variable_set("@#{m}", kw[m]) }
  end

  def members
    self.class.__members
  end

  def to_h(&b)
    h = {}
    members.each { |m| h[m] = instance_variable_get("@#{m}") }
    b ? h.to_h(&b) : h
  end

  def deconstruct
    members.map { |m| instance_variable_get("@#{m}") }
  end

  def deconstruct_keys(keys)
    to_h
  end

  def with(**kw)
    return self if kw.empty?
    self.class.new(**to_h.merge(kw))
  end

  def ==(o)
    o.class == self.class && o.to_h == to_h
  end

  def eql?(o)
    self == o
  end

  def hash
    [self.class, to_h].hash
  end

  def inspect
    name = self.class.name
    parts = members.map { |m| "#{m}=#{instance_variable_get("@#{m}").inspect}" }
    "#<data #{name ? name + ' ' : ''}#{parts.join(', ')}>"
  end
  alias to_s inspect
end

class Set
  include Enumerable

  def self.[](*a)
    new(a)
  end

  def initialize(enum = nil, &b)
    @h = {}
    return if enum.nil?
    if b
      enum.each { |x| @h[b.call(x)] = true }
    else
      enum.each { |x| @h[x] = true }
    end
  end

  def add(x)
    raise FrozenError, "can't modify frozen Set: #{inspect}" if frozen?
    @h[x] = true
    self
  end
  alias << add

  def add?(x)
    return nil if @h.key?(x)
    add(x)
  end

  def delete(x)
    raise FrozenError, "can't modify frozen Set: #{inspect}" if frozen?
    @h.delete(x)
    self
  end

  def delete?(x)
    return nil unless @h.key?(x)
    delete(x)
  end

  def include?(x)
    @h.key?(x)
  end
  alias member? include?
  alias === include?
  alias contain? include?

  def size
    @h.size
  end
  alias length size
  alias count_all size

  def count(*a, &b)
    return size if a.empty? && !b
    super
  end

  def empty?
    @h.empty?
  end

  def each(&b)
    return enum_for(:each) unless b
    @h.keys.each(&b)
    self
  end

  def to_a
    @h.keys
  end

  def to_set
    self
  end

  def dup
    Set.new(to_a)
  end

  def |(o)
    s = dup
    o.each { |x| s.add(x) }
    s
  end
  alias union |
  alias + |

  def merge(*others)
    others.each { |o| o.each { |x| add(x) } }
    self
  end

  def &(o)
    s = Set.new
    each { |x| s.add(x) if o.include?(x) }
    s
  end
  alias intersection &

  def -(o)
    s = Set.new
    each { |x| s.add(x) unless o.include?(x) }
    s
  end
  alias difference -

  def subtract(o)
    o.each { |x| delete(x) }
    self
  end

  def ^(o)
    (self | o) - (self & Set.new(o))
  end

  def subset?(o)
    size <= o.size && all? { |x| o.include?(x) }
  end
  alias <= subset?

  def superset?(o)
    o.subset?(self)
  end
  alias >= superset?

  def proper_subset?(o)
    size < o.size && subset?(o)
  end
  alias < proper_subset?

  def proper_superset?(o)
    o.proper_subset?(self)
  end
  alias > proper_superset?

  def disjoint?(o)
    none? { |x| o.include?(x) }
  end

  def intersect?(o)
    !disjoint?(o)
  end

  def ==(o)
    o.is_a?(Set) && size == o.size && subset?(o)
  end

  def eql?(o)
    self == o
  end

  def hash
    to_a.map(&:hash).sort.hash
  end

  def select!(&b)
    n = size
    to_a.each { |x| delete(x) unless b.call(x) }
    n == size ? nil : self
  end
  alias filter! select!

  def keep_if(&b)
    select!(&b)
    self
  end

  def reject!(&b)
    n = size
    to_a.each { |x| delete(x) if b.call(x) }
    n == size ? nil : self
  end

  def delete_if(&b)
    reject!(&b)
    self
  end

  def map!(&b)
    a = to_a.map(&b)
    @h = {}
    a.each { |x| @h[x] = true }
    self
  end

  def clear
    @h = {}
    self
  end

  def min(*a, &b) = to_a.min(*a, &b)
  def max(*a, &b) = to_a.max(*a, &b)
  def sort(&b) = to_a.sort(&b)
  def first(n = nil) = n ? to_a.first(n) : to_a.first

  def freeze
    @h.freeze
    super
  end

  def inspect
    return "#<Set: {}>" if empty?
    "#<Set: {#{to_a.map(&:inspect).join(', ')}}>"
  end
  alias to_s inspect
end

class SortedSet < Set
  def each(&b)
    return enum_for(:each) unless b
    to_a.sort.each(&b)
    self
  end
end

class ObjectSpace
  def self.garbage_collect
    GC.start
  end
end
