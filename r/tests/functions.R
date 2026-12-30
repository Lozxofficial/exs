f <- function(x, y = 2) x + y
f(1)
f(1, 3)
f(y = 10, x = 1)
g <- function(...) sum(...)
g(1, 2, 3)
h <- function(n) if (n <= 1) 1 else n * h(n - 1)
h(10)
fib <- function(n) if (n < 2) n else fib(n - 1) + fib(n - 2)
sapply(0:15, fib)
make_counter <- function() {
  i <- 0
  function() {
    i <<- i + 1
    i
  }
}
cnt <- make_counter()
cnt(); cnt(); cnt()
sq <- function(x) x^2
Map(function(a, b) a * b, 1:3, 4:6)
Filter(function(v) v %% 2 == 0, 1:10)
Reduce(`+`, 1:5, accumulate = TRUE)
Reduce(function(a, b) paste(a, b), c("x", "y", "z"))
do.call(paste, list("a", "b", sep = "-"))
vapply(1:3, function(i) i * 10, numeric(1))
lapply(1:2, function(i) i)
mapply(rep, 1:3, 3:1)
compose <- function(f, g) function(x) g(f(x))
inc <- function(x) x + 1
compose(inc, sq)(3)
(function(x) x * 100)(5)
sapply(c(a = 1, b = 2), function(v) v * 2)
sapply(1:3, function(i) c(i, i^2))
args <- list(1:10)
do.call("mean", args)
k <- function(a, b) {
  if (missing(b)) "no b" else b
}
k(1)
k(1, "yes")
outer(1:3, 1:4)
m <- function(type = c("linear", "quad")) {
  type <- match.arg(type)
  type
}
m()
m("quad")
f2 <- function(x) {
  on.exit(cat("bye\n"))
  cat("hello\n")
  invisible(x)
}
f2(1)
v <- f2(2)
v
nf <- function(a, b, ...) nargs()
nf(1, 2, 3, 4)
sw <- function(x) switch(x, a = "apple", b = , c = "b or c", "other")
sw("a"); sw("b"); sw("z")
switch(2, "one", "two", "three")
repeat_it <- function() {
  i <- 0
  repeat {
    i <- i + 1
    if (i == 3) next
    if (i > 5) break
    cat("i =", i, "\n")
  }
}
repeat_it()
i <- 0
while (i < 3) { i <- i + 1; print(i) }
for (nm in c("x", "y")) print(nm)
z <- for (q in 1:3) q
print(z)
sq
function(x, y) {
  x + y
}
f3 <- function(n) if (n == 0) 0 else n + Recall(n - 1)
f3(4)
`my var` <- 5
`my var` + 1
x <- 1:5
x[3] <- 10L
x
x[8] <- 1L
x
l <- list(a = 1, b = "two")
l$c <- TRUE
str(l)
l[["a"]] <- NULL
names(l)
