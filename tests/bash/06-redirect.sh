# redirections, here-docs, pipes, subshells
f=bash_test_out.txt
echo one > $f; echo two >> $f; cat $f; wc -l < $f | tr -d ' '
echo err 2>/dev/null >&2; ls /no/such/file 2>/dev/null || echo "ls failed"
{ echo out; echo err >&2; } 2>&1 | sort
cat <<EOT
here $f
  indented $((1+1))
EOT
cat <<'EOT'
no $expansion here
EOT
cat <<-EOT
	tabs stripped
	EOT
tr a-z A-Z <<< "here string"
while read -r line; do echo "got: $line"; done <<EOT
l1
l2 with spaces
EOT
exec 3>$f; echo via-fd3 >&3; exec 3>&-; cat $f
echo piped | { read v; echo "read $v"; }
echo a b c | while read x y; do echo "$y|$x"; done
r=$(echo -n abc | wc -c); echo $r
out=$( { echo x; echo y; } | tail -n 1 ); echo $out
echo hi | cat | cat | tr h H
printf 'a\nb\nc\n' | grep -v b
x=outer; (x=inner; echo $x); echo $x
echo "$(cat $f)"
rm -f $f
: > $f; [ -f $f ] && [ ! -s $f ] && echo empty-file; rm -f $f
