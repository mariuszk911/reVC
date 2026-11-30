/* Print the first 24 hex digits of an ogles2 shader-record hash:
 * BLAKE3(stage u32 LE, length u32 LE, source bytes). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "blake3.h"

int main(int argc, char **argv)
{
    FILE *f;
    long n;
    unsigned char *buf, out[32];
    struct blake3 h;
    unsigned stage, i;
    unsigned char hdr[8];
    if(argc != 3){
        fprintf(stderr, "usage: %s <stage 0|4> <shader>\n", argv[0]);
        return 2;
    }
    stage = (unsigned)strtoul(argv[1], NULL, 0);
    f = fopen(argv[2], "rb");
    if(!f){ perror(argv[2]); return 1; }
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    buf = malloc(n ? (size_t)n : 1);
    if(!buf || fread(buf, 1, (size_t)n, f) != (size_t)n){ fclose(f); return 1; }
    fclose(f);
    for(i = 0; i < 4; i++){
        hdr[i] = (unsigned char)(stage >> (8*i));
        hdr[4+i] = (unsigned char)((unsigned long)n >> (8*i));
    }
    blake3_init(&h);
    blake3_update(&h, hdr, 8);
    blake3_update(&h, buf, (unsigned long)n);
    blake3_final(&h, out);
    for(i = 0; i < 12; i++)
        printf("%02x", out[i]);
    putchar('\n');
    free(buf);
    return 0;
}
