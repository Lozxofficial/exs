# The part of R's base library that is written in R. Loaded into the base
# environment when R starts. Regenerate prelude.c with r/mkprelude.py.

match.fun <- function(FUN, descend = TRUE) {
    if (is.function(FUN)) return(FUN)
    if (!(is.character(FUN) && length(FUN) == 1L || is.symbol(FUN)))
        stop(gettextf("'%s' is not a function, character or symbol", deparse(substitute(FUN))))
    get(as.character(FUN), mode = "function", envir = parent.frame(2))
}

sapply <- function(X, FUN, ..., simplify = TRUE, USE.NAMES = TRUE) {
    FUN <- match.fun(FUN)
    answer <- lapply(X = X, FUN = FUN, ...)
    if (USE.NAMES && is.character(X) && is.null(names(answer))) names(answer) <- X
    if (!isFALSE(simplify) && length(answer)) simplify2array(answer) else answer
}

mapply <- function(FUN, ..., MoreArgs = NULL, SIMPLIFY = TRUE, USE.NAMES = TRUE) {
    FUN <- match.fun(FUN)
    dots <- list(...)
    lens <- vapply(dots, length, 1L, USE.NAMES = FALSE)
    n <- if (length(dots)) max(lens) else 0L
    if (n && any(lens == 0L)) stop("zero-length inputs cannot be mixed with those of non-zero length")
    answer <- vector("list", n)
    for (i in seq_len(n)) {
        args <- lapply(dots, function(d) d[[(i - 1L) %% length(d) + 1L]])
        answer[i] <- list(do.call(FUN, c(args, MoreArgs)))
    }
    if (USE.NAMES && length(dots)) {
        if (is.null(names1 <- names(dots[[1L]])) && is.character(dots[[1L]])) names(answer) <- dots[[1L]]
        else if (!is.null(names1)) names(answer) <- names1
    }
    if (!isFALSE(SIMPLIFY) && length(answer)) simplify2array(answer) else answer
}

Map <- function(f, ...) {
    f <- match.fun(f)
    mapply(FUN = f, ..., SIMPLIFY = FALSE)
}

Filter <- function(f, x) {
    f <- match.fun(f)
    ind <- as.logical(unlist(lapply(x, f)))
    x[which(ind)]
}

Position <- function(f, x, right = FALSE, nomatch = NA_integer_) {
    f <- match.fun(f)
    ind <- seq_along(x)
    if (right) ind <- rev(ind)
    for (i in ind) if (f(x[[i]])) return(i)
    nomatch
}

Find <- function(f, x, right = FALSE, nomatch = NULL) {
    f <- match.fun(f)
    if ((pos <- Position(f, x, right, nomatch = 0L)) > 0L) x[[pos]] else nomatch
}

Reduce <- function(f, x, init, right = FALSE, accumulate = FALSE, simplify = TRUE) {
    mis <- missing(init)
    len <- length(x)
    if (len == 0L) return(if (mis) NULL else init)
    f <- match.fun(f)
    if (!is.vector(x) || is.object(x)) x <- as.list(x)
    ind <- seq_len(len)
    if (mis) {
        if (right) { init <- x[[len]]; ind <- ind[-len] }
        else { init <- x[[1L]]; ind <- ind[-1L] }
    }
    if (!accumulate) {
        if (right) { for (i in rev(ind)) init <- f(x[[i]], init) }
        else { for (i in ind) init <- f(init, x[[i]]) }
        return(init)
    }
    len <- length(ind) + 1L
    out <- vector("list", len)
    if (mis) {
        if (right) {
            out[[len]] <- init
            for (i in rev(ind)) { init <- f(x[[i]], init); out[[i]] <- init }
        } else {
            out[[1L]] <- init
            for (i in ind) { init <- f(init, x[[i]]); out[[i]] <- init }
        }
    } else {
        if (right) {
            out[[len]] <- init
            for (i in rev(ind)) { init <- f(x[[i]], init); out[[i]] <- init }
        } else {
            for (i in ind) { out[[i]] <- init; init <- f(init, x[[i]]) }
            out[[len]] <- init
        }
    }
    if (simplify && all(lengths(out) == 1L)) out <- unlist(out, recursive = FALSE)
    out
}

Negate <- function(f) {
    f <- match.fun(f)
    function(...) !f(...)
}

lengths <- function(x, use.names = TRUE) {
    r <- vapply(x, function(e) length(e), 1L, USE.NAMES = FALSE)
    if (use.names && !is.null(names(x))) names(r) <- names(x)
    r
}

ifelse <- function(test, yes, no) {
    if (!is.logical(test)) {
        a <- attributes(test)
        test <- as.logical(test)
        if (!is.null(a)) attributes(test) <- a[intersect(names(a), c("names", "dim", "dimnames"))]
    }
    ans <- test
    len <- length(ans)
    ypos <- which(test)
    npos <- which(!test)
    if (length(ypos) > 0L) ans[ypos] <- rep(yes, length.out = len)[ypos]
    if (length(npos) > 0L) ans[npos] <- rep(no, length.out = len)[npos]
    ans
}

