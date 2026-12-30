# sorting algorithms
bubble <- function(v) {
  n <- length(v)
  for (i in 1:(n - 1)) for (j in 1:(n - i)) if (v[j] > v[j + 1]) { t <- v[j]; v[j] <- v[j + 1]; v[j + 1] <- t }
  v
}
bubble(c(64, 34, 25, 12, 22, 11, 90))
qs <- function(v) if (length(v) <= 1) v else {
  p <- v[1]; rest <- v[-1]
  c(qs(rest[rest < p]), p, qs(rest[rest >= p]))
}
qs(c(3, 6, 1, 8, 2, 9, 4))
primes <- function(n) {
  is_p <- rep(TRUE, n); is_p[1] <- FALSE
  for (i in 2:floor(sqrt(n))) if (is_p[i]) is_p[seq(i * i, n, by = i)] <- FALSE
  which(is_p)
}
primes(100)
gcd <- function(a, b) if (b == 0) a else gcd(b, a %% b)
gcd(48, 18)
fizz <- sapply(1:15, function(i) if (i %% 15 == 0) "FizzBuzz" else if (i %% 3 == 0) "Fizz" else if (i %% 5 == 0) "Buzz" else as.character(i))
fizz
binsearch <- function(v, x) {
  lo <- 1; hi <- length(v)
  while (lo <= hi) {
    mid <- (lo + hi) %/% 2
    if (v[mid] == x) return(mid)
    if (v[mid] < x) lo <- mid + 1 else hi <- mid - 1
  }
  -1
}
binsearch(seq(1, 99, 2), 37)
hanoi_moves <- 0
hanoi <- function(n, from = "A", to = "C", via = "B") {
  if (n == 1) { hanoi_moves <<- hanoi_moves + 1; return(invisible()) }
  hanoi(n - 1, from, via, to); hanoi_moves <<- hanoi_moves + 1; hanoi(n - 1, via, to, from)
}
hanoi(10); hanoi_moves
mat_pow <- function(m, k) { r <- diag(nrow(m)); while (k > 0) { if (k %% 2 == 1) r <- r %*% m; m <- m %*% m; k <- k %/% 2 }; r }
mat_pow(matrix(c(1, 1, 1, 0), 2), 10)
collatz <- function(n) { steps <- 0; while (n != 1) { n <- if (n %% 2 == 0) n / 2 else 3 * n + 1; steps <- steps + 1 }; steps }
sapply(1:10, collatz)
word_freq <- function(text) {
  w <- tolower(unlist(strsplit(text, "[^A-Za-z]+")))
  w <- w[w != ""]
  sort(table(w), decreasing = TRUE)
}
wf <- word_freq("the cat and the hat and the bat")
wf
names(wf)[1]
memo <- new.env()
mfib <- function(n) {
  key <- as.character(n)
  if (!is.null(memo[[key]])) return(memo[[key]])
  r <- if (n <= 2) 1 else mfib(n - 1) + mfib(n - 2)
  memo[[key]] <- r
  r
}
mfib(80)
format(mfib(80), big.mark = ",")
sum(as.numeric(strsplit(as.character(2^20), "")[[1]]))
rev_words <- function(s) paste(rev(strsplit(s, " ")[[1]]), collapse = " ")
rev_words("hello big world")
is_pal <- function(s) { s <- tolower(gsub("[^a-z]", "", tolower(s))); s == paste(rev(strsplit(s, "")[[1]]), collapse = "") }
is_pal("A man, a plan, a canal: Panama")
cumprod(1:10)
factorial(20)
choose(50, 25)
x <- c(2, 4, 4, 4, 5, 5, 7, 9)
mean(x); median(x); var(x); sd(x)
quantile(x)
cor(1:10, (1:10)^2)
round(cor(c(1, 2, 3, 4), c(2, 4, 5, 9)), 4)
scale_v <- (x - mean(x)) / sd(x)
round(scale_v, 3)
m <- matrix(c(4, 2, 7, 6), 2)
solve(m)
round(solve(m) %*% m, 10)
outer(1:9, 1:9)[9, ]
nums <- c(12, 7, 3, 4.2, 18, 2, 54, -21, 8, -5)
nums[nums > 0 & nums %% 2 == 0]
sum(1:100)
prod(1:10)
10 %in% nums
max(nums) - min(nums)
round(1e6 / 7, 2)
1/0; -1/0; 0/0
sqrt(-1)
as.integer(2^31 - 1)
.Machine$integer.max
5L / 2L
class(5L / 2L)
7L %/% 2L
class(7L %/% 2L)
bitwAnd(12L, 10L)
strtoi("1010", base = 2)
