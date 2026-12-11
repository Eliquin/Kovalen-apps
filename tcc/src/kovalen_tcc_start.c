/*
 * kovalen_tcc_start.c - where Kovalen's tcc starts (tcc/tcc.mk).
 *
 * Kovalen runs static programs only: it has no dynamic linker, and its
 * loader refuses a program that asks for one (PT_INTERP, PT_DYNAMIC).
 * TinyCC links dynamically unless told -static, and has no setting to
 * make static its default. So TinyCC's own main() is renamed tcc_main
 * when it is built (objcopy --redefine-sym, its source unchanged), and
 * this main() calls it with "-static" put first: every program tcc makes
 * on Kovalen can run there. (With -c, -E or -run the option changes
 * nothing.)
 *
 * Except when the only thing asked is information: TinyCC answers -v,
 * -h, --help and -print-search-dirs only when they come alone, and with
 * -static before them `tcc -v` said "no input files" and exited 1.
 */
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

int tcc_main(int argc, char **argv);

static int asks_only(int argc, char **argv)
{
    static const char *const alone[] = { "-v", "-vv", "-h", "-hh", "--help",
                                         "-print-search-dirs" };
    if (argc != 2)
        return 0;
    for (size_t i = 0; i < sizeof alone / sizeof alone[0]; i++)
        if (strcmp(argv[1], alone[i]) == 0)
            return 1;
    return 0;
}

int main(int argc, char **argv)
{
    if (asks_only(argc, argv))
        return tcc_main(argc, argv);
    char **with = malloc(((size_t)argc + 2) * sizeof *with);
    if (with == NULL) {
        fputs("tcc: out of memory\n", stderr);
        return 1;
    }
    with[0] = argc > 0 ? argv[0] : "tcc";
    with[1] = "-static";
    for (int i = 1; i < argc; i++)
        with[i + 1] = argv[i];
    with[argc > 0 ? argc + 1 : 2] = NULL;
    return tcc_main(argc > 0 ? argc + 1 : 2, with);
}
