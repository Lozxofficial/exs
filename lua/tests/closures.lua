-- closures, upvalues, varargs
local function counter()
  local n = 0
  return function() n = n + 1; return n end
end
local c1, c2 = counter(), counter()
print(c1(), c1(), c2(), c1())

local fs = {}
for i = 1, 3 do fs[i] = function() return i end end
print(fs[1](), fs[2](), fs[3]())

local acc = {}
local j = 1
while j <= 3 do
  local k = j * 10
  acc[j] = function() return k end
  j = j + 1
end
print(acc[1](), acc[2](), acc[3]())

local function va(...)
  local a, b = ...
  return select("#", ...), a, b, ...
end
print(va())
print(va(1))
print(va(1, nil, 3))
print((va(1, 2, 3)))

local function pack2(...) return {...}, select("#", ...) end
local t, n = pack2(1, nil, nil)
print(#t <= 3, n)

local function rec(n) if n == 0 then return 0 end return n + rec(n - 1) end
print(rec(100))
local function tail(n, acc) if n == 0 then return acc end return tail(n - 1, acc + n) end
print(tail(100000, 0))

-- shared upvalue between closures
local function mk()
  local v = 0
  return function() v = v + 1 end, function() return v end
end
local inc, get = mk()
inc(); inc()
print(get())

-- nested functions three deep
local function outer()
  local x = 1
  return function()
    local y = 2
    return function() x = x + y; return x end
  end
end
local g = outer()()
print(g(), g())

-- method syntax
local obj = {n = 5}
function obj:add(k) self.n = self.n + k; return self end
print(obj:add(2):add(3).n)
local a = {b = {c = {}}}
function a.b.c.f(x) return x * 2 end
print(a.b.c.f(21))

-- multiple assignment evaluation
local p, q = 1, 2
p, q = q, p
print(p, q)
local tt = {}
local i = 1
i, tt[i] = i + 1, 20
print(i, tt[1], tt[2])
local x, y, z = (function() return 1, 2, 3 end)()
print(x, y, z)
local u, v = ((function() return 1, 2 end)())
print(u, v)
