#!/usr/bin/perl
# Counts the words in files (or standard input) and prints the most common.
#   perl wordfreq.pl file.txt        cat file | perl wordfreq.pl
use strict;
use warnings;

my $top = 10;
my %count;
while (my $line = <>) {
    $count{lc $1}++ while $line =~ /([A-Za-z']+)/g;
}
my @words = sort { $count{$b} <=> $count{$a} || $a cmp $b } keys %count;
splice(@words, $top) if @words > $top;
printf "%-12s %5d\n", $_, $count{$_} for @words;
