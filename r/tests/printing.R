1:30
seq(0.5, 15, by = 0.5)
c(-1.5, NA, 3, Inf, -Inf, NaN)
c(a = -1, bb = 22, ccc = 333)
c(TRUE, FALSE, NA)
c(1e10, 1)
c(0.00001, 123)
123456.7
0.1234567891
c(1.123456789, 22.1, 333)
100 * 1:12
x <- c(1.5, NA, 3)
x
list(1, "a", TRUE, NULL, c(1, 2))
list(a = list(b = list(c = 1)))
list()
setNames(1:3, c("x", "y", "z"))
character(0)
NULL
invisible(5)
(invisible(6))
v <- 1:3; v[5] <- 9L; v
print(1:3, quote = FALSE)
print(letters[1:3], quote = FALSE)
print(pi, digits = 3)
format(pi, digits = 3)
format(c(1, 22, 333), width = 5)
format(-1.5)
formatC(c(1, 10, 100), width = 6, format = "d", flag = " ")
formatC(0.000123, format = "e", digits = 2)
format(Sys.Date(), "%Y") > "2000"
prettyNum(1234567, big.mark = ",")
toupper(letters)
m <- matrix(c(1.5, NA, -3, 4.25), 2, dimnames = list(c("a", "b"), c("x", "y")))
m
matrix(c("a", "bb", "ccc", "d"), 2)
matrix(list(1, "a", TRUE, NULL), 2)
emptym <- matrix(numeric(0), 0, 3)
emptym
f <- function(x, ...) {
  # a comment
  y <- x + 1
  if (y > 2) {
    "big"
  } else "small"
}
f
deparse(quote(x + y * 2))
deparse(function(a) a + 1)
quote(if (a) b else c)
quote(for (i in 1:10) print(i))
quote(function(x, y = 2) x^y)
substitute(a + b, list(a = 1, b = quote(z)))
e <- expression(1 + 2, sin(pi))
sapply(e, eval)
eval(parse(text = "3 * 7"))
body(function(x) x^2)
formals(function(a, b = 3) NULL)
args <- formals(function(a, b = 3) NULL)
names(args)
as.call(list(as.name("sum"), 1, 2))
eval(as.call(list(as.name("sum"), 1, 2)))
mc <- function(x, y) match.call()
mc(1, y = 2)
nchar(deparse(quote(a_long_name + another_long_name)))
1e-300 * 1e-300
2147483647L + 1L
c(1, 2, 3) + c(1, 2)
x <- 1:10
x[x %% 2 == 0] <- 0L
x
seq(1, 10, length.out = 4)
seq(5)
seq_len(0)
rep(c("a", "b"), times = c(2, 3))
rep(1:2, each = 2, times = 2)
rev(list(1, "a"))
is.null(NULL); is.function(print); is.list(list())
typeof(1L); typeof(1); typeof("a"); typeof(TRUE); typeof(NULL); typeof(list()); typeof(sum)
mode(1); class(matrix(1:4, 2)); class(sum); class(data.frame())
class(1:2); class(1); class("a"); class(NULL); class(list()); class(quote(x)); class(quote(x + 1))
inherits(1, "numeric")
as.logical(c("TRUE", "false", "T", "yes", "0"))
as.integer(c(1.9, -1.9))
as.numeric("1e3")
round(-2.5); round(0.5); round(1.5); round(2.675, 2)
signif(0.000123456, 3)
ceiling(-1.5); floor(-1.5); trunc(-1.7)
10 %% 3; -10 %% 3; 10.5 %% 3
.5 + .25
100000000
1e15
1e16
123456789012
0.1 * 3
1 - 0.9
sqrt(2) * sqrt(2) == 2
isTRUE(all.equal(sqrt(2) * sqrt(2), 2))
