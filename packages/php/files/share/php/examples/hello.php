<?php
// Run: php /usr/share/php/examples/hello.php [name]
$name = $argv[1] ?? 'exs';
echo "Hello, $name! This is PHP ", PHP_MAJOR_VERSION, ".", PHP_MINOR_VERSION, ".\n";
printf("%d + %d = %d\n", 2, 3, 2 + 3);
