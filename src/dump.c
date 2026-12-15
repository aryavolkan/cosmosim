#include "dump.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static char dump_dir[1024];
static FILE *index_file = NULL;
static int frames_written = 0;

int dump_begin(const char *dir, double dt)
{
    mkdir(dir, 0755);
    snprintf(dump_dir, sizeof(dump_dir), "%s", dir);
    char path[1100];
    snprintf(path, sizeof(path), "%s/cosmosim.json", dir);
    index_file = fopen(path, "w");
    if (!index_file)
        return -1;
    frames_written = 0;
    fprintf(index_file, "{\"format\": \"cosmosim-dump/1\", \"dt\": %.17g, \"frames\": [", dt);
    return 0;
}

static void put_f32(unsigned char *p, float v)
{
    memcpy(p, &v, 4);
}
static void put_u32(unsigned char *p, uint32_t v)
{
    memcpy(p, &v, 4);
}

int dump_frame(const Body *bodies, int n, int frame, double time)
{
    if (!index_file)
        return -1;
    char name[64], path[1200];
    snprintf(name, sizeof(name), "bodies_%06d.bin", frame);
    snprintf(path, sizeof(path), "%s/%s", dump_dir, name);
    FILE *f = fopen(path, "wb");
    if (!f)
        return -1;
    unsigned char hdr[20] = {'C', 'S', 'D', '1'};
    put_u32(hdr + 4, 1);
    put_u32(hdr + 8, 0); /* patched below */
    memcpy(hdr + 12, &time, 8);
    fwrite(hdr, 1, 20, f);
    uint32_t written = 0;
    unsigned char rec[64];
    for (int i = 0; i < n; i++) {
        const Body *b = &bodies[i];
        if (b->mass <= 0.0)
            continue;
        put_f32(rec + 0, (float)b->x);
        put_f32(rec + 4, (float)b->y);
        put_f32(rec + 8, (float)b->z);
        put_f32(rec + 12, (float)b->vx);
        put_f32(rec + 16, (float)b->vy);
        put_f32(rec + 20, (float)b->vz);
        put_f32(rec + 24, (float)b->mass);
        put_u32(rec + 28, (uint32_t)b->type);
        put_f32(rec + 32, (float)b->spin_x);
        put_f32(rec + 36, (float)b->spin_y);
        put_f32(rec + 40, (float)b->spin_z);
        put_f32(rec + 44, (float)b->accretion_rate);
        put_f32(rec + 48, (float)b->luminosity);
        put_f32(rec + 52, (float)b->density);
        put_f32(rec + 56, (float)b->internal_energy);
        put_u32(rec + 60, (uint32_t)b->id);
        fwrite(rec, 1, 64, f);
        written++;
    }
    fseek(f, 8, SEEK_SET);
    put_u32(hdr + 8, written);
    fwrite(hdr + 8, 1, 4, f);
    fclose(f);
    fprintf(
        index_file, "%s{\"t\": %.17g, \"file\": \"%s\"}", frames_written ? ", " : "", time, name);
    frames_written++;
    return (int)written;
}

void dump_end(void)
{
    if (!index_file)
        return;
    fprintf(index_file, "]}\n");
    fclose(index_file);
    index_file = NULL;
}
