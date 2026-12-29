/* ini.c: settings files described by tables (see ini.h) */
#include "ini.h"
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define CASECMP _stricmp
#define NCASECMP _strnicmp
#else
#include <strings.h>
#define CASECMP strcasecmp
#define NCASECMP strncasecmp
#endif

int ini_casecmp(const char *a, const char *b) { return CASECMP(a, b); }
int ini_ncasecmp(const char *a, const char *b, size_t n) { return NCASECMP(a, b, n); }
int ini_on(const char *value) { return !CASECMP(value, "on") || !strcmp(value, "1"); }

void ini_defaults(ini_item *items, int n) {
    for (int i = 0; i < n; i++) {
        ini_item *it = &items[i];
        it->seen = 0;
        if (!it->value) continue;
        if (it->kind == INI_REAL) *(double *)it->value = it->def;
        else *(int *)it->value = (int)it->def;
    }
}

int ini_next(FILE *f, char *line, int size, char **key, char **value) {
    while (fgets(line, size, f)) {
        char *eq = strchr(line, '=');
        if (line[0] == ';' || !eq) continue;
        *eq = 0;
        char *k = line, *v = eq + 1;
        v[strcspn(v, "\r\n")] = 0;
        while (*k == ' ') k++;
        while (*v == ' ') v++;
        *key = k; *value = v;
        return 1;
    }
    return 0;
}

static void set_value(const ini_item *it, const char *v) {
    int *iv = it->value;
    switch (it->kind) {
    case INI_INT: *iv = atoi(v); break;
    case INI_REAL: *(double *)it->value = atof(v); break;
    case INI_ONOFF: *iv = ini_on(v); break;
    case INI_OFFON: *iv = !ini_on(v); break;
    case INI_CHOICE: for (int i = 0; i < it->nnames; i++) if (!CASECMP(v, it->names[i])) *iv = i; break;
    case INI_CUSTOM: break;
    }
}

int ini_set(ini_item *items, int n, const char *key, const char *value) {
    for (int i = 0; i < n; i++) {
        ini_item *it = &items[i];
        if (it->key && CASECMP(key, it->key)) continue;
        if (it->read) { if (!it->read(key, value)) continue; }
        else if (!it->key) continue;
        else set_value(it, value);
        it->seen = 1;
        return 1;
    }
    return 0;
}

int ini_missing(const ini_item *items, int n) {
    for (int i = 0; i < n; i++) if (items[i].added && !items[i].seen) return 1;
    return 0;
}

void ini_write(FILE *f, const ini_item *items, int n) {
    for (int i = 0; i < n; i++) {
        const ini_item *it = &items[i];
        const int *iv = it->value;
        if (it->comment) fputs(it->comment, f);
        if (it->write) { it->write(f); continue; }
        fprintf(f, "%s=", it->key);
        switch (it->kind) {
        case INI_INT: fprintf(f, "%d", *iv); break;
        case INI_REAL: fprintf(f, it->format, *(const double *)it->value); break;
        case INI_ONOFF: fputs(*iv ? "on" : "off", f); break;
        case INI_OFFON: fputs(*iv ? "off" : "on", f); break;
        case INI_CHOICE: fputs(it->names[*iv], f); break;
        case INI_CUSTOM: break;
        }
        fputs("\n", f);
    }
}
