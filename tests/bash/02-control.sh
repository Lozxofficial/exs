# control flow
for i in 1 2 3; do echo "for $i"; done
for ((i = 0; i < 3; i++)); do printf '%d ' $i; done; echo
n=0; while [ $n -lt 3 ]; do n=$((n + 1)); done; echo while $n
until [[ $n -eq 0 ]]; do ((n--)); done; echo until $n
if false; then echo no; elif true; then echo elif; else echo else; fi
for w in a b c d e; do
  case $w in
    a) echo A ;;
    b|c) echo BC; continue ;;
    d) echo D ;&
    e) echo "E or fall" ;;
  esac
done
for i in 1 2 3; do for j in 1 2 3; do [ $j = 2 ] && continue 2; [ $i = 3 ] && break 2; echo "$i$j"; done; done
case "hello.txt" in *.sh) echo sh ;; *.txt) echo txt ;; esac
case x in y) ;; *) echo default ;; esac
true && echo and; false || echo or; ! false && echo not
{ echo group; echo grouped; } | wc -l | tr -d ' '
(cd / && pwd); echo sub $?
(exit 3); echo status $?
false; echo $?
x=1; [ $x = 1 ] && [ -n "$x" ] && echo test-ok
[ -z "" ] && [ ! -n "" ] && [ a != b ] && [ 3 -gt 2 -a 1 -le 1 ] && echo test2-ok
[[ -n $x && $x == 1 ]] && echo dbl-ok
[[ abc == a* ]] && [[ abc != b* ]] && [[ "a*" == "a*" ]] && echo pattern-ok
[[ 10 -gt 9 ]] && [[ b > a ]] && [[ ! -e /no/such ]] && echo cmp-ok
s=x; while :; do s=$s$s; [ ${#s} -ge 8 ] && break; done; echo $s
