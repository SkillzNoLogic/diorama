// Reference PE loader for the signed-DLL host test: lays an image out the way Wine's
// map_image_into_view_impl() does, with Wine's own relocation / ARM64X fixup code.
#ifndef SIGNED_DLLS_REF_H
#define SIGNED_DLLS_REF_H
#include <stddef.h>

#define REF_MAX_SECTIONS 96
#define REF_SCN_EXECUTE 0x20000000u
#define REF_SCN_WRITE   0x80000000u
#define REF_SCN_SHARED  0x10000000u

struct ref_section {
    char     name[9];
    unsigned va, map_size, characteristics;
};

struct ref_image {
    unsigned char     *buf;         // the image as mapped for `base` (anonymous memory, `size` bytes)
    size_t             size;        // SizeOfImage rounded up as Wine does
    unsigned long long image_base;  // preferred base in the file
    unsigned           machine;     // 0xaa64 ARM64 (incl. ARM64X), 0x8664
    int                hybrid;      // has CHPE metadata (ARM64EC code)
    int                fixups;      // ARM64X fixups were applied (ec_view of an ARM64X image)
    unsigned           header_end;  // end of the header area
    unsigned           nsec;
    struct ref_section sec[REF_MAX_SECTIONS];
};

// Returns 0 and fills img, or -1 with a message in err (not a PE32+ image, ...).
int ref_load(const char *path, unsigned long long base, int ec_view, struct ref_image *img, char *err, size_t err_len);
void ref_free(struct ref_image *img);
// RVA of an exported function of the image (as laid out in img->buf), 0 if not found.
unsigned ref_export_rva(const struct ref_image *img, const char *name);
#endif
