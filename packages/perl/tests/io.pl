use strict;
use warnings;

my $file = "/tmp/perl_io_test_$$.txt";
open(my $fh, '>', $file) or die "Cannot open $file: $!";
print $fh "line one\n";
printf $fh "%s %d\n", "line", 2;
print {$fh} "line three\n";
close($fh);

open($fh, '>>', $file) or die;
print $fh "appended\n";
close $fh;

open($fh, '<', $file) or die;
my $first = <$fh>;
chomp $first;
print "first: $first\n";
my @rest = <$fh>;
close $fh;
print "rest count: ", scalar(@rest), " last: $rest[-1]";

open($fh, '<', $file) or die;
while (my $line = <$fh>) {
    chomp $line;
    print "$.: $line\n";
}
close $fh;

open($fh, $file) or die;
my $content = do { local $/; <$fh> };
close $fh;
print "length: ", length($content), "\n";

print "exists\n" if -e $file;
print "size: ", -s $file, "\n";
print "is file\n" if -f $file;
print "not dir\n" unless -d $file;
print "dir ok\n" if -d "/tmp";

# read into a string handle
my $buf = "a\nb\nc\n";
open(my $sh, '<', \$buf) or die;
my @l = <$sh>;
print "string handle lines: ", scalar(@l), "\n";
my $out = '';
open(my $oh, '>', \$out) or die;
print $oh "to string ", 42;
close $oh;
print "out: $out\n";

# eof and read
open($fh, '<', $file) or die;
my $n = read($fh, my $chunk, 4);
print "read $n: '$chunk'\n";
my $c = getc($fh);
print "getc: '$c'\n";
until (eof($fh)) { my $x = <$fh>; }
print "at eof\n";
close $fh;

# directory listing
my $dir = "/tmp/perl_dir_$$";
mkdir $dir or die "mkdir: $!";
for my $name (qw(b.txt a.txt c.log)) {
    open(my $f, '>', "$dir/$name") or die;
    print $f $name;
    close $f;
}
opendir(my $dh, $dir) or die;
my @files = sort grep { !/^\./ } readdir($dh);
closedir $dh;
print "files: @files\n";
my @txt = sort glob("$dir/*.txt");
print "glob: ", join(" ", map { s{.*/}{}r } @txt), "\n";
rename "$dir/c.log", "$dir/d.log" or die;
print "renamed\n" if -e "$dir/d.log";
unlink glob("$dir/*");
rmdir $dir or die "rmdir: $!";
print "cleaned: ", (-e $dir ? "no" : "yes"), "\n";
unlink $file;
print "deleted: ", (-e $file ? "no" : "yes"), "\n";

# open failure and $!
if (!open(my $bad, '<', "/nonexistent/file")) {
    print "open failed: ", ($! =~ /No such file/ ? "ENOENT" : $!), "\n";
}
# stderr and stdout
print STDOUT "to stdout\n";
print STDERR "to stderr\n";
printf STDOUT "%-6s|\n", "pad";
# heredocs
my $name = "World";
print <<"END";
Hello, $name!
  Indented line
END
print <<'END';
No $interpolation here
END
print <<~EOT;
    stripped indent
      keeps relative
    EOT
my $sum = 0;
$sum += $_ for 1 .. 10;
print "sum: $sum\n";
# sprintf corner cases
printf "%.3f %.0f %g %g %s\n", 2.5, 2.5, 0.0001, 1234567, 0.1 + 0.2;
printf "%5.1f|%-8.3e|%+d|% d\n", 3.14159, 1234.5, 5, 7;
printf "%s\n", join ",", map { sprintf "%03b", $_ } 0 .. 4;
printf "%*d|%-*d|\n", 5, 42, 4, 7;
printf "%c%c%c\n", 72, 105, 33;
printf "%%literal %5s%%\n", "x";
