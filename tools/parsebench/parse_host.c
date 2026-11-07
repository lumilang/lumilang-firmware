/* tools/parsebench.py host: the device's parse (plug_doc begin/feed/end in 640 B pieces) over files, for callgrind
 * (--toggle-collect=parse_once). The twin of parse_bench.c's bench_stream. @req MEA-3 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "luminode.h"
#include "plug.h"
#include "plug_doc.h"
static __attribute__((noinline)) int parse_once(const char *text, size_t length)
{
    plug_doc_reader_t *reader = plug_doc_luminode_ops.begin(true);
    bool going = reader != NULL;
    for (size_t at = 0; going && at < length; at += 640)
        going = plug_doc_luminode_ops.feed(reader, text + at, length - at < 640 ? length - at : 640);
    plug_doc_err_t error = { "ok", 0, 0 };
    plug_doc_t *doc = plug_doc_luminode_ops.end(reader, &error);
    int ok = doc != NULL;
    if (doc) plug_doc_luminode_ops.free_doc(doc);
    return ok;
}
int main(int argc, char **argv)
{
    luminode_pack_points = true;
    int refused = 0;
    for (int index = 1; index < argc; index++) {
        FILE *file = fopen(argv[index], "rb");
        if (!file) return 2;
        fseek(file, 0, SEEK_END);
        long length = ftell(file);
        rewind(file);
        char *text = malloc((size_t) length + 1);
        if (fread(text, 1, (size_t) length, file) != (size_t) length) return 2;
        fclose(file);
        if (!parse_once(text, (size_t) length)) refused++;
        free(text);
    }
    printf("refused %d\n", refused);
    return 0;
}