stopifnot <- function(...) {
    exprs <- as.list(substitute(list(...)))[-1L]
    nms <- names(exprs)
    for (i in seq_along(exprs)) {
        r <- eval(exprs[[i]], parent.frame())
        if (!(is.logical(r) && !anyNA(r) && all(r))) {
            msg <- if (!is.null(nms) && nzchar(nms[i])) nms[i] else {
                d <- deparse(exprs[[i]])
                if (length(d) > 1L) d <- paste(d[1L], "....")
                if (is.null(r) || length(r) != 1L) sprintf("%s are not all TRUE", d)
                else sprintf("%s is not TRUE", d)
            }
            stop(simpleError(msg, call = sys.call(-1L)))
        }
    }
    invisible()
}

nzchar <- function(x, keepNA = FALSE) {
    r <- nchar(as.character(x)) > 0L
    if (!keepNA) r[is.na(x)] <- TRUE
    r
}

all.equal <- function(target, current, ..., tolerance = 1.5e-8, check.attributes = TRUE) {
    if (is.numeric(target) && is.numeric(current)) {
        if (length(target) != length(current))
            return(paste0("Lengths (", length(target), ", ", length(current), ") differ"))
        if (check.attributes && !identical(names(target), names(current)) && !is.null(names(target)))
            return("names for target but not for current")
        target <- as.vector(target); current <- as.vector(current)
        out <- is.na(target)
        if (any(out != is.na(current)))
            return(paste("'is.NA' value mismatch:", sum(is.na(current)), "in current", sum(out), "in target"))
        target <- target[!out]; current <- current[!out]
        if (length(target) == 0L) return(TRUE)
        xy <- sum(abs(target - current)) / length(target)
        what <- "relative"
        xn <- sum(abs(target)) / length(target)
        if (is.finite(xn) && xn > tolerance) xy <- xy / xn else what <- "absolute"
        if (is.na(xy) || xy > tolerance)
            return(paste("Mean", what, "difference:", format(xy)))
        return(TRUE)
    }
    if (identical(target, current)) return(TRUE)
    if (is.character(target) && is.character(current)) {
        if (length(target) != length(current))
            return(paste0("Lengths (", length(target), ", ", length(current), ") differ"))
        ne <- sum(target != current, na.rm = TRUE)
        return(paste0(ne, " string mismatch", if (ne > 1L) "es" else ""))
    }
    if (is.list(target) && is.list(current)) {
        if (length(target) != length(current))
            return(paste0("Length mismatch: comparison on first ", min(length(target), length(current)), " components"))
        msgs <- character()
        for (i in seq_along(target)) {
            r <- all.equal(target[[i]], current[[i]], tolerance = tolerance)
            if (!isTRUE(r)) msgs <- c(msgs, paste0("Component ", i, ": ", r))
        }
        return(if (length(msgs)) msgs else TRUE)
    }
    if (typeof(target) != typeof(current))
        return(paste0("Modes: ", mode(target), ", ", mode(current)))
    "objects differ"
}

setNames <- function(object = nm, nm) {
    names(object) <- nm
    object
}

unname <- function(obj, force = FALSE) {
    if (!is.null(names(obj))) names(obj) <- NULL
    if (!is.null(dimnames(obj)) && (force || !is.data.frame(obj))) dimnames(obj) <- NULL
    obj
}

nrow <- function(x) dim(x)[1L]
ncol <- function(x) dim(x)[2L]
NROW <- function(x) if (length(d <- dim(x))) d[1L] else length(x)
NCOL <- function(x) if (length(d <- dim(x)) > 1L) d[2L] else 1L

rownames <- function(x, do.NULL = TRUE, prefix = "row") {
    if (is.data.frame(x)) return(as.character(attr(x, "row.names")))
    dn <- dimnames(x)
    if (!is.null(dn[[1L]])) dn[[1L]] else NULL
}
colnames <- function(x, do.NULL = TRUE, prefix = "col") {
    if (is.data.frame(x)) return(names(x))
    dn <- dimnames(x)
    if (!is.null(dn[[2L]])) dn[[2L]] else NULL
}
`rownames<-` <- function(x, value) {
    if (is.data.frame(x)) {
        attr(x, "row.names") <- if (is.null(value)) seq_len(nrow(x)) else value
        return(x)
    }
    dn <- dimnames(x)
    if (is.null(dn)) dn <- list(NULL, NULL)
    dn[1L] <- list(if (is.null(value)) NULL else as.character(value))
    dimnames(x) <- dn
    x
}
`colnames<-` <- function(x, value) {
    if (is.data.frame(x)) {
        names(x) <- value
        return(x)
    }
    dn <- dimnames(x)
    if (is.null(dn)) dn <- list(NULL, NULL)
    dn[2L] <- list(if (is.null(value)) NULL else as.character(value))
    dimnames(x) <- dn
    x
}
row.names <- function(x) rownames(x)
`row.names<-` <- function(x, value) `rownames<-`(x, value)

head <- function(x, n = 6L, ...) {
    if (is.data.frame(x) || is.matrix(x)) {
        nr <- nrow(x)
        n <- if (n < 0L) max(nr + n, 0L) else min(n, nr)
        return(x[seq_len(n), , drop = FALSE])
    }
    len <- length(x)
    n <- if (n < 0L) max(len + n, 0L) else min(n, len)
    x[seq_len(n)]
}

