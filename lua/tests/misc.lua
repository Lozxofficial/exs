print(type(nil), type(1), type("s"), type({}), type(print), type(true), type(coroutine.create(print)))
print(tostring(nil), tostring(false), tostring(12), tostring(1.25))
print(select(-1, 1, 2, 3), select(2, "a", "b", "c"))
local f = load("return 1 + 2")
print(f())
print(load("syntax error here"))
local env = {x = 5}
local g = load("return x", "chunk", "t", env)
print(g())
local parts = {"return ", "10", " * 2"}
local i = 0
print(load(function() i = i + 1 return parts[i] end)())
print(_VERSION, _G._G == _G, _G.print == print)
x_global = 1
print(_G.x_global, rawget(_G, "x_global"))
local _ENV = {print = print}
y = 3
print(y)
