/*
 * ramread: writes the RAM controller's current settings and training results to a text file.
 * Only reads. The registers are read through the kernel's own /proc/clkdbg "reg_read".
 */
#include <dirent.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define OUT "/data/local/tmp/q63_ram.txt"

static int reg_read(uint32_t addr, uint32_t *val)
{
    char buf[256];
    int fd = open("/proc/clkdbg", O_WRONLY);

    if (fd < 0)
        return -1;
    int n = snprintf(buf, sizeof(buf), "reg_read 0x%x", addr);
    int w = write(fd, buf, n);
    close(fd);
    if (w != n)
        return -1;

    fd = open("/proc/clkdbg", O_RDONLY);
    if (fd < 0)
        return -1;
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return -1;
    buf[n] = 0;

    char *p = strstr(buf, "): 0x");
    if (!p)
        return -1;
    *val = strtoul(p + 3, NULL, 16);
    return 0;
}

static void range(FILE *out, const char *name, uint32_t base, uint32_t from, uint32_t to, int *bad)
{
    fprintf(out, "# %s\n", name);
    for (uint32_t o = from; o < to; o += 4) {
        uint32_t v;

        if (reg_read(base + o, &v))
            (*bad)++;
        else
            fprintf(out, "%08x %08x\n", base + o, v);
    }
}

static void text(FILE *out, const char *path)
{
    char buf[4096];
    int fd = open(path, O_RDONLY);
    int n = fd < 0 ? -1 : (int)read(fd, buf, sizeof(buf) - 1);

    if (fd >= 0)
        close(fd);
    buf[n > 0 ? n : 0] = 0;
    fprintf(out, "%s = %s%s", path, buf, n > 0 && buf[n - 1] == '\n' ? "" : "\n");
}

static void regulators(FILE *out)
{
    DIR *d = opendir("/sys/class/regulator");
    struct dirent *e;
    char path[512];

    while (d && (e = readdir(d))) {
        if (e->d_name[0] == '.')
            continue;
        snprintf(path, sizeof(path), "/sys/class/regulator/%s/name", e->d_name);
        text(out, path);
        snprintf(path, sizeof(path), "/sys/class/regulator/%s/microvolts", e->d_name);
        text(out, path);
    }
    if (d)
        closedir(d);
}

int main(void)
{
    int bad = 0;
    FILE *out = fopen(OUT, "w");

    if (!out) {
        puts("Can't write " OUT ". Run it with su.");
        return 1;
    }
    text(out, "/proc/version");
    range(out, "dramc channel A", 0x1022a000, 0x000, 0x1a00, &bad);
    range(out, "dramc channel B", 0x10232000, 0x000, 0x1a00, &bad);
    range(out, "phy channel A", 0x10228000, 0x000, 0x1b00, &bad);
    range(out, "phy channel B", 0x10230000, 0x000, 0x1b00, &bad);
    range(out, "clocks", 0x1000c000, 0x000, 0x400, &bad);
    range(out, "watchdog", 0x10007000, 0x000, 0x030, &bad);
    regulators(out);
    fclose(out);
    chmod(OUT, 0644);
    printf("%s, %d registers could not be read\n", OUT, bad);
    return 0;
}
