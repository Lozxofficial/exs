local co = coroutine.create(function(a, b)
  print("start", a, b)
  local c = coroutine.yield(a + b)
  print("got", c)
  local d, e = coroutine.yield(c * 2)
  print("got", d, e)
  return "done", 99
end)
print(coroutine.resume(co, 1, 2))
print(coroutine.status(co))
print(coroutine.resume(co, 10))
print(coroutine.resume(co, "x", "y"))
print(coroutine.status(co))
print(coroutine.resume(co))
-- generator via wrap
local function range(n)
  return coroutine.wrap(function() for i = 1, n do coroutine.yield(i) end end)
end
for i in range(4) do io.write(i, " ") end print()
-- producer / consumer
local function producer()
  return coroutine.create(function()
    for _, v in ipairs({"a", "b", "c"}) do coroutine.yield(v) end
  end)
end
local p = producer()
while true do
  local ok, v = coroutine.resume(p)
  if not v then break end
  io.write(v)
end
print()
-- errors inside coroutines
local bad = coroutine.create(function() error("oops") end)
print(coroutine.resume(bad))
print(coroutine.status(bad))
print(coroutine.resume(bad))
-- yield across pcall
local cp = coroutine.create(function()
  local ok, v = pcall(function()
    local x = coroutine.yield("inside pcall")
    error("after " .. x)
  end)
  coroutine.yield(ok, v)
  return "end"
end)
print(coroutine.resume(cp))
print(coroutine.resume(cp, "resume"))
print(coroutine.resume(cp))
-- isyieldable, running
print(coroutine.isyieldable())
local co2 = coroutine.create(function() print(coroutine.isyieldable()); local c, main = coroutine.running(); print(type(c), main) end)
coroutine.resume(co2)
local _, ismain = coroutine.running()
print(ismain)
-- wrap errors propagate
local w = coroutine.wrap(function() error("wrapped", 0) end)
print(pcall(w))
-- yield from main
print(pcall(coroutine.yield, 1))
-- nested coroutines
local outer = coroutine.wrap(function()
  local inner = coroutine.wrap(function() coroutine.yield(1); coroutine.yield(2) end)
  coroutine.yield(inner() + 10)
  coroutine.yield(inner() + 10)
end)
print(outer(), outer())
-- status from inside
local self
self = coroutine.create(function() print(coroutine.status(self)) end)
coroutine.resume(self)
-- many coroutines
local total = 0
for i = 1, 200 do
  local c = coroutine.wrap(function(x) local y = coroutine.yield(x * 2); return y + 1 end)
  total = total + c(i) + c(i)
end
print(total)
-- close
local cc = coroutine.create(function() coroutine.yield() end)
coroutine.resume(cc)
print(coroutine.close(cc), coroutine.status(cc))
-- table.unpack of yields in a generic for with multiple values
local function pairsgen(t)
  return coroutine.wrap(function() for k, v in pairs(t) do coroutine.yield(k, v) end end)
end
local s = 0
for k, v in pairsgen({1, 2, 3}) do s = s + k * v end
print(s)
