r <- tryCatch(stop("boom"), error = function(e) conditionMessage(e))
r
tryCatch(warning("careful"), warning = function(w) paste("caught:", conditionMessage(w)))
tryCatch({
  42
}, finally = cat("finally ran\n"))
res <- try(log(-1), silent = TRUE)
res
f <- function(x) {
  if (!is.numeric(x)) stop("need numeric input")
  sqrt(x)
}
out <- tryCatch(f("a"), error = function(e) e)
class(out)
conditionMessage(out)
print(conditionCall(out))
withCallingHandlers({
  warning("w1")
  cat("after warning\n")
}, warning = function(w) {
  cat("handling:", conditionMessage(w), "\n")
  invokeRestart("muffleWarning")
})
suppressWarnings(as.numeric("x"))
r <- withCallingHandlers(
  { message("note"); 10 },
  message = function(m) { cat("got message:", conditionMessage(m)); invokeRestart("muffleMessage") })
r
cond <- simpleCondition("custom msg")
class(cond) <- c("myCondition", "condition")
tryCatch(signalCondition(cond), myCondition = function(c) cat("custom caught\n"))
t <- try(stop("oops"), silent = TRUE)
class(t)
cat(t)
inherits(t, "try-error")
g <- function() {
  on.exit(cat("cleanup\n"), add = TRUE)
  stop("fail in g")
}
tryCatch(g(), error = function(e) cat("error:", conditionMessage(e), "\n"))
stopifnot(TRUE, 1 == 1)
tryCatch(stopifnot("x must be positive" = -1 > 0), error = function(e) conditionMessage(e))
tryCatch(stopifnot(all(1:3 > 2)), error = function(e) conditionMessage(e))
warn_fun <- function() { warning("inside"); "returned" }
x <- withCallingHandlers(warn_fun(), warning = function(w) invokeRestart("muffleWarning"))
x
tryCatch(as.integer("z"), warning = function(w) conditionMessage(w))
result <- tryCatch({
  warning("first")
}, warning = function(w) {
  "from warning handler"
}, error = function(e) {
  "from error handler"
})
result
e <- simpleError("my error")
tryCatch(stop(e), error = function(err) conditionMessage(err))
h <- function() warning("from h")
h()
cat("still running\n")
for (i in 1:3) warning(paste("warn", i))
cat("end\n")
k <- function(n) { if (n > 2) stop("too big: ", n); n }
k(1)
k(5)
cat("not reached\n")
