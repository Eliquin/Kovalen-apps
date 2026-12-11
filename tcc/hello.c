/* hello.c - the Tiny C Compiler app's self-test: app.conf's selftest line
 * compiles this file (musl's headers included) to /dev/null. Also a first
 * program to try: tcc /InstalledApps/tcc/selftest/hello.c -o hello */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    const char *who = argc > 1 ? argv[1] : "Kovalen";
    char line[64];
    snprintf(line, sizeof line, "Hello, %s!", who);
    puts(line);
    return strlen(line) > 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
