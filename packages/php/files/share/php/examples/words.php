<?php
// Word counts from a file or standard input: php words.php [file]
$text = isset($argv[1]) ? file_get_contents($argv[1]) : stream_get_contents(STDIN);
if ($text === false) exit(1);
preg_match_all('/[a-z\']+/', strtolower($text), $m);
$counts = array_count_values($m[0]);
arsort($counts);
foreach (array_slice($counts, 0, 5, true) as $word => $n) printf("%-10s %3d %s\n", $word, $n, str_repeat('#', $n));
echo json_encode(['words' => count($m[0]), 'unique' => count($counts)]), "\n";
