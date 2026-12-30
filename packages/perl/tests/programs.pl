#!/usr/bin/perl
use strict;
use warnings;

# word frequency from __DATA__
my %freq;
while (my $line = <DATA>) {
    chomp $line;
    next unless length $line;
    $freq{lc $_}++ for $line =~ /(\w+)/g;
}
for my $w (sort { $freq{$b} <=> $freq{$a} || $a cmp $b } keys %freq) {
    printf "%-6s %d\n", $w, $freq{$w};
    last if $w eq 'fox';
}

# towers of hanoi
my @moves;
sub hanoi {
    my ($n, $from, $to, $via) = @_;
    return unless $n;
    hanoi($n - 1, $from, $via, $to);
    push @moves, "$from->$to";
    hanoi($n - 1, $via, $to, $from);
}
hanoi(4, 'A', 'C', 'B');
print scalar(@moves), " moves: @moves[0..4] ...\n";

# primes with a sieve
my $max = 100;
my @is = (1) x ($max + 1);
@is[0, 1] = (0, 0);
for my $i (2 .. int(sqrt $max)) {
    next unless $is[$i];
    for (my $j = $i * $i; $j <= $max; $j += $i) { $is[$j] = 0 }
}
my @primes = grep { $is[$_] } 0 .. $max;
print "primes: @primes\n";

# a tiny JSON encoder
sub to_json {
    my ($d) = @_;
    my $r = ref $d;
    if ($r eq 'HASH') { return '{' . join(',', map { "\"$_\":" . to_json($d->{$_}) } sort keys %$d) . '}' }
    if ($r eq 'ARRAY') { return '[' . join(',', map { to_json($_) } @$d) . ']' }
    return 'null' unless defined $d;
    return $d if $d =~ /^-?\d+(\.\d+)?$/;
    (my $s = $d) =~ s/(["\\])/\\$1/g;
    $s =~ s/\n/\\n/g;
    return "\"$s\"";
}
print to_json({ name => "Ann \"A\"", age => 30, tags => ['x', 'y'], none => undef, nested => { ok => 1 } }), "\n";

# a tiny tokenizer + calculator (recursive descent)
sub calc {
    my @tok = $_[0] =~ /\s*(\d+\.?\d*|[-+*\/()])/g;
    my $pos = 0;
    my ($expr, $term, $factor);
    $factor = sub {
        my $t = $tok[$pos++];
        if ($t eq '(') { my $v = $expr->(); $pos++; return $v }
        if ($t eq '-') { return -$factor->() }
        return $t;
    };
    $term = sub {
        my $v = $factor->();
        while ($pos < @tok && $tok[$pos] =~ m{^[*/]$}) {
            my $op = $tok[$pos++];
            my $r = $factor->();
            $v = $op eq '*' ? $v * $r : $v / $r;
        }
        return $v;
    };
    $expr = sub {
        my $v = $term->();
        while ($pos < @tok && $tok[$pos] =~ /^[-+]$/) {
            my $op = $tok[$pos++];
            my $r = $term->();
            $v = $op eq '+' ? $v + $r : $v - $r;
        }
        return $v;
    };
    return $expr->();
}
print "calc: ", calc("2 + 3 * (4 - 1) / 2"), " ", calc("-(2+3)*4"), "\n";

# matrix multiply
my @A = ([1, 2], [3, 4]);
my @B = ([5, 6], [7, 8]);
my @C;
for my $i (0 .. 1) {
    for my $j (0 .. 1) {
        $C[$i][$j] += $A[$i][$_] * $B[$_][$j] for 0 .. 1;
    }
}
print "matrix: ", join(" | ", map { join(",", @$_) } @C), "\n";

# string manipulation
my $text = "the rain in spain stays mainly in the plain";
my $caps = join ' ', map { ucfirst } split / /, $text;
print "$caps\n";
my %letters;
$letters{$_}++ for grep { /\S/ } split //, $text;
my @top = (sort { $letters{$b} <=> $letters{$a} || $a cmp $b } keys %letters)[0 .. 2];
print "top letters: @top\n";
print "palindromes: ", join(",", grep { $_ eq reverse $_ } qw(level hello radar perl noon)), "\n";
my $csv = qq{name,age,city\nAnn,30,Paris\nBob,25,Rome\n};
my @rows = map { [split /,/] } split /\n/, $csv;
my @hdr = @{ shift @rows };
for my $r (@rows) {
    my %rec;
    @rec{@hdr} = @$r;
    print join(" ", map { "$_=$rec{$_}" } @hdr), "\n";
}
# sprintf table
my @items = (['apple', 1.5, 3], ['banana', 0.25, 12], ['cherry', 10, 1]);
my $total = 0;
for my $it (@items) {
    my ($n, $p, $q) = @$it;
    printf "%-8s %6.2f x %3d = %7.2f\n", $n, $p, $q, $p * $q;
    $total += $p * $q;
}
printf "%-8s %22.2f\n", 'total', $total;
# local in recursion and string repetition
sub indent { my ($d, $s) = @_; return ('  ' x $d) . $s }
print indent($_, "level $_"), "\n" for 0 .. 2;
# sort numerically descending, unique
my %seen;
my @u = grep { !$seen{$_}++ } (5, 3, 5, 1, 3, 9);
print "unique: @u sorted: @{[sort { $b <=> $a } @u]}\n";
# hash of arrays
my %hoa;
push @{ $hoa{ length $_ } }, $_ for qw(a bb cc ddd e fff);
print join("; ", map { "$_: @{$hoa{$_}}" } sort keys %hoa), "\n";
# exists/delete on nested
my %cfg = (db => { host => 'h', port => 5432 });
delete $cfg{db}{port};
print "keys: ", join(",", sort keys %{ $cfg{db} }), " exists: ", (exists $cfg{db}{host} ? 1 : 0), "\n";
# wantarray-based
sub ctx { wantarray }
my @x = ctx();
my $y = ctx();
print "ctx: ", ($x[0] ? "list" : "?"), " ", ($y ? "?" : "scalar"), "\n";
# chained ternary and unless/else
for my $n (-1, 0, 1) {
    my $s = $n < 0 ? "neg" : $n == 0 ? "zero" : "pos";
    unless ($n) { print "$s(unless) " } else { print "$s " }
}
print "\n";
# last evaluated value of a do block and string multiplication table
my $table = join "\n", map { my $i = $_; join " ", map { sprintf "%2d", $i * $_ } 1 .. 5 } 1 .. 3;
print "$table\n";
__DATA__
The quick brown fox
jumps over the lazy dog
The dog barks
the fox runs
