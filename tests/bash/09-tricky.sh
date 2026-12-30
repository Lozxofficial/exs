# harder parsing and expansion cases
echo $(case x in x) echo paren-in-case;; esac)
echo "$(echo "a)b")" '$(not)' "\$(not)"
x=$(cat <<EOT
heredoc in cmdsub $((2+2))
EOT
)
echo "$x"
f() {
  cat <<EOF
  inside function: $1
EOF
}
f arg
echo ${#} ${#@}
a=(1 2 3); echo $(( ${a[0]} + a[1] + a[2] ))
echo $(( (1 + 2) * (3 + 4) ))
i=5; echo $(( i *= 2 )) $i $(( i-- )) $i $(( --i )) $i
echo $(( 1 && 0 || 1 )) $(( !0 )) $(( ~0 )) $(( 5 ^ 3 )) $(( 6 & 3 )) $(( 6 | 1 ))
n=010; echo $(( 10#$n ))
echo "a" 'b' "c"d'e'f
v="x y"; arr=($v "$v"); echo ${#arr[@]}
echo ${v:+"set and quoted"}
empty=""; for e in $empty; do echo never; done; echo after-empty
for e in "$empty"; do echo "once[$e]"; done
set -- ; for e in "$@"; do echo never2; done; echo none
echo "$@" | wc -c | tr -d ' '
w="*.nomatch"; echo $w
echo "tab	inside"
echo one; echo two
if [ 1 ]; then :; fi; echo $?
while false; do :; done; echo "while-status $?"
c=0; while (( c < 5 )); do (( c++ )); [[ $c == 3 ]] && break; done; echo "c=$c"
[[ "a b" == "a b" ]] && echo spaces
s="x"; [[ $s ]] && echo nonempty
re='^([0-9]+)-([a-z]+)$'; [[ "42-abc" =~ $re ]] && echo "${BASH_REMATCH[1]} ${BASH_REMATCH[2]}"
[[ "foo.txt" =~ \.txt$ ]] && echo literal-dot
[[ "a.c" =~ "a.c" ]] && [[ ! "abc" =~ "a.c" ]] && echo quoted-regex
echo $(( $(echo 2) ** 3 ))
t=$(echo "${HOME_UNSET_Q:-~}" ~/x); echo "${t//$HOME/HOME}"
declare -A h; h[a b]=1; h["c"]=2; echo ${#h[@]} "${h[a b]}"
k="c"; echo ${h[$k]}
echo "multi
line"
echo end \
  continued
: ${defaulted:=yes}; echo $defaulted
printf '%s\n' "${arr[@]/#/pre-}"
echo ${arr[@]:0:1}
x=abc; echo ${x:(-2)}
echo $'\x41\101'
echo "${x@U}" "${x@Q}"
IFS=, read -r -a parts <<< "a, b ,c"; printf '[%s]' "${parts[@]}"; echo