tail <- function(x, n = 6L, ...) {
    if (is.data.frame(x) || is.matrix(x)) {
        nr <- nrow(x)
        n <- if (n < 0L) max(nr + n, 0L) else min(n, nr)
        sel <- seq.int(to = nr, length.out = n)
        r <- x[sel, , drop = FALSE]
        if (is.matrix(x) && is.null(rownames(x)) && n > 0L) rownames(r) <- paste0("[", sel, ",]")
        return(r)
    }
    len <- length(x)
    n <- if (n < 0L) max(len + n, 0L) else min(n, len)
    if (n == 0L) return(x[0L])
    x[seq.int(to = len, length.out = n)]
}

append <- function(x, values, after = length(x)) {
    lengx <- length(x)
    if (!after) c(values, x)
    else if (after >= lengx) c(x, values)
    else c(x[1L:after], values, x[(after + 1L):lengx])
}

rev.default <- function(x) if (length(x)) x[length(x):1L] else x

union <- function(x, y) unique(c(as.vector(x), as.vector(y)))
intersect <- function(x, y) {
    x <- as.vector(x); y <- as.vector(y)
    unique(c(x[x %in% y], y[0L]))
}
setdiff <- function(x, y) {
    x <- as.vector(x); y <- as.vector(y)
    unique(if (length(x) || length(y)) x[!(x %in% y)] else x)
}
is.element <- function(el, table) match(el, table, 0L) > 0L

toString <- function(x, ...) UseMethod("toString")
toString.default <- function(x, sep = ", ", ...) paste(x, collapse = sep)

noquote <- function(obj, right = FALSE) {
    if (!inherits(obj, "noquote")) class(obj) <- c(attr(obj, "class"), if (right) c(right = "noquote") else "noquote")
    obj
}

diff <- function(x, lag = 1L, differences = 1L, ...) {
    r <- unclass(x)
    for (d in seq_len(differences)) {
        n <- length(r)
        if (lag >= n) return(r[0L])
        r <- r[-seq_len(lag)] - r[seq_len(n - lag)]
    }
    r
}

outer <- function(X, Y, FUN = "*", ...) {
    FUN <- match.fun(FUN)
    dX <- length(X); dY <- length(Y)
    robj <- FUN(rep(X, times = dY), rep(Y, each = dX), ...)
    dim(robj) <- c(dX, dY)
    if (!is.null(names(X)) || !is.null(names(Y))) dimnames(robj) <- list(names(X), names(Y))
    robj
}
`%o%` <- function(X, Y) outer(X, Y)

crossprod <- function(x, y = x) t(x) %*% y

apply <- function(X, MARGIN, FUN, ..., simplify = TRUE) {
    FUN <- match.fun(FUN)
    if (is.data.frame(X)) X <- as.matrix(X)
    d <- dim(X)
    if (is.null(d)) stop("dim(X) must have a positive length")
    dn <- dimnames(X)
    if (is.character(MARGIN)) MARGIN <- match(MARGIN, names(dn))
    n <- d[MARGIN]
    res <- vector("list", n)
    for (i in seq_len(n)) {
        v <- if (MARGIN == 1L) X[i, ] else X[, i]
        r <- FUN(v, ...)
        res[i] <- list(r)
    }
    names(res) <- dn[[MARGIN]]
    if (!simplify) return(res)
    lens <- lengths(res, use.names = FALSE)
    if (n > 0L && all(lens == 1L)) {
        out <- unlist(res, use.names = FALSE)
        names(out) <- dn[[MARGIN]]
        return(out)
    }
    if (n > 0L && all(lens == lens[1L]) && lens[1L] > 0L) {
        out <- unlist(res, use.names = FALSE)
        dim(out) <- c(lens[1L], n)
        rn <- names(res[[1L]])
        if (!is.null(rn) || !is.null(dn[[MARGIN]])) dimnames(out) <- list(rn, dn[[MARGIN]])
        return(out)
    }
    res
}

factor <- function(x = character(), levels, labels = levels, exclude = NA, ordered = FALSE) {
    if (is.null(x)) x <- character()
    nx <- names(x)
    if (missing(levels)) {
        y <- unique(x)
        levels <- sort(y)
    }
    if (is.factor(x)) x <- as.character(x)
    levels <- levels[!is.na(levels)]
    f <- match(as.character(x), as.character(levels))
    if (!is.null(nx)) names(f) <- nx
    if (missing(labels)) labels <- as.character(levels)
    else if (length(labels) == 1L && length(levels) > 1L) labels <- paste0(labels, seq_along(levels))
    attr(f, "levels") <- as.character(labels)
    class(f) <- if (ordered) c("ordered", "factor") else "factor"
    f
}
as.factor <- function(x) if (is.factor(x)) x else factor(x)
ordered <- function(x, ...) factor(x, ..., ordered = TRUE)
as.character.factor <- function(x, ...) levels(x)[as.integer(x)]
as.vector.factor <- function(x, mode = "any") levels(x)[as.integer(x)]
format.factor <- function(x, ...) format(structure(as.character(x), names = names(x)), ...)
droplevels <- function(x, ...) factor(as.character(x), levels = levels(x)[levels(x) %in% as.character(x)])

