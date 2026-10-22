# Run by busybox sh (unmodified, from Linux) on exs: the shell features
# scripts lean on, each compared with the answer it must give.
#   busybox sh script.sh /path/to/busybox
bb=${1:-busybox} # its applets, whatever else is on $PATH
fail=0
check() { # check "what" expected actual
    if [ "$2" = "$3" ]; then echo "ok: $1"; else echo "FAILED: $1: wanted '$2', got '$3'"; fail=1; fi
}

check "arithmetic" 42 "$((6 * 7))"
square() { echo $(($1 * $1)); }
check "functions and command substitution" 81 "$(square 9)"
n=0; for i in 1 2 3 4; do n=$((n + i)); done
check "for loops" 10 "$n"
i=0; while [ $i -lt 5 ]; do i=$((i + 1)); done
check "while loops" 5 "$i"
case exs.tar.gz in *.tar.gz) kind=tarball ;; *) kind=other ;; esac
check "case patterns" tarball "$kind"
check "pipelines" 3 "$(printf 'a\nb\nc\n' | $bb wc -l | $bb tr -d ' ')"
check "subshells keep their own variables" outer "$(x=outer; (x=inner); echo $x)"
check "here documents" "two words" "$($bb cat <<END
two words
END
)"
tmp=/tmp-script.$$
echo first > $tmp; echo second >> $tmp
check "redirections" "first second" "$($bb cat $tmp | $bb tr '\n' ' ' | $bb sed 's/ $//')"
$bb rm -f $tmp
check "\${var#pattern}" tar.gz "$(f=exs.tar.gz; echo ${f#*.})"
trap 'got=usr1' USR1
kill -USR1 $$
check "trap runs on a signal" usr1 "$got"
$bb sleep 10 & pid=$!
kill $pid; wait $pid; status=$?
check "kill and wait for a background job" 143 "$status"
( exit 3 ); check "exit status of a subshell" 3 "$?"
check "a missing command" 127 "$(nosuchcommand 2>/dev/null; echo $?)"
if [ $fail = 0 ]; then echo "script: all passed"; else echo "script: failed"; fi
