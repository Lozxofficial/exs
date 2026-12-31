use strict;
use warnings;

sub add { my ($a, $b) = @_; return $a + $b }
sub fact { my $n = shift; return $n <= 1 ? 1 : $n * fact($n - 1) }
sub ctx { return wantarray ? "list" : defined(wantarray) ? "scalar" : "void" }
sub multi { return (1, 2, 3) }
sub modify { $_[0] = "changed" }
sub with_default { my $x = shift // 'none'; "got $x" }

print add(2, 3), " ", fact(10), "\n";
my @l = ctx();
my $s = ctx();
print "$l[0] $s\n";
my $last = (multi())[-1];
my $cnt = () = multi();
my $sc = multi();
print "last=$last count=$cnt scalar=$sc\n";
my $v = "orig";
modify($v);
print "$v\n";
print with_default(), " ", with_default(5), "\n";

# closures
sub make_counter { my $c = shift; return sub { return $c++ } }
my $c1 = make_counter(5);
my $c2 = make_counter(10);
print $c1->(), $c1->(), $c2->(), $c1->(), "\n";
my @subs;
for my $i (1 .. 3) { push @subs, sub { $i * 10 } }
print join(",", map { $_->() } @subs), "\n";

# recursion with closures
my $fib;
$fib = sub { my $n = shift; $n < 2 ? $n : $fib->($n - 1) + $fib->($n - 2) };
print "fib(20)=", $fib->(20), "\n";

# signatures
use feature 'signatures';
no warnings;
sub sig ($x, $y = 10, @rest) { "x=$x y=$y rest=@rest" }
print sig(1), "\n", sig(1, 2, 3, 4), "\n";

# string eval, eval block, die
my $r = eval { die "oops\n"; 1 };
print "eval: ", (defined $r ? $r : "undef"), " err=$@";
eval { die { code => 42 } };
print "die ref: $@->{code}\n";
my $val = eval "2 + 3 * 4";
print "string eval: $val\n";
eval "die 'inner'";
print "caught: ", ($@ =~ /^inner at/ ? "yes" : "no: $@"), "\n";
eval { my $x = 1 / 0; };
print "div zero: ", ($@ =~ /division by zero/ ? "yes" : $@), "\n";
print "after evals ok\n";

# local and our
our $g = "global";
sub show { $g }
sub test_local { local $g = "local"; show() }
print test_local(), " ", show(), "\n";

# sort with sub name, prototype-ish things
sub by_num { $a <=> $b }
print join(" ", sort by_num 10, 2, 33, 4), "\n";
my @recs = map { { name => $_, len => length $_ } } qw(pear fig banana kiwi);
print join(" ", map { $_->{name} } sort { $a->{len} <=> $b->{len} or $a->{name} cmp $b->{name} } @recs), "\n";

# string functions on $_
for (qw(abc def)) { print ucfirst, " " }
print "\n";
my @w = ("x") x 3;
print "@w\n";
# sprintf with vectors and lists
my @args = (1, 2);
printf "%d-%d\n", @args;
# nested data and refs to subs
my %dispatch = (add => \&add, mul => sub { $_[0] * $_[1] });
print $dispatch{add}->(2, 2), " ", $dispatch{mul}->(3, 3), "\n";
print "defined sub: ", defined &add ? 1 : 0, "\n";
# goto-less tail: return list in scalar
sub lst { return (4, 5, 6) }
my $x = lst();
print "x=$x\n";
# implicit return
sub implicit { my $y = shift; if ($y) { "yes" } else { "no" } }
print implicit(1), implicit(0), "\n";
# chained string ops
my $str = join "", map { chr(ord($_) + 1) } split //, "HAL";
print "$str\n";
# local $_
for my $item (1 .. 2) { local $_ = "x$item"; print; }
print "\n";
# __PACKAGE__ and caller
sub who { my @c = caller(0); return "$c[3] from line $c[2]" }
print __PACKAGE__, " ", who(), "\n";
