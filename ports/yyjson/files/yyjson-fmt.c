/* yyjson-fmt: read JSON from a file or stdin, check it, write it back
 * pretty-printed (default) or minified (-m), with a count of its values
 * on stderr. A small user of libyyjson for the Aurora ports tree. */
#include <stdio.h>
#include <string.h>
#include "yyjson.h"

int main(int argc, char **argv)
{
    int minify = 0, a = 1;
    if (a < argc && !strcmp(argv[a], "-m")) {
        minify = 1;
        a++;
    }
    if (argc - a > 1) {
        fprintf(stderr, "usage: yyjson-fmt [-m] [FILE]\n");
        return 2;
    }
    FILE *f = a < argc ? fopen(argv[a], "rb") : stdin;
    if (!f) {
        perror(argv[a]);
        return 1;
    }
    yyjson_read_err rerr;
    yyjson_doc *doc = yyjson_read_fp(f, YYJSON_READ_ALLOW_TRAILING_COMMAS, NULL, &rerr);
    if (f != stdin)
        fclose(f);
    if (!doc) {
        fprintf(stderr, "yyjson-fmt: %s at byte %zu\n", rerr.msg, rerr.pos);
        return 1;
    }
    yyjson_write_err werr;
    yyjson_write_flag wf = minify ? YYJSON_WRITE_NOFLAG : YYJSON_WRITE_PRETTY_TWO_SPACES;
    if (!yyjson_write_fp(stdout, doc, wf, NULL, &werr)) {
        fprintf(stderr, "yyjson-fmt: %s\n", werr.msg);
        yyjson_doc_free(doc);
        return 1;
    }
    printf("\n");
    fprintf(stderr, "%zu values\n", yyjson_doc_get_val_count(doc));
    yyjson_doc_free(doc);
    return 0;
}
