-- fib.lua: recursion, closures and integers
local function fib(n) if n < 2 then return n end return fib(n - 1) + fib(n - 2) end

local function memoize(f)
  local cache = {}
  return function(n)
    local v = cache[n]
    if v == nil then v = f(n); cache[n] = v end
    return v
  end
end

local fast
fast = memoize(function(n) if n < 2 then return n end return fast(n - 1) + fast(n - 2) end)

print("fib(20) = " .. fib(20))
print("fib(90) = " .. fast(90))
local row = {}
for i = 1, 10 do row[i] = fib(i) end
print(table.concat(row, " "))
