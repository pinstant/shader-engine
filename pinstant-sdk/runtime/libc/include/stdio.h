// SPDX-License-Identifier: MIT
// stdio.h - Pinstant SDK libc subset (MIT; relicensed from the Pi400ConsoleProject by its authors). Files are the game's
// sandbox on the SD card (pin_abi.h fs_*): "x" reads the save folder then the
// game folder and writes to the save folder; "save:x" / "game:x" pick one.
// fopen("w") is atomic (temp file + rename at fclose). See
// docs/files-and-saves.md.
#ifndef _STDIO_H
#define _STDIO_H
#ifdef __cplusplus
extern "C" {
#endif
#include <stddef.h>
#include <stdarg.h>
#define EOF (-1)
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#define BUFSIZ 8192
#define FILENAME_MAX 400
#define FOPEN_MAX 64
#define L_tmpnam 32
#define TMP_MAX 10000
#define _IOFBF 0
#define _IOLBF 1
#define _IONBF 2
#ifndef _PIN_OFF_T
#define _PIN_OFF_T
typedef long off_t;
#endif
typedef struct libc_file FILE;
extern FILE *stdin, *stdout, *stderr;
int   printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int   sprintf(char *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
int   snprintf(char *s, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
int   vsprintf(char *s, const char *fmt, va_list ap);
int   vsnprintf(char *s, size_t n, const char *fmt, va_list ap);
int   vprintf(const char *fmt, va_list ap);
int   fprintf(FILE *f, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
int   vfprintf(FILE *f, const char *fmt, va_list ap);
int   sscanf(const char *s, const char *fmt, ...);
int   fscanf(FILE *f, const char *fmt, ...);
int   vfscanf(FILE *f, const char *fmt, va_list ap);
/* Compare the resolved namespace/path recorded at open (case-insensitive FAT).
 * This is path identity, not an inode/replacement detector: do not use it
 * across renames or replacements of an open file. Main context only. */
int   pin_file_same_path(FILE *a, FILE *b);
FILE *fopen(const char *name, const char *mode);
int   fclose(FILE *f);
size_t fread(void *p, size_t sz, size_t n, FILE *f);
size_t fwrite(const void *p, size_t sz, size_t n, FILE *f);
int   fseek(FILE *f, long off, int whence);
long  ftell(FILE *f);
int   fgetc(FILE *f);
int   getc(FILE *f);
int   ungetc(int c, FILE *f);
char *fgets(char *s, int n, FILE *f);
int   fputc(int c, FILE *f);
int   fputs(const char *s, FILE *f);
int   puts(const char *s);
int   putchar(int c);
int   fflush(FILE *f);
int   feof(FILE *f);
int   ferror(FILE *f);
void  clearerr(FILE *f);
void  rewind(FILE *f);
int   putc(int c, FILE *f);
int   remove(const char *name);
int   rename(const char *a, const char *b);
FILE *freopen(const char *name, const char *mode, FILE *f);
FILE *tmpfile(void);                      // in the save folder's tmp/, removed at fclose
char *tmpnam(char *s);                    // "save:/tmp/pin-tmpN"
int   setvbuf(FILE *f, char *buf, int mode, size_t size);   // accepted; streams buffer internally
void  setbuf(FILE *f, char *buf);
int   fseeko(FILE *f, off_t off, int whence);
off_t ftello(FILE *f);
int   fileno(FILE *f);                    // a POSIX fd for it (unistd.h read/write/close)
FILE *fdopen(int fd, const char *mode);
int   getchar(void);                      // EOF: there is no console input
void  perror(const char *s);
// In-memory read-only files (libc extension): fopen(name, "r") finds them
// before the card. The memory must stay valid.
int   ramfs_add(const char *name, void *data, size_t size);
long  ramfs_size(const char *name);                           // -1 if missing
// where printf/stdout/stderr text goes (libpin points it at the kernel log)
extern void (*libc_console_hook)(const char *s);
#ifdef __cplusplus
}
#endif
#endif
