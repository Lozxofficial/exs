local t = {}
for i = 1, 100000 do t[i] = {i, tostring(i)} end
t = nil
collectgarbage()
local before = collectgarbage("count")
for i = 1, 20 do
  local s = {}
  for j = 1, 10000 do s[j] = "str" .. j end
end
collectgarbage()
print(collectgarbage("count") < before * 4)
local s = ""
for i = 1, 2000 do s = s .. "x" end
print(#s)
local parts = {}
for i = 1, 10000 do parts[#parts + 1] = i end
print(#table.concat(parts, ","))
-- closures survive collection
local fns = {}
for i = 1, 100 do fns[i] = function() return i end end
collectgarbage()
local sum = 0
for i = 1, 100 do sum = sum + fns[i]() end
print(sum)
-- coroutine kept alive by its wrapper
local gen = coroutine.wrap(function() for i = 1, 3 do coroutine.yield(i) end end)
collectgarbage()
print(gen(), gen(), gen())
print(type(collectgarbage("count")), collectgarbage("isrunning"))
