local V = {}
V.__index = V
function V.new(x, y) return setmetatable({x = x, y = y}, V) end
function V.__add(a, b) return V.new(a.x + b.x, a.y + b.y) end
function V.__eq(a, b) return a.x == b.x and a.y == b.y end
function V.__lt(a, b) return a.x < b.x end
function V.__le(a, b) return a.x <= b.x end
function V.__tostring(v) return "(" .. v.x .. "," .. v.y .. ")" end
function V.__len(v) return 2 end
function V.__call(v, k) return v.x * k end
function V.__concat(a, b) return tostring(a) .. "|" .. tostring(b) end
function V.__unm(v) return V.new(-v.x, -v.y) end
function V:len2() return self.x * self.x + self.y * self.y end
local a, b = V.new(1, 2), V.new(3, 4)
print(tostring(a + b), a == V.new(1, 2), a < b, a <= b, a > b, #a, a(10), a .. b, tostring(-a), b:len2())
print(a ~= b, V.new(1, 2) ~= V.new(1, 2))
-- __index function and __newindex
local log = {}
local proxy = setmetatable({}, {
  __index = function(t, k) return k .. "!" end,
  __newindex = function(t, k, v) rawset(t, k, v * 2) end,
})
print(proxy.foo)
proxy.n = 21
print(proxy.n)
-- inheritance
local Base = {}
Base.__index = Base
function Base.new() return setmetatable({}, Base) end
function Base:name() return "base" end
function Base:hello() return "hello from " .. self:name() end
local Derived = setmetatable({}, {__index = Base})
Derived.__index = Derived
function Derived.new() return setmetatable({}, Derived) end
function Derived:name() return "derived" end
print(Base.new():hello(), Derived.new():hello())
-- __index chain on tables
local t1 = setmetatable({}, {__index = setmetatable({a = 1}, {__index = {b = 2}})})
print(t1.a, t1.b, t1.c)
-- rawget bypasses
print(rawget(proxy, "zzz"))
-- __metatable
local prot = setmetatable({}, {__metatable = "locked"})
print(getmetatable(prot), pcall(setmetatable, prot, {}))
-- arithmetic metamethods with numbers
local N = setmetatable({}, {__add = function(a, b) return "added" end, __mul = function(a, b) return "mul" end,
  __div = function() return "div" end, __mod = function() return "mod" end, __idiv = function() return "idiv" end,
  __pow = function() return "pow" end, __band = function() return "band" end, __shl = function() return "shl" end,
  __bnot = function() return "bnot" end})
print(N + 1, 1 + N, N * 2, N / 2, N % 2, N // 2, N ^ 2, N & 1, N << 1, ~N)
-- __close
do
  local x <close> = setmetatable({}, {__close = function(o, e) print("closed", e) end})
  print("in block")
end
local function f()
  local a <close> = setmetatable({}, {__close = function() print("close a") end})
  local b <close> = setmetatable({}, {__close = function() print("close b") end})
  return "ret"
end
print(f())
local c <const> = 10
print(c)
-- string metatable
print(("x"):rep(3), #getmetatable("").__index.format("%d", 5))
-- __pairs
local pp = setmetatable({}, {__pairs = function(t) return function(_, k) if not k then return 1, "one" end end, t, nil end})
for k, v in pairs(pp) do print(k, v) end
-- __eq only for tables of same type
print(setmetatable({}, {__eq = function() return true end}) == 1)
-- tostring with __name
print((tostring(setmetatable({}, {__name = "MyType"})):gsub("0x%x+", "ADDR")))
