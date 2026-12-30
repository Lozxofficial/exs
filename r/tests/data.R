m <- matrix(1:6, nrow = 2)
m
dim(m)
t(m)
m %*% t(m)
m[2, ]
m[, 2]
m[1, 2]
m * 10
rownames(m) <- c("r1", "r2")
colnames(m) <- c("A", "B", "C")
m
m["r1", "B"]
apply(m, 1, sum)
apply(m, 2, max)
rowSums(m); colMeans(m)
cbind(1:3, 4:6)
rbind(a = 1:2, b = 3:4)
diag(3)
solve(matrix(c(2, 0, 0, 4), 2))
matrix(c(1.5, 2.25, 3, 4), 2, byrow = TRUE)
l <- list(a = 1, b = "x", c = list(d = TRUE))
l
l$c$d
l[["b"]]
length(l)
names(l)
str(l)
unlist(list(a = 1, b = list(c = 2, d = 3)))
f <- factor(c("lo", "hi", "mid", "hi", "lo"), levels = c("lo", "mid", "hi"))
f
levels(f)
as.integer(f)
table(f)
summary(c(1, 2, 3, 4, 100))
x <- c(5, 3, 8, 1)
sort(x); order(x); rank(x)
sort(x, decreasing = TRUE)
rev(sort(c("b", "a", "c")))
which.max(x); which.min(x)
unique(c(1, 2, 2, 3, 1))
duplicated(c(1, 2, 2, 3, 1))
table(c("a", "b", "a", "c", "a"))
tab <- table(c("x", "y", "x"))
names(tab)
tab[["x"]]
df <- data.frame(name = c("Ann", "Bob", "Cy"), age = c(28, 35, 42), stringsAsFactors = FALSE)
df
nrow(df); ncol(df); names(df)
df$age
df[df$age > 30, ]
df[2, "name"]
df$score <- c(1.5, 2.25, 3)
df
mean(df$age)
df[order(-df$age), ]
summary(df$age)
head(1:100)
tail(letters, 3)
seq_along(c("a", "b", "c"))
mat <- matrix(0, 3, 3)
for (i in 1:3) for (j in 1:3) mat[i, j] <- i * j
mat
identical(c(1, 2), c(1, 2))
all.equal(1, 1 + 1e-10)
setdiff(1:5, 2:3); union(1:3, 2:5); intersect(1:5, 3:8)
1:3 %in% c(2, 3)
match(c("b", "z"), letters)
split(1:6, c(1, 2, 1, 2, 1, 2))
tapply(c(10, 20, 30, 40), c("a", "b", "a", "b"), sum)
sapply(split(df$age, df$age > 30), mean)
do.call(rbind, list(1:3, 4:6))
array(1:24, dim = c(2, 3, 4))[2, 3, 4]
nchar(month.name)
vapply(list(1:3, 4:9), length, integer(1))
Reduce(function(a, b) a * b, 1:6)
stack <- c()
stack <- c(stack, 1); stack <- c(stack, 2)
stack[length(stack)]
m2 <- matrix(c(2, 1, 1, 3), 2)
det(m2)
solve(m2, c(1, 2))
