# A small data analysis: a data frame, a summary, a table and a model by hand
set.seed(7)
scores <- data.frame(student = paste0("s", 1:8),
                     group = rep(c("a", "b"), 4),
                     hours = c(2, 4, 6, 8, 3, 5, 7, 9),
                     stringsAsFactors = FALSE)
scores$mark <- round(40 + 5 * scores$hours + rnorm(8, sd = 3))
print(scores)
summary(scores$mark)
tapply(scores$mark, scores$group, mean)
fit <- cor(scores$hours, scores$mark)
slope <- fit * sd(scores$mark) / sd(scores$hours)
cat(sprintf("correlation %.3f, about %.1f marks per hour\n", fit, slope))
table(scores$mark >= 70)
