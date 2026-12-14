// Adapt the desktop GLSL 1.50 dialect with paired OutputVx / InputPx varying macros.
// Only those sources need changes. Ordinary GLSL ES, including the same engine's
// opening movies, goes to the driver with the caller's original lengths.
#ifndef VKA_GL150_H
#define VKA_GL150_H
#include <regex.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// The patterns below select one operand (or macro invocation) at a time.
// Retain the surrounding expression and replace just capture 1, using capture 2.
static int vkg_gl150_edit(char **text, const char *pattern, const char *prefix, const char *suffix) {
    regex_t re;
    if (regcomp(&re, pattern, REG_EXTENDED)) return 0;
    size_t off = 0, length = strlen(*text);
    regmatch_t m[3];
    int ok = 1;
    while (regexec(&re, *text + off, 3, m, 0) == 0) {
        size_t at = off + m[1].rm_so, end = off + m[1].rm_eo;
        size_t a = strlen(prefix), b = strlen(suffix);
        size_t keep = m[2].rm_so < 0 ? 0 : (size_t)(m[2].rm_eo - m[2].rm_so);
        if (length > SIZE_MAX - a - b - 1) { ok = 0; break; }
        size_t next = length - (end - at) + a + keep + b;
        char *out = malloc(next + 1);
        if (!out) { ok = 0; break; }
        memcpy(out, *text, at);
        memcpy(out + at, prefix, a);
        if (keep) memcpy(out + at + a, *text + off + m[2].rm_so, keep);
        memcpy(out + at + a + keep, suffix, b);
        memcpy(out + at + a + keep + b, *text + end, length - end + 1);
        free(*text);
        *text = out;
        length = next;
        off = at + a + keep + b;
    }
    regfree(&re);
    return ok;
}

static char *vkg_gl150(int count, const char *const *parts, const int *lengths) {
    static const char desktop[] = "#version 150\n";
    static const char es[] = "#version 320 es\nprecision highp float; precision highp int;\n"
        "precision highp sampler2DShadow; precision highp sampler3D; precision highp sampler2DArray;\n";
    if (count < 1 || !parts || !parts[0] ||
        (lengths && lengths[0] >= 0 && (size_t)lengths[0] < sizeof desktop - 1) ||
        strncmp(parts[0], desktop, sizeof desktop - 1)) return NULL;
    size_t size = sizeof es;
    for (int i = 0; i < count; i++) {
        if (!parts[i]) return NULL;
        size_t n = lengths && lengths[i] >= 0 ? (size_t)lengths[i] : strlen(parts[i]);
        if (n > SIZE_MAX - size) return NULL;
        size += n;
    }
    char *text = malloc(size);
    if (!text) return NULL;
    memcpy(text, es, sizeof es - 1);
    size_t pos = sizeof es - 1;
    for (int i = 0; i < count; i++) {
        size_t n = lengths && lengths[i] >= 0 ? (size_t)lengths[i] : strlen(parts[i]);
        size_t skip = i == 0 ? sizeof desktop - 1 : 0;
        memcpy(text + pos, parts[i] + skip, n - skip);
        pos += n - skip;
    }
    text[pos] = 0;
    if (!strstr(text, "#define OutputVx(") || !strstr(text, "#define InputPx(") ||
        !strstr(text, "vx_##") || memchr(text, 0, pos)) { free(text); return NULL; }

    static const struct { const char *pattern, *prefix, *suffix; } changes[] = {
        // ES does not support joining tokens with ##. Expand the varying accessors.
        {"(#define (OutputVx|InputPx)[^\n]*)", "// ", ""},
        {"(OutputVx[(]([_[:alnum:]]+)[)])", "vx_", ""},
        {"(InputPx[(]([_[:alnum:]]+)[)])", "vx_", ""},
        // Float expressions whose integer operands the desktop compiler promoted.
        {"[(*] *(([0-9]+)) *[*] *PI", "", ".0"},
        {"pow[(][^,;\n]+, *(([0-9]+))[)]", "", ".0"},
        {"textureLod[(][^,;\n]+,[^,;\n]+, *(([[:alnum:]_]+))[)]", "float(", ")"},
        {"float +[[:alnum:]_]+ *= *(([(][[:alnum:]_]+ */ *[0-9]+[)]))", "float(", ")"},
        {"= *((iv[.]([xy]))) *;", "float(", ")"},
        {"[)] *[*] *(([0-9]+)) *;", "", ".0"},
        {"[)] *[*] *(([0-9]+)) *- *[0-9]+ *;", "", ".0"},
        {"[*] *[0-9]+[.]0 *- *(([0-9]+)) *;", "", ".0"},
    };
    for (size_t i = 0; i < sizeof changes / sizeof changes[0]; i++) {
        if (!vkg_gl150_edit(&text, changes[i].pattern, changes[i].prefix, changes[i].suffix)) {
            free(text);
            return NULL;
        }
    }
    return text;
}
#endif
