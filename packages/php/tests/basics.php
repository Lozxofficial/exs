<?php
$a = 5; $b = 2.5; $s = "str";
echo $a + $b, "\n", $a . $s, "\n", $a / 2, " ", 7 / 2, " ", 10 / 5, " ", 7 % 3, " ", 2 ** 10, " ", 2 ** -1, "\n";
echo intdiv(7, 2), " ", 0.1 + 0.2, " ", 1e100, " ", 1/3, " ", -0.0, " ", 1.5e-7, " ", 100000000000000000000, "\n";
var_dump(0.1 + 0.2, 1/3, 1e15, 1e16, (float)5, "5" + "3", "1.5" + 1, null ?? "d", PHP_INT_MAX + 1);
var_dump("abc" == 0, "1" == "01", "10" == "1e1", 100 == "1e2", null == false, [] == false, "abc" <=> "abd");
$x = ["a" => 1, "b" => [1, 2, 3], 5 => true, "n" => null, "f" => 1.0];
var_dump($x);
print_r($x); echo "\n";
var_export($x); echo "\n";
echo json_encode($x), "\n";
echo json_encode([1, 2, "x" => ["y" => "z/w"]], JSON_PRETTY_PRINT | JSON_UNESCAPED_SLASHES), "\n";
var_dump(json_decode('{"a":1,"b":[1,2,{"c":null}],"d":1.5,"e":"x\u00e9"}', true));
$i = 10;
$i += 5; $i -= 3; $i *= 2; $i /= 4; $i .= "!"; echo $i, "\n";
$n = null; $n ??= "set"; echo $n, "\n";
echo str_repeat("=", 10), "\n";
printf("%5d|%-5s|%05.2f|%x|%b|%o|%e|%'*10s|%+d|%u\n", 42, "ab", 3.14159, 255, 5, 8, 12345.678, "pad", 5, 3);
echo sprintf("%08.3f", -3.5), " ", sprintf("%s", true), " ", sprintf("%10.4f", M_PI), " ", sprintf("%2\$s %1\$s", "a", "b"), "\n";
echo number_format(1234567.891), " ", number_format(1234567.891, 2), " ", number_format(1234.5, 2, ',', '.'), " ", number_format(0.5), "\n";
echo round(2.5), " ", round(-2.5), " ", round(1.955, 2), " ", floor(-1.5), " ", ceil(1.2), " ", abs(-5), " ", max(1, 5, 3), " ", min([4, 2, 8]), "\n";
var_dump(round(5), 10 % 3, -10 % 3, fmod(10, 3), "10" + 5, "0x1A" == 26, (int)"12abc", (int)12.9, (bool)"0", (bool)"", (bool)"0.0", (string)false);
$h = <<<EOT
  Heredoc $s {$x['a']} and {$x['b'][1]}
    indented
  EOT;
echo $h, "\n";
$nd = <<<'EOT'
raw $s
EOT;
echo $nd, "\n";
echo "Interp: $s[0] {$s} ${s} $x[a] \$escaped \x41\101\u{1F600}\n";
list($p, $q) = [1, 2]; [$r, [$t, $u]] = [3, [4, 5]]; ['k' => $kk] = ['k' => 'v'];
echo "$p $q $r $t $u $kk\n";
[$p, $q] = [$q, $p]; echo "$p $q\n";
echo PHP_EOL === "\n" ? "eol ok\n" : "bad\n";
echo gettype(1), gettype(1.0), gettype("s"), gettype([]), gettype(null), gettype(true), "\n";
$arr = [3 => 'a', 'b', 'c']; $arr[] = 'd'; var_dump($arr);
echo 10 <=> 5, " ", "a" . 1 + 2 . "\n";
echo -7 % 3, " ", 7 <=> 7.0, " ", true ? "t" : "f", " ", null ?: "elvis", "\n";
$s2 = "hello"; $s2[0] = 'J'; echo $s2, " ", $s2[-1], "\n";
