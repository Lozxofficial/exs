# script-like programs
# word frequency
text="the cat and the hat and the bat"
declare -A freq
for w in $text; do freq[$w]=$(( ${freq[$w]:-0} + 1 )); done
for w in the cat and hat bat; do echo "$w ${freq[$w]}"; done
# fizzbuzz
for i in {1..15}; do
  if (( i % 15 == 0 )); then echo FizzBuzz
  elif (( i % 3 == 0 )); then echo Fizz
  elif (( i % 5 == 0 )); then echo Buzz
  else echo $i; fi
done | tr '\n' ' '; echo
# string reverse
rev_str() { local s=$1 r= i; for (( i=${#s}-1; i>=0; i-- )); do r+=${s:i:1}; done; echo "$r"; }
rev_str "hello world"
# primes
primes=()
for (( n=2; ${#primes[@]} < 10; n++ )); do
  is=1; for p in "${primes[@]}"; do (( p*p > n )) && break; (( n % p == 0 )) && { is=0; break; }; done
  (( is )) && primes+=($n)
done
echo "${primes[*]}"
# usage / getopts in a function
parse() {
  local OPTIND opt verbose=0 out=-
  while getopts ":vo:" opt; do
    case $opt in
      v) verbose=1 ;;
      o) out=$OPTARG ;;
      \?) echo "bad -$OPTARG"; return 1 ;;
      :) echo "need arg for -$OPTARG"; return 1 ;;
    esac
  done
  shift $((OPTIND - 1))
  echo "v=$verbose out=$out rest=$*"
}
parse -v -o file a b; parse -x; parse -o
# stack
stack=(); push() { stack+=("$1"); }; pop() { local top=${stack[-1]}; unset 'stack[-1]'; echo "$top"; }
push 1; push 2; push 3; pop; pop; echo "left ${#stack[@]}"
# join
join_by() { local IFS="$1"; shift; echo "$*"; }
join_by , a b c; join_by / usr local bin
# bubble sort
nums=(5 3 8 1 9 2)
for ((i=0; i<${#nums[@]}; i++)); do for ((j=0; j<${#nums[@]}-i-1; j++)); do
  if (( nums[j] > nums[j+1] )); then t=${nums[j]}; nums[j]=${nums[j+1]}; nums[j+1]=$t; fi
done; done
echo "${nums[@]}"
# trap and functions
cleanup() { echo "cleanup ran"; }
trap cleanup EXIT
echo "main done"
