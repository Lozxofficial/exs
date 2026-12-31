# files and standard streams
path = "io_test_tmp.txt"
File.write(path, "line one\nline two\nline three\n")
p File.exist?(path), File.size(path), File.basename("/a/b/c.rb", ".rb"), File.extname("x.tar.gz"), File.join("a", "b", "c")
p File.read(path).lines.size, File.readlines(path, chomp: true)
File.open(path, "a") { |f| f.puts "line four"; f.print "five", "\n"; f << "six" << "\n" }
File.open(path) do |f|
  p f.gets, f.gets.chomp
  p f.readlines.size
end
File.foreach(path).with_index(1) { |l, i| puts "#{i}: #{l}" if i > 4 } rescue File.readlines(path).each_with_index { |l, i| puts "#{i + 1}: #{l}" if i > 3 }
count = 0
File.open(path).each_line { count += 1 } rescue (count = File.readlines(path).size)
p count
File.delete(path)
p File.exist?(path)
begin
  File.read("no/such/file.txt")
rescue Errno::ENOENT => e
  puts "ENOENT: #{e.message}"
end
$stdout.puts "to stdout"
STDOUT.print "printed\n"
$stdout.write("written\n")
$stderr.puts "to stderr"
warn "warned"
printf("%d-%s\n", 7, "x")
$stdout << "chained " << 1 << "\n"
p $stdin.gets, gets(chomp: true), gets
puts [1, [2, [nil, 3]]], nil
print "a", "b", 1, nil, "\n"
pp({x: [1, 2]})
p p(1, 2)