table <- function(..., dnn = NULL, useNA = "no") {
    args <- list(...)
    exprs <- as.list(substitute(list(...)))[-1L]
    if (length(args) == 1L && is.list(args[[1L]])) {
        args <- args[[1L]]
        nms <- names(args)
    } else {
        nms <- names(args)
        if (is.null(nms)) nms <- rep("", length(args))
        for (i in seq_along(args))
            if (!nzchar(nms[i]) && is.symbol(exprs[[i]])) nms[i] <- as.character(exprs[[i]])
    }
    if (!is.null(dnn)) nms <- dnn
    fs <- lapply(args, as.factor)
    dims <- vapply(fs, nlevels, 1L, USE.NAMES = FALSE)
    dn <- lapply(fs, levels)
    names(dn) <- if (is.null(nms)) rep("", length(fs)) else nms
    counts <- integer(prod(dims))
    n <- length(fs[[1L]])
    idx <- rep(1L, n)
    mult <- 1L
    ok <- rep(TRUE, n)
    for (k in seq_along(fs)) {
        codes <- as.integer(fs[[k]])
        ok <- ok & !is.na(codes)
        idx <- idx + (codes - 1L) * mult
        mult <- mult * dims[k]
    }
    counts <- tabulate(idx[ok], prod(dims))
    y <- array(counts, dim = dims, dimnames = dn)
    class(y) <- "table"
    y
}

print.table <- function(x, ...) {
    d <- dim(x)
    dn <- dimnames(x)
    if (length(d) == 1L) {
        nm <- names(dn)
        cat(if (is.null(nm)) "" else nm, "\n", sep = "")
        if (d == 0L) { cat("< table of extent 0 >\n"); return(invisible(x)) }
        v <- as.vector(unclass(x))
        names(v) <- dn[[1L]]
        print.default(v, ...)
    } else if (length(d) == 2L) {
        m <- unclass(x)
        rn <- dn[[1L]]; cn <- dn[[2L]]
        dnn <- names(dn)
        if (is.null(dnn)) dnn <- c("", "")
        cells <- format(as.vector(m))
        colw <- pmax(nchar(cn), max(c(0L, nchar(cells))))
        roww <- max(nchar(c(dnn[1L], rn)))
        pad <- function(s, w, left = FALSE) formatC(s, width = if (left) -w else w)
        cat(pad(dnn[1L], roww, TRUE), " ", dnn[2L], "\n", sep = "")
        cat(pad(dnn[1L], roww, TRUE), paste0(" ", pad(cn, colw), collapse = ""), "\n", sep = "")
        for (i in seq_along(rn)) {
            row <- cells[seq(i, by = length(rn), length.out = length(cn))]
            cat(pad(rn[i], roww, TRUE), paste0(" ", pad(row, colw), collapse = ""), "\n", sep = "")
        }
    } else print.default(unclass(x))
    invisible(x)
}

split <- function(x, f, drop = FALSE, ...) {
    f <- as.factor(f)
    lv <- levels(f)
    codes <- as.integer(f)
    res <- vector("list", length(lv))
    for (i in seq_along(lv)) {
        sel <- which(codes == i)
        res[[i]] <- if (is.data.frame(x)) x[sel, , drop = FALSE] else x[sel]
    }
    names(res) <- lv
    res
}

unsplit <- function(value, f) {
    f <- as.factor(f)
    x <- vector(typeof(value[[1L]]), length(f))
    for (i in seq_along(value)) x[as.integer(f) == i] <- value[[i]]
    x
}

tapply <- function(X, INDEX, FUN = NULL, ..., simplify = TRUE) {
    FUN <- match.fun(FUN)
    groups <- split(X, INDEX)
    ans <- lapply(groups, FUN, ...)
    if (simplify && all(lengths(ans) == 1L)) {
        r <- unlist(ans, use.names = FALSE)
        dim(r) <- length(r)
        dimnames(r) <- list(names(groups))
        return(r)
    }
    ans
}

aggregate <- function(x, by, FUN, ...) {
    FUN <- match.fun(FUN)
    g <- as.factor(by[[1L]])
    res <- data.frame(levels(g), stringsAsFactors = FALSE)
    names(res) <- names(by)[1L]
    for (nm in names(x)) {
        res[[nm]] <- unname(sapply(split(x[[nm]], g), FUN, ...))
    }
    res
}

sample <- function(x, size, replace = FALSE, prob = NULL) {
    if (length(x) == 1L && is.numeric(x) && is.finite(x) && x >= 1) {
        if (missing(size)) size <- x
        sample.int(x, size, replace, prob)
    } else {
        if (missing(size)) size <- length(x)
        x[sample.int(length(x), size, replace, prob)]
    }
}

with <- function(data, expr, ...) eval(substitute(expr), data, enclos = parent.frame())
within <- function(data, expr, ...) {
    e <- list2env(as.list(data), parent = parent.frame())
    eval(substitute(expr), e)
    l <- as.list(e)
    for (nm in names(l)) data[[nm]] <- l[[nm]]
    data
}

