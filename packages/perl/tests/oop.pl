package Animal;
use strict;
use warnings;

sub new {
    my ($class, %args) = @_;
    my $self = { name => $args{name} || 'unknown', sound => 'generic' };
    return bless $self, $class;
}
sub name { $_[0]{name} }
sub speak {
    my $self = shift;
    return sprintf("%s the %s says %s", $self->name, lc ref($self), $self->sound);
}
sub sound { $_[0]{sound} }

package Dog;
our @ISA = ('Animal');
sub new {
    my ($class, %args) = @_;
    my $self = Animal::new($class, %args);
    $self->{tricks} = [];
    return $self;
}
sub sound { 'Woof' }
sub add_trick { my ($self, $t) = @_; push @{ $self->{tricks} }, $t; return $self }
sub tricks { @{ $_[0]{tricks} } }

package Cat;
use parent -norequire, 'Animal';
sub sound { 'Meow' }
sub speak { my $self = shift; my $base = $self->SUPER::speak(); return "$base (purr)" }

package Counter;
my $instances = 0;
sub new { my $class = shift; $instances++; return bless { n => 0 }, $class }
sub inc { $_[0]{n}++; $_[0] }
sub value { $_[0]{n} }
sub instances { $instances }
sub DESTROY { $instances-- }

package Point;
use overload
    '+' => \&add,
    '-' => sub { Point->new($_[0]{x} - $_[1]{x}, $_[0]{y} - $_[1]{y}) },
    '==' => sub { $_[0]{x} == $_[1]{x} && $_[0]{y} == $_[1]{y} },
    '""' => \&to_string;
sub new { my ($c, $x, $y) = @_; bless { x => $x, y => $y }, $c }
sub add { my ($a, $b) = @_; Point->new($a->{x} + $b->{x}, $a->{y} + $b->{y}) }
sub to_string { my $s = shift; "($s->{x}, $s->{y})" }

package main;

my $d = Dog->new(name => 'Rex');
my $c = Cat->new(name => 'Tom');
my $an = Animal->new;
print $_->speak, "\n" for ($d, $c, $an);
$d->add_trick('sit')->add_trick('roll');
print "tricks: ", join(", ", $d->tricks), "\n";
print "isa: ", ($d->isa('Animal') ? 1 : 0), ($d->isa('Cat') ? 1 : 0), (Dog->isa('Animal') ? 1 : 0), "\n";
print "can: ", ($d->can('add_trick') ? 1 : 0), ($c->can('add_trick') ? 1 : 0), "\n";
print "ref: ", ref($d), " ", ref($c), "\n";
my $method = "name";
print "dynamic: ", $d->$method, " ", $d->${\ 'sound'}, "\n";
my $class = "Cat";
print "class var: ", $class->new(name => 'Kit')->name, "\n";
{
    my $c1 = Counter->new;
    my $c2 = Counter->new;
    $c1->inc->inc;
    print "counter: ", $c1->value, " instances: ", Counter->instances, "\n";
}
print "after scope: ", Counter::instances(), "\n";
my $p = Point->new(1, 2) + Point->new(3, 4);
print "point: $p\n";
print "minus: ", Point->new(5, 5) - Point->new(1, 2), "\n";
print "equal: ", (Point->new(1, 1) == Point->new(1, 1) ? "yes" : "no"), "\n";
print "stringify in join: ", join(" ", Point->new(0, 0), Point->new(9, 9)), "\n";

# AUTOLOAD and can
package Dyn;
our $AUTOLOAD;
sub new { bless {}, shift }
sub AUTOLOAD {
    my $self = shift;
    my $n = $AUTOLOAD;
    $n =~ s/.*:://;
    return if $n eq 'DESTROY';
    return "auto:$n(@_)";
}
package main;
print Dyn->new->hello(1, 2), "\n";

# data structure with methods: a stack
package Stack;
sub new { bless [], shift }
sub push { my $s = shift; push @$s, @_; $s }
sub pop { my $s = shift; pop @$s }
sub peek { $_[0][-1] }
sub size { scalar @{ $_[0] } }
package main;
my $st = Stack->new;
$st->push(1, 2, 3);
print "stack: ", $st->pop, " ", $st->peek, " ", $st->size, "\n";
print "UNIVERSAL::isa: ", (UNIVERSAL::isa($st, 'Stack') ? 1 : 0), (UNIVERSAL::isa([], 'ARRAY') ? 1 : 0), "\n";
local $@;
eval { Animal->nosuch };
print "error: ", $@ =~ /Can't locate object method "nosuch" via package "Animal"/ ? "ok" : $@, "\n";
package Num;
use overload '<=>' => sub { my ($x, $y, $sw) = @_; my $r = $x->{v} <=> (ref $y ? $y->{v} : $y); $sw ? -$r : $r }, '""' => sub { "N" . $_[0]{v} };
sub new { bless { v => $_[1] }, $_[0] }
package main;
print join(" ", sort { $a <=> $b } map { Num->new($_) } 5, 2, 9, 1), "\n";
print join(" ", sort { $b <=> $a } map { Num->new($_) } 5, 2, 9, 1), "\n";
