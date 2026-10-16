// yes [text...]: print text (default "y") over and over
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    char line[512] = "y";
    if (argc > 1) {
        line[0] = 0;
        for (int i = 1; i < argc; i++) {
            if (i > 1) strncat(line, " ", sizeof(line) - strlen(line) - 1);
            strncat(line, argv[i], sizeof(line) - strlen(line) - 1);
        }
    }
    while (puts(line) >= 0) {}
    return 0;
}