list2env <- function(x, envir = NULL, parent = parent.frame()) {
    if (is.null(envir)) envir <- new.env(parent = parent)
    nms <- names(x)
    for (i in seq_along(x)) assign(nms[i], x[[i]], envir = envir)
    envir
}
as.list.environment <- function(x, all.names = FALSE, sorted = FALSE, ...) {
    nms <- ls(x, all.names = all.names)
    mget(nms, envir = x)
}

modifyList <- function(x, val, ...) {
    xnames <- names(x)
    vnames <- names(val)
    vnames <- vnames[nzchar(vnames)]
    for (v in vnames) {
        if (v %in% xnames && is.list(x[[v]]) && is.list(val[[v]]))
            x[[v]] <- modifyList(x[[v]], val[[v]])
        else x[[v]] <- val[[v]]
    }
    x
}

mean.default <- function(x, ...) mean(unclass(x), ...)
weighted.mean <- function(x, w, ..., na.rm = FALSE) {
    if (missing(w)) return(mean(x, na.rm = na.rm))
    if (na.rm) { keep <- !is.na(x); x <- x[keep]; w <- w[keep] }
    sum(x * w) / sum(w)
}
scale <- function(x, center = TRUE, scale = TRUE) {
    x <- as.matrix(x)
    for (j in seq_len(ncol(x))) {
        col <- x[, j]
        if (isTRUE(center)) col <- col - mean(col)
        if (isTRUE(scale)) col <- col / sqrt(sum(col^2) / max(1, length(col) - 1L))
        x[, j] <- col
    }
    x
}
cumall <- function(x) cumsum(!x) == 0L
rowsum <- function(x, group, ...) tapply(x, group, sum)
prop.table <- function(x, margin = NULL) x / sum(x)
proportions <- prop.table
rapply <- function(object, f, how = "unlist", ...) {
    r <- lapply(object, function(e) if (is.list(e)) rapply(e, f, how = "list", ...) else f(e, ...))
    if (how == "unlist") unlist(r) else r
}
max.col <- function(m) apply(m, 1L, which.max)

cut <- function(x, breaks, labels = NULL, include.lowest = FALSE, right = TRUE, ...) {
    if (length(breaks) == 1L) {
        rx <- range(x, na.rm = TRUE)
        dx <- diff(rx)
        if (dx == 0) dx <- abs(rx[1L])
        breaks <- seq(rx[1L], rx[2L], length.out = breaks + 1L)
        breaks[c(1L, length(breaks))] <- c(rx[1L] - dx / 1000, rx[2L] + dx / 1000)
    }
    breaks <- sort(breaks)
    nb <- length(breaks)
    if (is.null(labels)) {
        fb <- formatC(breaks, digits = 3, width = 1, format = "g")
        labels <- if (right) paste0("(", fb[-nb], ",", fb[-1L], "]") else paste0("[", fb[-nb], ",", fb[-1L], ")")
        if (include.lowest) {
            if (right) substr(labels[1L], 1L, 1L) <- "["
            else substring(labels[nb - 1L], nchar(labels[nb - 1L])) <- "]"
        }
    }
    codes <- rep(NA_integer_, length(x))
    for (i in seq_len(nb - 1L)) {
        lo <- breaks[i]; hi <- breaks[i + 1L]
        inside <- if (right) x > lo & x <= hi else x >= lo & x < hi
        if (include.lowest) {
            if (right && i == 1L) inside <- inside | x == lo
            if (!right && i == nb - 1L) inside <- inside | x == hi
        }
        codes[!is.na(inside) & inside] <- i
    }
    structure(codes, levels = as.character(labels), class = "factor")
}

findInterval <- function(x, vec, ...) vapply(x, function(v) sum(vec <= v), 1L)

summary <- function(object, ...) UseMethod("summary")
summary.default <- function(object, ..., digits) {
    if (is.factor(object)) return(summary.factor(object, ...))
    if (is.character(object)) {
        value <- c(Length = as.character(length(object)), Class = "character", Mode = "character")
        class(value) <- c("summaryDefault", "table")
        return(value)
    }
    if (is.logical(object)) {
        tb <- table(factor(object, levels = c(FALSE, TRUE)))
        value <- c(Mode = "logical", "FALSE" = as.character(tb[[1L]]), "TRUE" = as.character(tb[[2L]]))
        value <- value[c(TRUE, tb > 0L)]
        class(value) <- c("summaryDefault", "table")
        return(value)
    }
    nas <- is.na(object)
    obj <- object[!nas]
    qq <- quantile(obj, names = FALSE)
    qq <- c(qq[1L:3L], mean(obj), qq[4L:5L])
    names(qq) <- c("Min.", "1st Qu.", "Median", "Mean", "3rd Qu.", "Max.")
    if (any(nas)) qq <- c(qq, "NA's" = sum(nas))
    class(qq) <- c("summaryDefault", "table")
    qq
}
summary.factor <- function(object, ...) {
    tb <- tabulate(as.integer(object), nlevels(object))
    names(tb) <- levels(object)
    tb
}
summary.data.frame <- function(object, ...) {
    for (nm in names(object)) {
        cat(nm, "\n")
        print(summary(object[[nm]]))
    }
    invisible(NULL)
}
format.summaryDefault <- function(x, digits = max(3L, getOption("digits") - 3L), ...) {
    xx <- unclass(x)
    if (is.character(xx)) return(xx)
    m <- match("NA's", names(xx))
    xx <- if (is.na(m)) format(zapsmall(xx, digits + 1L), digits = digits)
          else c(format(zapsmall(xx[-m], digits + 1L), digits = digits), "NA's" = as.character(xx[m]))
    xx
}
print.summaryDefault <- function(x, digits = max(3L, getOption("digits") - 3L), quote = FALSE, ...) {
    xx <- format.summaryDefault(x, digits = digits)
    print.default(xx, quote = quote)
    invisible(x)
}
zapsmall <- function(x, digits = getOption("digits")) {
    if (length(digits) == 0L) stop("invalid 'digits'")
    if (all(ina <- is.na(x)) || is.complex(x)) return(x)
    mx <- max(abs(x[!ina]))
    round(x, digits = if (mx > 0) max(0L, digits - as.numeric(ceiling(log10(mx)))) else digits)
}
is.complex <- function(x) FALSE

