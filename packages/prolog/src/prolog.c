// exs Prolog: a compiler from Prolog to bytecode for a small abstract
// machine, and the machine. The sources are in ../vm (one program built from
// several files: the exs package build compiles each src/*.c on its own).
#include "../vm/core.c"
#include "../vm/arith.c"
#include "../vm/float.c"
#include "../vm/read.c"
#include "../vm/stream.c"
#include "../vm/write.c"
#include "../vm/compile.c"
#include "../vm/engine.c"
#include "../vm/builtins.c"
#include "../vm/io.c"
#include "../vm/image.c"
#include "../vm/lib.h"
#include "../vm/main.c"
