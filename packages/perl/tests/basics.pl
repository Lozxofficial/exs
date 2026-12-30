use strict;
use warnings;

# scalars, arithmetic, strings
my $n = 10;
my $f = 3.5;
print "n=$n f=$f sum=", $n + $f, " prod=", $n * $f, "\n";
print "div=", 7 / 2, " int=", int(7 / 2), " mod=", 7 % 3, " neg mod=", -7 % 3, "\n";
print "pow=", 2 ** 10, " sqrt=", sqrt(16), "\n";
my $s = "Hello";
$s .= ", world";
print length($s), " ", uc $s, " ", lc($s), " ", ucfirst(lc "PERL"), "\n";
print "repeat: ", "-" x 10, "\n";
print "substr: ", substr($s, 0, 5), " ", substr($s, -5), "\n";
print "index: ", index($s, "world"), " ", rindex($s, "o"), "\n";
print "join: ", join(",", 1 .. 5), "\n";
print "reverse: ", scalar reverse("abc"), "\n";
print "sprintf: ", sprintf("%05.2f|%-5s|%5s|%x|%o|%e|%3d%%", 3.14159, "ab", "cd", 255, 8, 12345.678, 50), "\n";
my $str = "a,b,,c,,";
my @parts = split /,/, $str;
print scalar(@parts), ": @parts\n";
print "ord/chr: ", ord("A"), " ", chr(66), "\n";
print "num compare: ", (10 <=> 9), " ", (1 <=> 2), " ", ("a" cmp "b"), "\n";
print "string inc: ", do { my $v = "aa9"; $v++; $v }, " ", do { my $v = "Az"; $v++; $v }, " ", do { my $v = "zz"; $v++; $v }, "\n";
print "1e3 = ", 1e3, " 0x1f = ", 0x1f, " 0b101 = ", 0b101, " 0o17 = ", 017, " 1_000 = ", 1_000, "\n";
print "big: ", 2**53, " ", 9007199254740993, " ", 1/3, " ", 1e21, " ", -0.0, "\n";
print "numeric string: ", "10" + "20", " ", "3abc" * 1 // 0, "\n" if 1;
print "chained: ", join(" ", map { $_ * 2 } grep { $_ % 2 } 1 .. 9), "\n";

# conditionals and loops
for my $i (1 .. 3) {
    if ($i == 1) { print "one\n" }
    elsif ($i == 2) { print "two\n" }
    else { print "other $i\n" }
}
my $k = 0;
while ($k < 3) { $k++ }
print "k=$k\n";
do { $k-- } until $k <= 0;
print "k=$k\n";
for (my $j = 0; $j < 3; $j++) { print "j$j " }
print "\n";
OUTER: for my $x (1 .. 3) {
    for my $y (1 .. 3) {
        next OUTER if $y == 2;
        print "$x$y ";
    }
}
print "\n";
my @list = (5, 3, 9, 1);
print "unless ok\n" unless @list == 0;
print "last: ";
for (@list) { last if $_ == 9; print "$_ " }
print "\n";
my $t = $n > 5 ? "big" : "small";
print "ternary $t\n";
my ($p, $q) = (1, 2);
($p, $q) = ($q, $p);
print "swap $p $q\n";
my $u;
$u //= "default";
my $z = 0;
$z ||= 7;
print "$u $z\n";
print "chop/chomp: ", do { my $l = "line\n"; chomp $l; $l }, "\n";
print "lc in interp: @{[ lc 'ABC' ]}\n";
printf("%s has %d items\n", "list", scalar @list);
print "last expr\n" if defined $u and not !defined $z;
