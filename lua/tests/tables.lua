local t = {}
for i = 1, 10 do t[i] = i * i end
print(#t, t[10])
table.insert(t, 121)
table.insert(t, 1, 0)
print(#t, t[1], t[12])
print(table.remove(t), table.remove(t, 1), #t)
print(table.concat(t, ","))
print(table.concat({}, ","), table.concat({1, 2, 3}), table.concat({"a", "b"}, ", ", 1, 2))
print(table.unpack({1, 2, 3}))
print(table.unpack({1, 2, 3}, 2))
print(table.unpack({1, 2, 3}, 2, 5))
local p = table.pack(1, nil, 3)
print(p.n, p[1], p[2], p[3])
local s = {5, 2, 8, 1, 9, 3}
table.sort(s)
print(table.concat(s, " "))
table.sort(s, function(a, b) return a > b end)
print(table.concat(s, " "))
local names = {"bob", "alice", "Carol", "dave"}
table.sort(names)
print(table.concat(names, " "))
local big = {}
for i = 1, 200 do big[i] = (i * 7919) % 211 end
table.sort(big)
local ok = true
for i = 2, #big do if big[i-1] > big[i] then ok = false end end
print("sorted", ok, #big)
print(table.concat(table.move({1, 2, 3}, 1, 3, 2), ","))
print(table.concat(table.move({1, 2, 3}, 1, 3, 1, {}), ","))
-- holes and hash part
local h = {}
h[1] = 1; h[2] = 2; h[4] = 4
print(h[3], h[4])
h.x = 1; h.y = 2; h.x = nil
local cnt = 0
for k, v in pairs(h) do cnt = cnt + 1 end
print(cnt)
-- keys of every type
local k = {}
local f = function() end
k[1] = "int"; k[1.5] = "float"; k["s"] = "str"; k[true] = "bool"; k[f] = "func"; k[k] = "self"
print(k[1], k[1.0], k[1.5], k.s, k[true], k[f], k[k])
k[2^53] = "big"
print(k[2^53], k[math.tointeger(2^53)])
-- nested
local m = {a = {b = {c = 42}}}
print(m.a.b.c, m["a"]["b"]["c"])
-- length after removals
local r = {1, 2, 3}
r[#r] = nil
print(#r)
-- pairs order for an array
local arr = {"a", "b", "c"}
for i, v in pairs(arr) do io.write(i, v, " ") end print()
-- next
print(next({}), next({10}))
-- constructors
local c = {1, 2, 3; x = 1, [10] = 10, "four"}
print(#c, c[4], c.x, c[10])
local function three() return 1, 2, 3 end
local c2 = {three()}
local c3 = {three(), three()}
local c4 = {(three())}
print(#c2, #c3, #c4)
print(rawlen({1, 2}), rawequal(c, c), rawget(c, "x"), rawset(c, "y", 5).y)
-- many keys
local many = {}
for i = 1, 1000 do many["k" .. i] = i end
local sum = 0
for _, v in pairs(many) do sum = sum + v end
print(sum)
for i = 1, 1000, 2 do many["k" .. i] = nil end
sum = 0
for _, v in pairs(many) do sum = sum + v end
print(sum)
