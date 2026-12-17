#include "gate.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *read_all(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    char *buf = NULL;
    long length;

    if (f == NULL) {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (length = ftell(f)) < 0 ||
        fseek(f, 0, SEEK_SET) != 0) {
        (void)fclose(f);
        return NULL;
    }
    buf = malloc((size_t)length + 1u);
    if (buf == NULL) {
        (void)fclose(f);
        return NULL;
    }
    if (fread(buf, 1, (size_t)length, f) != (size_t)length) {
        free(buf);
        (void)fclose(f);
        return NULL;
    }
    (void)fclose(f);
    buf[length] = '\0';
    *size = (size_t)length;
    return buf;
}

int main(int argc, char **argv)
{
    char *json;
    char *manifest;
    size_t json_size = 0;
    size_t manifest_size = 0;
    int rc;

    if (argc != 3) {
        (void)fprintf(stderr, "usage: %s <llvm-cov-export.json> <manifest>\n", argv[0]);
        return 2;
    }
    json = read_all(argv[1], &json_size);
    manifest = read_all(argv[2], &manifest_size);
    (void)manifest_size;
    if (json == NULL || manifest == NULL) {
        (void)fprintf(stderr, "could not read coverage JSON or manifest\n");
        free(json);
        free(manifest);
        return 2;
    }
    rc = mcdc_gate_check(json, json_size, manifest, stdout);
    free(json);
    free(manifest);
    return rc;
}
