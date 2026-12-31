#!/usr/bin/perl
# Builds a nested data structure from text and prints it with Data::Dumper.
use strict;
use warnings;
use Data::Dumper;
use List::Util qw(sum max);

$Data::Dumper::Sortkeys = 1;
$Data::Dumper::Indent = 1;
my %team;
while (my $line = <DATA>) {
    chomp $line;
    my ($team, $name, $score) = split /\s*,\s*/, $line;
    push @{ $team{$team}{players} }, $name;
    $team{$team}{scores}{$name} = $score;
}
for my $t (values %team) {
    my @s = values %{ $t->{scores} };
    $t->{total} = sum(@s);
    $t->{best} = max(@s);
}
print Dumper(\%team);
__DATA__
red, ann, 12
blue, bob, 7
red, cy, 9
blue, dee, 15
