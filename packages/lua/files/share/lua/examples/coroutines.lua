-- coroutines.lua: a generator and a producer/consumer pair
local function range(n, step)
  return coroutine.wrap(function()
    for i = 1, n, step or 1 do coroutine.yield(i) end
  end)
end

local squares = {}
for i in range(5) do squares[#squares + 1] = i * i end
print("squares: " .. table.concat(squares, ","))

local producer = coroutine.create(function()
  for _, word in ipairs({"one", "two", "three"}) do coroutine.yield(word) end
  return "done"
end)
while true do
  local ok, v = coroutine.resume(producer)
  if coroutine.status(producer) == "dead" then print("producer " .. v) break end
  print("got " .. v)
end
