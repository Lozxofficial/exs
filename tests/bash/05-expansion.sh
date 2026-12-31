# parameter expansion forms
p=/usr/local/lib/file.tar.gz
echo ${p#*/} ${p##*/} ${p%.*} ${p%%.*}
echo ${p/l/L} ${p//l/L} ${p/#\/usr/U} ${p/%gz/GZ}
s=abcdefgh; echo ${s:2} ${s:2:3} ${s: -3} ${s: -3:2} ${s:1:-2}
echo ${s^^} ${s^} ${s,,}
u=; echo ${u:-dflt} ${u:=assigned} $u ${u:+alt} ${never+set}x
name=s; echo ${!name}
pre_a=1 pre_b=2; echo ${!pre_*}
q="it's"; echo ${q@Q}
echo {a,b,c}{1,2} {1..5} {05..10..2} {z..w} x{,y}z
echo "{not,expanded}" a{b}c
echo ~ | grep -c / >/dev/null && echo tilde-ok
v="  lots   of   space  "; echo [$v]; echo "[$v]"
set -- "a b" c; echo "$#"; for x in $*; do echo "w:$x"; done
IFS=: ; set -- $(echo "x:y::z"); echo $#; unset IFS
echo $(( $(echo 3) + ${#s} ))
f="${p##*/}"; echo "${f%%.*}"
echo "${undefined:-$(echo from-sub)}"
x="a b"; y="${x:+"quoted alt"}"; echo "$y"
str=hello; echo "${str:0:1}${str:1}" ${#str}
path=a/b/c; echo ${path//\//_}
