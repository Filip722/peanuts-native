// Experimental, data-only linker for little-endian ARM32 modules.
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct {
    const uint8_t *file;
    size_t length;
    uint32_t base; // guest address of module virtual address zero
} A32Input;

typedef struct {
    const char *name;
    uint32_t address; // guest address, never a host function pointer
} A32Import;

typedef struct A32Set A32Set;

// Input buffers and imports are borrowed only for this call. On success return
// NULL and transfer the entire set to *out. On failure *out is NULL.
const char *a32_load(const A32Input *files, size_t count, const A32Import *imports, size_t nimports,
                     A32Set **out);
// Raw NSO0 files in resolution order. Require explicit A32 process metadata.
// Never mix ELF and NSO inputs. Ownership and failure behavior match a32_load.
const char *a32_load_nso(const A32Input *files, size_t count, const uint8_t *npdm, size_t npdm_length,
                         const A32Import *imports, size_t nimports, A32Set **out);
void a32_free(A32Set *set);
const uint8_t *a32_image(const A32Set *set, size_t module, uint32_t *size);
int a32_symbol(const A32Set *set, size_t module, const char *name, uint32_t *guest);
// Every defined global or weak function a module exports, as guest address and size.
void a32_each_function(const A32Set *set, size_t module,
                       void (*visit)(void *ctx, const char *name, uint32_t guest, uint32_t size), void *ctx);
int a32_index_valid(const uint8_t *index, size_t length, uint32_t text_size, uint32_t code_size);
