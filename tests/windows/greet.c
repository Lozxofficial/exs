// greet.dll for hello.exe: two exported functions, data that needs
// relocating, and a DllMain that runs before the program.
#define EXPORT __declspec(dllexport)

static char buf[64];
static const char *volatile hello = "Hello"; // a pointer: relocated when the DLL moves
static int attached;

int __stdcall _DllMainCRTStartup(void *inst, unsigned long reason, void *reserved) {
    if (reason == 1) attached = 1;
    return 1;
}

EXPORT const char *greet(const char *who) {
    char *p = buf;
    for (const char *s = hello; *s; s++) *p++ = *s;
    *p++ = ',';
    *p++ = ' ';
    while (*who && p < buf + 50) *p++ = *who++;
    const char *tail = attached ? "! (from greet.dll)" : "! (DllMain did not run)";
    while (*tail) *p++ = *tail++;
    *p = 0;
    return buf;
}

EXPORT int twice(int x) { return 2 * x; }
