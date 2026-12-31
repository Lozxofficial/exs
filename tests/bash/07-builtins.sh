# builtins
printf '%5s|%-5s|%05d|%x|%o|%c|%.2f|%e\n' ab cd 42 255 8 xyz 3.14159 1234.5
printf '%s=%s\n' a 1 b 2 c
printf '%b\n' 'esc\tseq'
printf -v pv '%03d' 7; echo $pv
printf '%q\n' "a b'c"
echo -e 'a\tb\nc'; echo -n no-newline; echo
echo -E 'raw\t'
read a b <<< "first second third"; echo "$a|$b"
IFS=: read -r x y <<< "k:v:w"; echo "$x $y"
read -r line <<< '  keep  '; echo "[$line]"
read <<< '  reply  '; echo "[$REPLY]"
type echo | head -n 1; type -t cd; type -t ls >/dev/null && echo type-file
command -v printf
f() { :; }; type -t f; declare -F f
alias greet='echo hello'; alias greet
unalias greet; alias greet 2>/dev/null || echo unaliased
set -- x y z; echo $#; shift 2; echo $1
OPTIND=1; while getopts "ab:c" opt -a -b val -c rest; do echo "opt $opt ${OPTARG:-}"; done
v=1; unset v; echo "${v-gone}"
export EXP=yes; sh -c 'echo $EXP' 2>/dev/null || env | grep ^EXP=
declare -p arr 2>/dev/null || echo no-arr
arr=(1 2); declare -p arr
x=5; declare -p x
eval 'e=evaluated; echo $e'
cmd='echo dyn'; eval "$cmd"
trap 'echo trapped exit' EXIT
pwd >/dev/null && echo pwd-ok
cd /; echo $PWD; cd - >/dev/null; [ "$PWD" != / ] && echo back
true; echo $?; false; echo $?
test 5 -eq 5 && echo test-builtin
[ "$(echo x)" ] && echo bracket
let x=2+3; echo $x
source /dev/null && echo sourced
echo $((RANDOM >= 0 && RANDOM < 32768))
