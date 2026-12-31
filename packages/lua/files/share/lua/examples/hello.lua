-- hello.lua: the classic, plus a little of what Lua can do
print("Hello from Lua on exs!")
local langs = {"Lua", "C", "Java"}
table.sort(langs)
print(("sorted: %s"):format(table.concat(langs, ", ")))