# --- data frames ---
data.frame <- function(..., row.names = NULL, check.names = TRUE, stringsAsFactors = FALSE) {
    args <- list(...)
    exprs <- as.list(substitute(list(...)))[-1L]
    nms <- names(args)
    if (is.null(nms)) nms <- rep("", length(args))
    cols <- list()
    cn <- character()
    for (i in seq_along(args)) {
        a <- args[[i]]
        if (is.data.frame(a) || (is.list(a) && !is.object(a))) {
            for (j in seq_along(a)) { cols[[length(cols) + 1L]] <- a[[j]]; cn <- c(cn, names(a)[j]) }
        } else if (is.matrix(a)) {
            mcn <- colnames(a)
            for (j in seq_len(ncol(a))) {
                cols[[length(cols) + 1L]] <- a[, j]
                cn <- c(cn, if (!is.null(mcn)) mcn[j] else if (nzchar(nms[i])) paste0(nms[i], ".", j) else paste0("X", j))
            }
        } else {
            cols[[length(cols) + 1L]] <- a
            cn <- c(cn, if (nzchar(nms[i])) nms[i] else paste(deparse(exprs[[i]]), collapse = ""))
        }
    }
    n <- if (length(cols)) max(vapply(cols, length, 1L, USE.NAMES = FALSE)) else 0L
    for (i in seq_along(cols)) {
        v <- cols[[i]]
        if (length(v) != n) {
            if (length(v) == 0L || n %% length(v) != 0L)
                stop(gettextf("arguments imply differing number of rows: %s", paste(unique(vapply(cols, length, 1L)), collapse = ", ")))
            v <- rep(v, length.out = n)
        }
        if (stringsAsFactors && is.character(v)) v <- factor(v)
        if (!is.null(names(v)) && is.null(row.names) && !is.factor(v)) {
            if (i == 1L) row.names <- names(v)
            names(v) <- NULL
        }
        cols[[i]] <- v
    }
    if (check.names) cn <- make.unique(make.names(cn))
    names(cols) <- cn
    attr(cols, "row.names") <- if (is.null(row.names)) seq_len(n) else row.names
    class(cols) <- "data.frame"
    cols
}

make.unique <- function(names, sep = ".") {
    seen <- character()
    out <- names
    cnt <- list()
    for (i in seq_along(names)) {
        nm <- names[i]
        if (nm %in% seen) {
            k <- 1L
            while (paste0(nm, sep, k) %in% c(seen, names)) k <- k + 1L
            out[i] <- paste0(nm, sep, k)
        }
        seen <- c(seen, out[i])
    }
    out
}

as.data.frame <- function(x, ...) {
    if (is.data.frame(x)) return(x)
    if (is.matrix(x)) {
        cn <- colnames(x)
        if (is.null(cn)) cn <- paste0("V", seq_len(ncol(x)))
        l <- lapply(seq_len(ncol(x)), function(j) x[, j])
        names(l) <- cn
        df <- do.call(data.frame, l)
        if (!is.null(rownames(x))) attr(df, "row.names") <- rownames(x)
        return(df)
    }
    if (is.list(x)) return(do.call(data.frame, x))
    data.frame(x = x)
}

is.data.frame <- function(x) inherits(x, "data.frame")

dim.data.frame <- function(x) c(length(attr(x, "row.names")), length(unclass(x)))

