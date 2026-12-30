# words, quoting, variables
echo hello world
echo 'single $quoted' "double $HOME_UNSET_X" \$escaped
x=5 y="a b"
echo "$x $y" ${x}x
printf '%s|' $y; echo
printf '%s|' "$y"; echo
echo $'tab\there' $'nl\\n'
echo "nested $(echo "inner $(echo deep)")"
echo `echo back` "`echo ticks`"
echo a\ b "c\"d" 'e'"f"g
z=; echo "[${z}]" "[${z:-def}]" "[${z-unset}]" "[${unset_v-unset}]"
echo ${#y} "${y^^}" "${y^}" "${x/5/five}"
readonly r=1; echo $r
echo $(( 7 * 6 )) $(( 2 ** 10 )) $(( 10 / 3 )) $(( -7 % 3 )) $(( 1 << 4 )) $(( 0x1f )) $(( 8#17 )) $(( 2#1010 ))
i=0; (( i++ )); (( i += 5 )); echo $i $(( i > 3 ? 1 : 0 ))
let 'j = 3 * 4' k=j+1; echo $j $k
echo $(( a = 3, b = a + 2, a * b ))
