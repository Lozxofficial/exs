use strict;
use warnings;
use List::Util qw(sum sum0 max min first reduce shuffle uniq any all none maxstr);
use Scalar::Util qw(blessed reftype looks_like_number);
use Data::Dumper;
use POSIX qw(floor ceil);
use File::Basename;
use Getopt::Long;
use constant PI => 3.14159;
use constant { E => 2.718, NAME => 'const' };
use constant COLORS => qw(red green blue);

my @n = (3, 8, 1, 9, 4);
print "sum=", sum(@n), " max=", max(@n), " min=", min(@n), " sum0=", sum0(), "\n";
print "first>5: ", first { $_ > 5 } @n;
print "\n";
print "reduce: ", reduce { $a * $b } 1 .. 5;
print "\n";
print "uniq: ", join(",", uniq(1, 1, 2, 3, 3)), "\n";
print "any: ", (any { $_ == 9 } @n) ? "yes" : "no", "\n";
print "all: ", (all { $_ > 0 } @n) ? "yes" : "no", "\n";
print "none: ", (none { $_ > 100 } @n) ? "yes" : "no", "\n";
print "maxstr: ", maxstr("apple", "pear", "fig"), "\n";
print "shuffle count: ", scalar(my @s = shuffle(@n)), "\n";
my $obj = bless {}, 'Foo';
print "blessed: ", blessed($obj), " ", (defined blessed({}) ? "yes" : "undef"), "\n";
print "reftype: ", reftype($obj), "\n";
print "lln: ", join(",", map { looks_like_number($_) ? 1 : 0 } (1, "2.5", "abc", "1e5", " 3 ", "")), "\n";
print "floor/ceil: ", floor(3.7), " ", ceil(3.2), " ", floor(-3.5), "\n";
print "basename: ", basename("/usr/lib/libc.a"), " dirname: ", dirname("/usr/lib/libc.a"), "\n";
my ($name, $path, $suffix) = fileparse("/a/b/file.tar.gz", qr/\.[^.]*/);
print "fileparse: $name $path $suffix\n";
print "constants: ", PI, " ", E, " ", NAME, " ", join("/", COLORS), " ", scalar(my @c = COLORS), "\n";
print "area: ", PI * 2 ** 2, "\n";

$Data::Dumper::Sortkeys = 1;
my $data = { name => 'test', list => [1, 2, [3, 4]], nested => { a => undef, b => 'x' }, num => 3.5 };
print Dumper($data);
$Data::Dumper::Indent = 1;
print Dumper([1, { x => 1 }], "str");
$Data::Dumper::Terse = 1;
$Data::Dumper::Indent = 0;
print Dumper({ k => [1, 2] }), "\n";

@ARGV = qw(--verbose --name=Bob --count 3 -l a -l b extra --no-color file2);
my ($verbose, $nm, $count, @libs, $color) = (0, '', 0);
$color = 1;
GetOptions(
    'verbose!' => \$verbose,
    'name=s'   => \$nm,
    'count=i'  => \$count,
    'l=s'      => \@libs,
    'color!'   => \$color,
) or die "bad options\n";
print "verbose=$verbose name=$nm count=$count libs=@libs color=$color rest=@ARGV\n";
my %h;
@ARGV = qw(-x 5 --flag);
GetOptions(\%h, 'x=i', 'flag') or die;
print join(",", map { "$_=$h{$_}" } sort keys %h), "\n";
