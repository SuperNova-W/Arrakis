args <- commandArgs(trailingOnly = TRUE)
if (length(args) != 2) stop("usage: Rscript plot_watermark_tradeoff.R DATA.tsv OUTPUT.svg")
data <- read.delim(args[[1]], header = TRUE, sep = "\t", quote = "", stringsAsFactors = FALSE,
                   na.strings = c("null", "NA", ""))
data$completeness_pct <- data$unique_occurrence_completeness_pct
data <- data[is.finite(data$completeness_pct) & is.finite(data$trace_p99_s), ]
if (!nrow(data)) stop("no complete sweep points to plot")
svg(args[[2]], width = 10, height = 6, pointsize = 10)
par(mar = c(5, 5, 4, 2))
xlim <- range(data$trace_p99_s)
if (diff(xlim) == 0) xlim <- xlim + c(-0.05, 0.05)
plot(NA, xlim = xlim, ylim = c(0, 100), xlab = "p99 trace finalization delay (seconds)",
     ylab = "Input occurrence completeness before end-of-source progress (%)",
     main = "Synthetic watermark tradeoff", sub = "Offline receive trace; virtual timeline; no pacing or live capture")
grid(col = "gray85")
cols <- c("fixed-lag" = "#2563eb", "feed-idleness" = "#ea580c")
for (policy in names(cols)) {
  x <- data[data$policy == policy, ]
  if (nrow(x)) {
    x <- x[order(x$trace_p99_s), ]
    lines(x$trace_p99_s, x$completeness_pct, type = "b", pch = if (policy == "fixed-lag") 16 else 17,
          lwd = 2, col = cols[[policy]])
  }
}
legend("bottomright", legend = c("fixed event-time lag", "feed-idleness promotion"),
       col = unname(cols), lty = 1, pch = c(16, 17), bty = "n")
dev.off()
