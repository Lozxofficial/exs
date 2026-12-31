dog <- structure(list(name = "Rex", sound = "Woof"), class = c("dog", "animal"))
speak <- function(x, ...) UseMethod("speak")
speak.animal <- function(x, ...) cat("Some sound\n")
speak.dog <- function(x, ...) {
  cat(x$name, "says", x$sound, "\n")
  NextMethod()
}
speak(dog)
print.animal <- function(x, ...) {
  cat("<animal:", x$name, ">\n")
  invisible(x)
}
dog
print(dog)
format.money <- function(x, ...) paste0("$", formatC(unclass(x), format = "f", digits = 2))
print.money <- function(x, ...) print(format(x), quote = FALSE)
m <- structure(c(1.5, 20), class = "money")
m
"+.money" <- function(e1, e2) structure(unclass(e1) + unclass(e2), class = "money")
m + m
toString.animal <- function(x, ...) paste("animal", x$name)
toString(dog)
summary.animal <- function(object, ...) cat("Summary of", object$name, "\n")
summary(dog)
inherits(dog, "animal")
inherits(dog, "cat")
class(dog)
unclass(m)
length.myvec <- function(x) 99L
v <- structure(list(), class = "myvec")
length(v)
area <- function(s) UseMethod("area")
area.default <- function(s) stop("unknown shape")
area.circle <- function(s) pi * s$r^2
area.square <- function(s) s$side^2
shapes <- list(structure(list(r = 1), class = "circle"), structure(list(side = 3), class = "square"))
sapply(shapes, area)
tryCatch(area(1), error = function(e) conditionMessage(e))
Stack <- function() {
  items <- list()
  push <- function(x) { items[[length(items) + 1]] <<- x; invisible(NULL) }
  pop <- function() { it <- items[[length(items)]]; items[[length(items)]] <<- NULL; it }
  size <- function() length(items)
  list(push = push, pop = pop, size = size)
}
s <- Stack()
s$push(1); s$push("two"); s$push(3)
s$size()
s$pop()
s$size()
acc <- local({ total <- 0; function(x) { total <<- total + x; total } })
acc(5); acc(10)
e <- new.env()
assign("k", 42, envir = e)
get("k", envir = e)
exists("k", envir = e); exists("zzz")
e$k <- e$k + 1
e$k
ls(e)
f <- function() { x <- 1; g <- function() parent.frame(); environment() }
env <- f()
get("x", envir = env)
"==.point" <- function(e1, e2) e1$x == e2$x && e1$y == e2$y
p1 <- structure(list(x = 1, y = 2), class = "point")
p2 <- structure(list(x = 1, y = 2), class = "point")
p1 == p2
print.point <- function(p, ...) cat("Point(", p$x, ",", p$y, ")\n")
p1
pts <- list(p1, p2)
pts[[1]]
as.character.point <- function(x, ...) paste0("(", x$x, ", ", x$y, ")")
as.character(p1)
modifyList(list(a = 1, b = 2), list(b = 3, c = 4))
