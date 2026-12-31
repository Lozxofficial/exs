-- words.lua: counts the words read from standard input (or a file given as argument)
local text = arg[1] and assert(io.open(arg[1])):read("a") or io.read("a")
local count, total = {}, 0
for w in text:lower():gmatch("%a+") do
  count[w] = (count[w] or 0) + 1
  total = total + 1
end
local words = {}
for w in pairs(count) do words[#words + 1] = w end
table.sort(words, function(a, b)
  if count[a] ~= count[b] then return count[a] > count[b] end
  return a < b
end)
print(("%d words, %d different"):format(total, #words))
for i = 1, math.min(5, #words) do print(("%-10s %d"):format(words[i], count[words[i]])) end