`[.data.frame` <- function(x, i, j, drop = if (missing(i)) TRUE else length(cols) == 1L) {
    nargs_ <- nargs() - !missing(drop)
    rn <- attr(x, "row.names")
    l <- unclass(x)
    attr(l, "row.names") <- NULL
    if (nargs_ < 3L) {
        # list-style: x[j]
        if (missing(i)) return(x)
        cols <- i
        if (is.logical(cols)) cols <- which(rep(cols, length.out = length(l)))
        if (is.character(cols)) {
            bad <- !(cols %in% names(l))
            if (any(bad)) stop("undefined columns selected")
        }
        r <- l[cols]
        attr(r, "row.names") <- rn
        class(r) <- "data.frame"
        return(r)
    }
    cols <- if (missing(j)) seq_along(l) else j
    if (is.logical(cols)) cols <- which(rep(cols, length.out = length(l)))
    if (is.character(cols) && any(!(cols %in% names(l)))) stop("undefined columns selected")
    l <- l[cols]
    if (!missing(i)) {
        rows <- i
        if (is.character(rows)) rows <- match(rows, as.character(rn))
        if (is.logical(rows)) rows <- which(rep(rows, length.out = length(rn)))
        if (is.numeric(rows) && any(rows < 0, na.rm = TRUE)) rows <- seq_along(rn)[rows]
        for (k in seq_along(l)) l[[k]] <- l[[k]][rows]
        rn <- rn[rows]
        if (is.numeric(rn) && anyDuplicated(rn)) rn <- make.unique(as.character(rn))
    }
    if (drop && length(l) == 1L) return(l[[1L]])
    attr(l, "row.names") <- rn
    class(l) <- "data.frame"
    l
}

`[<-.data.frame` <- function(x, i, j, value) {
    nargs_ <- nargs()
    cl <- oldClass(x)
    rn <- attr(x, "row.names")
    l <- unclass(x)
    attr(l, "row.names") <- NULL
    n <- length(rn)
    if (nargs_ < 4L) {
        cols <- i
        if (is.list(value)) for (k in seq_along(cols)) l[[cols[k]]] <- rep(value[[(k - 1L) %% length(value) + 1L]], length.out = n)
        else for (k in seq_along(cols)) l[[cols[k]]] <- rep(value, length.out = n)
    } else {
        cols <- if (missing(j)) names(l) else j
        rows <- if (missing(i)) seq_len(n) else i
        if (is.logical(rows)) rows <- which(rep(rows, length.out = n))
        for (k in seq_along(cols)) {
            v <- if (is.list(value)) value[[(k - 1L) %% length(value) + 1L]] else value
            col <- l[[cols[k]]]
            if (is.null(col)) col <- rep(NA, n)
            col[rows] <- v
            l[[cols[k]]] <- col
        }
    }
    attr(l, "row.names") <- rn
    class(l) <- cl
    l
}

`$<-.data.frame` <- function(x, name, value) {
    cl <- oldClass(x)
    n <- length(attr(x, "row.names"))
    if (!is.null(value)) {
        if (length(value) != n && n > 0L) {
            if (length(value) == 0L || n %% length(value) != 0L)
                stop(sprintf("replacement has %d rows, data has %d", length(value), n))
            value <- rep(value, length.out = n)
        }
    }
    l <- unclass(x)
    l[[name]] <- value
    class(l) <- cl
    l
}

`[[<-.data.frame` <- function(x, i, value) {
    cl <- oldClass(x)
    n <- length(attr(x, "row.names"))
    if (!is.null(value) && length(value) != n && n > 0L) value <- rep(value, length.out = n)
    l <- unclass(x)
    l[[i]] <- value
    class(l) <- cl
    l
}

format.data.frame <- function(x, ...) {
    l <- lapply(unclass(x), function(col) {
        if (is.factor(col)) col <- as.character(col)
        if (is.character(col)) { r <- col; r[is.na(r)] <- "<NA>"; r }
        else if (is.list(col)) vapply(col, function(e) paste(format(e), collapse = ", "), "")
        else format(col, ...)
    })
    l
}

print.data.frame <- function(x, ..., digits = NULL, quote = FALSE, right = TRUE, row.names = TRUE) {
    n <- length(attr(x, "row.names"))
    if (length(x) == 0L) {
        cat(sprintf("data frame with 0 columns and %d rows\n", n))
        return(invisible(x))
    }
    if (n == 0L) {
        cat("[1]", names(x), "\n")
        cat("<0 rows> (or 0-length row.names)\n")
        return(invisible(x))
    }
    cols <- format.data.frame(x, digits = digits)
    rn <- as.character(attr(x, "row.names"))
    if (!row.names) rn <- rep("", n)
    rw <- max(nchar(rn))
    nms <- names(x)
    widths <- integer(length(cols))
    for (k in seq_along(cols)) widths[k] <- max(nchar(nms[k]), nchar(cols[[k]]))
    width <- getOption("width", 80L)
    start <- 1L
    while (start <= length(cols)) {
        end <- start
        used <- rw + 1L + widths[start]
        while (end < length(cols) && used + 1L + widths[end + 1L] <= width) {
            end <- end + 1L
            used <- used + 1L + widths[end]
        }
        ks <- start:end
        hdr <- formatC("", width = rw)
        for (k in ks) hdr <- paste0(hdr, " ", formatC(nms[k], width = widths[k]))
        cat(hdr, "\n", sep = "")
        for (r in seq_len(n)) {
            line <- formatC(rn[r], width = -rw)
            for (k in ks) {
                cell <- cols[[k]][r]
                line <- paste0(line, " ", if (right) formatC(cell, width = widths[k]) else formatC(cell, width = -widths[k]))
            }
            cat(line, "\n", sep = "")
        }
        start <- end + 1L
    }
    invisible(x)
}

