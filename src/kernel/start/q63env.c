// InsomniacQ63: makes sure the phone shows the charging screen when it is off and plugged in.
// The bootloader reads "off-mode-charge" from its settings block in the partition "para": 16 KB at 128 KB, "ENV_v1" at
// both ends, name=value strings from byte 8, the sum of all bytes in between at the end. 1 is the factory value.
// usage: q63env PARTITION        prints what it found, writes only if the setting is 0
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define SIZE 0x4000
#define AT   0x20000
#define TAIL 0x3ff4

int main(int argc, char **argv)
{
	static const char sig[8] = "ENV_v1", key[] = "off-mode-charge=";
	static uint8_t e[SIZE], c[SIZE];
	uint32_t sum = 0, old;
	int fd, i;

	if (argc != 2 || (fd = open(argv[1], O_RDWR | O_CLOEXEC)) < 0) { puts("not readable"); return 1; }
	if (pread(fd, e, SIZE, AT) != SIZE || memcmp(e, sig, 8) || memcmp(e + TAIL, sig, 8)) { puts("unknown format, left alone"); return 1; }
	for (i = 8; i < TAIL; i++) sum += e[i];
	memcpy(&old, e + SIZE - 4, 4);
	if (old != sum) { puts("wrong checksum, left alone"); return 1; }
	for (i = 8; i < TAIL && e[i]; i += strnlen((char *)e + i, TAIL - i) + 1) {
		if (strncmp((char *)e + i, key, sizeof key - 1)) continue;
		i += sizeof key - 1;
		if (e[i] == '1' && !e[i + 1]) { puts("on"); return 0; }
		if (e[i] != '0' || e[i + 1]) { puts("unknown value, left alone"); return 1; }
		e[i] = '1'; sum++;
		memcpy(e + SIZE - 4, &sum, 4);
		if (pwrite(fd, e, SIZE, AT) != SIZE || fsync(fd) || pread(fd, c, SIZE, AT) != SIZE || memcmp(e, c, SIZE)) { puts("was off and can't be written"); return 1; }
		puts("was off, switched on again");
		return 0;
	}
	puts("not set, the bootloader's own default counts");
	return 0;
}
