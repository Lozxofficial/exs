# functions, locals, return, recursion
greet() { echo "hi $1 ($#)"; }
greet bob extra
function fact {
  local n=$1
  if (( n <= 1 )); then echo 1; return; fi
  local sub=$(fact $((n - 1)))
  echo $(( n * sub ))
}
fact 10
g=global
scope() { local g=local; inner; }
inner() { echo "inner sees $g"; }
scope; echo "after $g"
ret() { return 42; }; ret; echo "ret $?"
count() { echo $#; }; count "$@"; set -- a "b c" d; count "$@"; count $@; count "$*"
for a in "$@"; do echo "arg [$a]"; done
shift; echo "after shift: $1"
fib() { local a=0 b=1 i; for ((i = 0; i < $1; i++)); do local t=$((a + b)); a=$b; b=$t; done; echo $a; }
fib 20
f2() { echo "${FUNCNAME[0]} from ${FUNCNAME[1]}"; }; f3() { f2; }; f3
modify() { G2=changed; }; G2=orig; modify; echo $G2
args() { printf '<%s>' "$@"; echo; }; args "" a "" ; args