rbind.data.frame <- function(..., deparse.level = 1) {
    dfs <- list(...)
    dfs <- dfs[!vapply(dfs, is.null, NA)]
    first <- dfs[[1L]]
    nms <- names(first)
    out <- lapply(nms, function(nm) do.call(c, lapply(dfs, function(d) {
        v <- d[[nm]]
        if (is.factor(v)) as.character(v) else v
    })))
    names(out) <- nms
    n <- length(out[[1L]])
    attr(out, "row.names") <- seq_len(n)
    class(out) <- "data.frame"
    out
}

cbind.data.frame <- function(..., deparse.level = 1) data.frame(...)

merge <- function(x, y, by = intersect(names(x), names(y)), ...) {
    key <- by[1L]
    rows <- list()
    xi <- integer(); yi <- integer()
    for (a in seq_len(nrow(x))) for (b in seq_len(nrow(y)))
        if (identical(x[[key]][a], y[[key]][b])) { xi <- c(xi, a); yi <- c(yi, b) }
    res <- x[xi, , drop = FALSE]
    for (nm in setdiff(names(y), by)) res[[nm]] <- y[[nm]][yi]
    attr(res, "row.names") <- seq_along(xi)
    o <- order(res[[key]])
    res <- res[o, , drop = FALSE]
    attr(res, "row.names") <- seq_along(xi)
    res
}

subset.data.frame <- function(x, subset, select, ...) {
    r <- if (missing(subset)) rep_len(TRUE, nrow(x)) else {
        e <- substitute(subset)
        r <- eval(e, x, parent.frame())
        r & !is.na(r)
    }
    vars <- if (missing(select)) TRUE else {
        nl <- as.list(seq_along(x))
        names(nl) <- names(x)
        eval(substitute(select), nl, parent.frame())
    }
    x[r, vars, drop = FALSE]
}
subset.default <- function(x, subset, ...) x[subset & !is.na(subset)]
subset <- function(x, ...) UseMethod("subset")

transform <- function(`_data`, ...) {
    e <- eval(substitute(list(...)), `_data`, parent.frame())
    for (nm in names(e)) `_data`[[nm]] <- e[[nm]]
    `_data`
}

str <- function(object, ...) {
    str1 <- function(x, indent) {
        if (is.data.frame(x)) {
            cat("'data.frame':\t", nrow(x), " obs. of  ", length(x), " variable", if (length(x) != 1L) "s", ":\n", sep = "")
            for (nm in names(x)) { cat(indent, "$ ", nm, ":", sep = ""); str1(x[[nm]], paste0(indent, " ..")) }
        } else if (is.factor(x)) {
            lv <- levels(x)
            cat(" Factor w/ ", length(lv), " level", if (length(lv) != 1L) "s", " ",
                paste0("\"", head(lv, 5L), "\"", collapse = ","), if (length(lv) > 5L) ",..", ": ",
                paste(head(as.integer(x), 10L), collapse = " "), if (length(x) > 10L) " ...", "\n", sep = "")
        } else if (is.list(x)) {
            cat("List of ", length(x), "\n", sep = "")
            nms <- names(x)
            if (is.null(nms)) nms <- rep("", length(x))
            for (i in seq_along(x)) { cat(indent, "$ ", nms[i], ":", sep = ""); str1(x[[i]], paste0(indent, " ..")) }
        } else if (is.function(x)) {
            cat("function (", paste(names(formals(x)), collapse = ", "), ")  \n", sep = "")
        } else if (is.null(x)) {
            cat(" NULL\n")
        } else {
            abbr <- switch(typeof(x), double = "num", integer = "int", character = "chr", logical = "logi", typeof(x))
            n <- length(x)
            vals <- head(x, 10L)
            v <- if (is.character(x)) paste0("\"", vals, "\"") else if (is.double(x)) format(vals, digits = 3L) else as.character(vals)
            v <- trimws(v)
            dims <- if (n == 1L) "" else paste0("[1:", n, "] ")
            cat(" ", abbr, " ", dims, paste(v, collapse = " "), if (n > 10L) " ...", "\n", sep = "")
        }
    }
    str1(object, " ")
    invisible()
}


Sys.setlocale <- function(...) "C"
library <- function(...) invisible(NULL)
require <- function(...) invisible(TRUE)
requireNamespace <- function(...) FALSE
print.simple.list <- function(x, ...) print(noquote(cbind(`_` = unlist(x))), ...)
Sys.getpid <- function() 1L
R.version.string <- "R version 4.3.3 (exs)"
R.version <- list(major = "4", minor = "3.3", language = "R", version.string = R.version.string)
pi <- 3.141592653589793
LETTERS <- c("A","B","C","D","E","F","G","H","I","J","K","L","M","N","O","P","Q","R","S","T","U","V","W","X","Y","Z")
letters <- c("a","b","c","d","e","f","g","h","i","j","k","l","m","n","o","p","q","r","s","t","u","v","w","x","y","z")
month.name <- c("January","February","March","April","May","June","July","August","September","October","November","December")
month.abb <- c("Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec")
T <- TRUE
F <- FALSE
.Machine <- list(integer.max = 2147483647L, double.eps = 2.220446049250313e-16, double.xmax = 1.797693134862316e+308,
                 double.xmin = 2.225073858507201e-308)
