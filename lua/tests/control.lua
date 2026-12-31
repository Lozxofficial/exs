for i = 10, 1, -3 do io.write(i, " ") end print()
for i = 1, 3 do for j = 1, 3 do if j == 2 then break end io.write(i, j, " ") end end print()
for i = 1.0, 2.0, 0.5 do io.write(i, " ") end print()
for i = 1, 0 do print("never") end
for i = math.maxinteger - 2, math.maxinteger do io.write(i, " ") end print()
for i = 3, 1 do print("x") end
local n = 0
repeat n = n + 1 local done = n >= 5 until done
print(n)
local i = 0
while true do i = i + 1 if i > 10 then break end end
print(i)
-- goto
for i = 1, 3 do
  for j = 1, 3 do
    if j == 2 then goto continue end
    io.write(i, j, " ")
    ::continue::
  end
end
print()
do
  local k = 1
  ::top::
  k = k + 1
  if k < 5 then goto top end
  print(k)
end
-- if/elseif chain
local function classify(x)
  if x < 0 then return "neg" elseif x == 0 then return "zero" elseif x < 10 then return "small" else return "big" end
end
print(classify(-1), classify(0), classify(5), classify(50))
-- and/or
print(nil or "default", false and 1, 1 and 2, nil and 1, false or nil, 0 or 1, "" and "yes")
print(not nil, not 0, not not "x")
local x = nil
local y = x and x.field or "fallback"
print(y)
print(1 < 2 and 2 < 3, 1 == 1 and "eq" or "ne")
-- nested break in repeat
local r = 0
repeat r = r + 1 if r == 3 then break end until false
print(r)
-- closures in loops with break
local fns = {}
for i = 1, 5 do
  local v = i * 2
  fns[#fns + 1] = function() return v end
  if i == 3 then break end
end
print(#fns, fns[1](), fns[3]())
-- numeric for with float step accumulates
local cnt = 0
for v = 0, 1, 0.1 do cnt = cnt + 1 end
print(cnt)
-- long if chains of comparisons with strings
print("a" < "b", "abc" < "abd", "Z" < "a", "" < "a", "a" <= "a")
