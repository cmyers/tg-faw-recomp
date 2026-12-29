/*
 * ini.h: a settings file (tgvm.ini) described by tables of items. Each item is one key=value
 * line: its key, kind, where the value lives, its default, and the comment written above it. One
 * table drives reading the file, writing it and the defaults, so a setting is declared once.
 */
#ifndef TG_INI_H
#define TG_INI_H
#include <stdio.h>
#include <stddef.h>

typedef enum {
    INI_INT,      /* int: written "%d", read with atoi */
    INI_REAL,     /* double: written with the item's format, read with atof */
    INI_ONOFF,    /* int 1/0: written on/off; "on" (any case) or "1" reads as on, anything else off */
    INI_OFFON,    /* the same, the value kept inverted (movie_scanlines=on: scanline fill 0) */
    INI_CHOICE,   /* int: the index of one of names[], written as the name; read by name, any case
                   * (an unknown name leaves the value as it was) */
    INI_CUSTOM    /* no value of its own: read and write do it all */
} ini_kind;

typedef struct ini_item {
    const char *comment;          /* lines written above the key ("; ...\n"), or NULL */
    const char *key;              /* NULL for INI_CUSTOM items that take several keys */
    ini_kind kind;
    void *value;                  /* int * or double * (INI_REAL) */
    double def;                   /* the default value, as stored */
    const char *format;           /* INI_REAL: printf format of the value */
    const char *const *names;     /* INI_CHOICE */
    int nnames;
    int added;                    /* newer than some files: a file without this key is written again */
    int (*read)(const char *key, const char *value);   /* replaces the kind's reading: 1 = key taken */
    void (*write)(FILE *f);                             /* replaces the kind's key=value line */
    int seen;                     /* read since ini_defaults */
} ini_item;

#define INI_COUNT(t) ((int)(sizeof (t) / sizeof *(t)))

/* every item to its default, and not seen */
void ini_defaults(ini_item *items, int n);
/* the next key=value line of f, comments (';' first) and other lines skipped; spaces before the
 * key and the value are dropped. line is the caller's buffer. 0 at the end of the file. */
int ini_next(FILE *f, char *line, int size, char **key, char **value);
/* the item for key (any case) takes value; 1 = one of items took it */
int ini_set(ini_item *items, int n, const char *key, const char *value);
/* 1 if an item marked added was not in the file */
int ini_missing(const ini_item *items, int n);
/* the items' comments and key=value lines, in table order */
void ini_write(FILE *f, const ini_item *items, int n);
/* "on" (any case) or "1" */
int ini_on(const char *value);
/* case-insensitive compare (the C library's on each system) */
int ini_casecmp(const char *a, const char *b);
int ini_ncasecmp(const char *a, const char *b, size_t n);

#endif
