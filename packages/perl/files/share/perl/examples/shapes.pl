#!/usr/bin/perl
# Classes, inheritance, overloading and sorting.
use strict;
use warnings;

package Shape;
use overload '""' => sub { $_[0]->describe }, '<=>' => sub { my ($a, $b, $swap) = @_; my $r = $a->area <=> $b->area; $swap ? -$r : $r };
sub new { my ($class, %args) = @_; return bless {%args}, $class }
sub describe { my $s = shift; sprintf "%-9s area %7.2f", ref $s, $s->area }

package Circle;
our @ISA = ('Shape');
sub area { 3.14159265 * $_[0]{r} ** 2 }

package Rect;
our @ISA = ('Shape');
sub area { $_[0]{w} * $_[0]{h} }

package Square;
our @ISA = ('Rect');
sub new { my ($class, %args) = @_; return $class->SUPER::new(w => $args{side}, h => $args{side}) }

package main;

my @shapes = (Circle->new(r => 2), Rect->new(w => 3, h => 5), Square->new(side => 4), Circle->new(r => 1));
print "$_\n" for sort { $a <=> $b } @shapes;
my $total = 0;
$total += $_->area for @shapes;
printf "total area %.2f\n", $total;
