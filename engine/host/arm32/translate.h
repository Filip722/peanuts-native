// Opt-in ARM32 translation of a fully linked set. Outputs stay non-executable.
#pragma once
#include "loader.h"

typedef struct A32Translation A32Translation;
typedef struct {
    uint32_t guest_base, text_start, text_size; // text_size includes any leading ELF gap
    uint32_t code_size, lowered, fallback;      // byte length, then guest word counts
    const uint32_t *code;                       // ARM64 words padded to 16 KiB
    const uint32_t *index;                      // 4 header words + text_size/4 byte offsets
} A32Code;

// limit bounds the combined output bytes for all modules, including indexes.
// The caller retains the linked images. No partial result escapes on error.
const char *a32_translate(const A32Set *set, size_t limit, A32Translation **out);
const A32Code *a32_code(const A32Translation *translation, size_t module);
void a32_translation_free(A32Translation *translation);
