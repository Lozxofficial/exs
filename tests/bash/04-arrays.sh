# indexed and associative arrays
a=(one two "three four")
echo ${#a[@]} "${a[2]}" ${a[-1]}
a+=(five); a[10]=ten
echo "${a[@]}"; echo "${!a[@]}"; echo ${#a[@]}
for x in "${a[@]}"; do echo "[$x]"; done
unset 'a[1]'; echo "${a[@]}" "${#a[@]}"
echo "${a[@]:1:2}"
b=("${a[@]/o/0}"); echo "${b[@]}"
declare -A m=([apple]=red [banana]=yellow)
m[cherry]=dark; m+=([kiwi]=green)
echo ${#m[@]} ${m[apple]} ${m[cherry]}
for k in apple banana cherry kiwi; do echo "$k=${m[$k]}"; done
[[ -v m[apple] ]] && echo has-apple; [[ -v m[nope] ]] || echo no-nope
unset 'm[apple]'; echo ${#m[@]}
s="a,b,,c"; IFS=, read -ra parts <<< "$s"; echo ${#parts[@]} "${parts[3]}"
mapfile -t lines <<< $'x\ny\nz'
echo "${lines[@]}" ${#lines[@]}
declare -a e=(); echo "empty ${#e[@]}"
arr=(c a b); sorted=($(printf '%s\n' "${arr[@]}" | sort)); echo "${sorted[*]}"
IFS=-; echo "${arr[*]}"; unset IFS
declare -i num=5; num+=3; echo $num; num="2*4"; echo $num
declare -l low=HeLLo; declare -u up=HeLLo; echo $low $up
