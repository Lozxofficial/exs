# set -e, -u, pipefail, status codes
set -o pipefail
false | true; echo "pipefail $?"
set +o pipefail
false | true; echo "no pipefail $?"
echo ${PIPESTATUS[@]}
true | false | true; echo "${PIPESTATUS[*]}"
(set -e; false; echo not-reached); echo "sub -e $?"
(set -e; false || echo ok-or; if false; then :; fi; echo survived)
(set -u; echo ${nope:-fine}; echo $nope; echo unreached) 2>/dev/null; echo "nounset $?"
nosuchcommand_xyz 2>/dev/null; echo "missing $?"
f() { false; }; f; echo "func $?"
(trap 'echo in-trap $?' EXIT; exit 4); echo "trap exit $?"
r=$(exit 7); echo "cmdsub $?"
x=$(false) || echo "assign-fail"
echo done
