# Rscript /usr/share/r/examples/hello.R [name]
args <- commandArgs(trailingOnly = TRUE)
who <- if (length(args)) args[1] else "exs"
cat(sprintf("Hello, %s! (R %s.%s)\n", who, R.version$major, R.version$minor))
