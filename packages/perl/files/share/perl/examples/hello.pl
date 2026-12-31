#!/usr/bin/perl
# The first Perl program: run it with  perl /usr/share/perl/examples/hello.pl
use strict;
use warnings;

my $name = shift // 'exs';
print "Hello, $name!\n";
printf "Perl %s running on %s\n", $^V, $^O;
