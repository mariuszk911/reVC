/* Print the full BLAKE3 program hash: for each shader in attach order,
 * stage u32 LE, length u32 LE, source bytes. */
#include <stdio.h>
#include <stdlib.h>
#include "blake3.h"

static int hash_one(struct blake3 *h, unsigned stage, const char *path)
{
    FILE *f = fopen(path, "rb");
    long n;
    unsigned char *buf, hdr[8];
    unsigned i;
    if(!f){ perror(path); return 0; }
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    buf = malloc(n ? (size_t)n : 1);
    if(!buf || fread(buf, 1, (size_t)n, f) != (size_t)n){ fclose(f); free(buf); return 0; }
    fclose(f);
    for(i = 0; i < 4; i++){
        hdr[i] = (unsigned char)(stage >> (8*i));
        hdr[4+i] = (unsigned char)((unsigned long)n >> (8*i));
    }
    blake3_update(h, hdr, 8);
    blake3_update(h, buf, (unsigned long)n);
    free(buf);
    return 1;
}

int main(int argc, char **argv)
{
    struct blake3 h;
    unsigned char out[32];
    unsigned i;
    if(argc != 3){ fprintf(stderr, "usage: %s vs frag\n", argv[0]); return 2; }
    blake3_init(&h);
    if(!hash_one(&h, 0, argv[1]) || !hash_one(&h, 4, argv[2])) return 1;
    blake3_final(&h, out);
    for(i = 0; i < 32; i++) printf("%02x", out[i]);
    putchar('\n');
    return 0;
}
