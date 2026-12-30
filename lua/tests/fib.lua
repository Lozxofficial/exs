local function fib(n) if n < 2 then return n end return fib(n - 1) + fib(n - 2) end
print(fib(27))
local memo = {}
local function mfib(n)
  if n < 2 then return n end
  if memo[n] then return memo[n] end
  local v = mfib(n - 1) + mfib(n - 2)
  memo[n] = v
  return v
end
print(mfib(90))
-- sieve
local N = 10000
local sieve = {}
for i = 2, N do sieve[i] = true end
for i = 2, math.floor(math.sqrt(N)) do
  if sieve[i] then for j = i * i, N, i do sieve[j] = false end end
end
local count = 0
for i = 2, N do if sieve[i] then count = count + 1 end end
print(count)
-- string building and word frequency
local text = ("the quick brown fox jumps over the lazy dog the end "):rep(50)
local freq = {}
for w in text:gmatch("%a+") do freq[w] = (freq[w] or 0) + 1 end
local words = {}
for w in pairs(freq) do words[#words + 1] = w end
table.sort(words, function(a, b) if freq[a] ~= freq[b] then return freq[a] > freq[b] end return a < b end)
for i = 1, 3 do print(words[i], freq[words[i]]) end
-- queens
local function queens(n)
  local cols, count = {}, 0
  local function ok(r, c)
    for pr = 1, r - 1 do
      local pc = cols[pr]
      if pc == c or math.abs(pc - c) == r - pr then return false end
    end
    return true
  end
  local function place(r)
    if r > n then count = count + 1 return end
    for c = 1, n do if ok(r, c) then cols[r] = c place(r + 1) end end
  end
  place(1)
  return count
end
print(queens(8))
