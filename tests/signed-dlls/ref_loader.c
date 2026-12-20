// Reference PE loader (see ref.h). The section layout follows map_image_into_view_impl()
// in dlls/ntdll/unix/virtual.c by hand; base relocations and ARM64X fixups are applied by
// Wine's own functions, which run.sh extracts from that file into wine_virtual_extract.inc.
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winnt.h"
#include "winternl.h"

#include "ref.h"

// ---- what the extracted Wine code needs ----
struct file_view { void *base; size_t size; };
#define FIXME(...) fprintf(stderr, "fixme: " __VA_ARGS__)
static void *image_wptr(void *addr) { return addr; }   // no primed runs here: write in place
#include "wine_virtual_extract.inc"

#define HOST_PAGE_MASK 0x3fffUL
#define ROUND_UP(v, mask) (((size_t)(v) + (mask)) & ~(size_t)(mask))

static int fail(char *err, size_t err_len, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, err_len, fmt, ap);
    va_end(ap);
    return -1;
}

int ref_load(const char *path, unsigned long long base, int ec_view, struct ref_image *img, char *err, size_t err_len) {
    struct stat st;
    unsigned char *file;
    int fd = open(path, O_RDONLY), ret = -1;

    memset(img, 0, sizeof *img);
    if (fd < 0 || fstat(fd, &st)) { if (fd >= 0) close(fd); return fail(err, err_len, "can't open"); }
    file = mmap(NULL, st.st_size ? st.st_size : 1, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (file == MAP_FAILED) return fail(err, err_len, "can't read");

    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)file;
    if (st.st_size < (off_t)sizeof(*dos) || dos->e_magic != IMAGE_DOS_SIGNATURE ||
        dos->e_lfanew < 0 || (size_t)dos->e_lfanew + sizeof(IMAGE_NT_HEADERS64) > (size_t)st.st_size) {
        fail(err, err_len, "no MZ/PE header");
        goto done;
    }
    const IMAGE_NT_HEADERS64 *fnt = (const IMAGE_NT_HEADERS64 *)(file + dos->e_lfanew);
    if (fnt->Signature != IMAGE_NT_SIGNATURE || fnt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        fail(err, err_len, "not PE32+");
        goto done;
    }
    unsigned nsec = fnt->FileHeader.NumberOfSections;
    const IMAGE_SECTION_HEADER *fsec = IMAGE_FIRST_SECTION(fnt);
    if (nsec > REF_MAX_SECTIONS || (const unsigned char *)(fsec + nsec) > file + st.st_size) {
        fail(err, err_len, "bad section table");
        goto done;
    }
    if (fnt->OptionalHeader.SectionAlignment & 0xfff) {
        fail(err, err_len, "mapped flat (section alignment %#x)", (unsigned)fnt->OptionalHeader.SectionAlignment);
        goto done;
    }

    // server/mapping.c get_image_params()
    size_t align_mask = fnt->OptionalHeader.SectionAlignment - 1;
    if (align_mask < 0xfff) align_mask = 0xfff;
    size_t total_size = ROUND_UP(fnt->OptionalHeader.SizeOfImage, align_mask);
    size_t header_size = fnt->OptionalHeader.SizeOfHeaders;
    size_t sec_end = (const unsigned char *)(fsec + nsec) - file;
    if (header_size < sec_end) header_size = sec_end;
    if (header_size > (size_t)st.st_size) header_size = st.st_size;
    size_t header_map_size = total_size;
    for (unsigned i = 0; i < nsec; i++)
        if (fsec[i].VirtualAddress < header_map_size) header_map_size = fsec[i].VirtualAddress;

    unsigned char *buf = mmap(NULL, ROUND_UP(total_size, HOST_PAGE_MASK), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (buf == MAP_FAILED) { fail(err, err_len, "out of memory"); goto done; }
    img->buf = buf;
    img->size = total_size;
    img->image_base = fnt->OptionalHeader.ImageBase;
    img->machine = fnt->FileHeader.Machine;
    img->nsec = nsec;

    // header: the file is mmap()ed over the host pages below the first section, the rest of
    // the header is read, and the header is zero-padded to the section alignment
    size_t mapped = header_map_size & ~HOST_PAGE_MASK;
    if (mapped > (size_t)st.st_size) mapped = st.st_size;
    memcpy(buf, file, mapped > header_size ? mapped : header_size);
    size_t header_end = ROUND_UP(header_size, align_mask);
    memset(buf + header_size, 0, header_end - header_size);
    img->header_end = header_end > header_map_size ? header_end : header_map_size;

    // sections
    for (unsigned i = 0; i < nsec; i++) {
        const IMAGE_SECTION_HEADER *s = &fsec[i];
        size_t map_size = ROUND_UP(s->Misc.VirtualSize ? s->Misc.VirtualSize : s->SizeOfRawData, align_mask);
        size_t file_start = s->PointerToRawData & ~(size_t)0x1ff;
        size_t file_size = ROUND_UP(s->SizeOfRawData + (s->PointerToRawData & 0x1ff), 0x1ff);
        if (file_size > map_size) file_size = map_size;

        memcpy(img->sec[i].name, s->Name, 8);
        img->sec[i].va = s->VirtualAddress;
        img->sec[i].map_size = map_size;
        img->sec[i].characteristics = s->Characteristics;
        if (s->VirtualAddress > total_size || s->VirtualAddress + map_size > total_size) {
            fail(err, err_len, "section %.8s outside the image", s->Name);
            goto done;
        }
        if ((s->Characteristics & IMAGE_SCN_MEM_SHARED) && (s->Characteristics & IMAGE_SCN_MEM_WRITE)) continue;
        if (!s->PointerToRawData || !file_size) continue;
        if (file_start + file_size > ROUND_UP(st.st_size, 0x1ff) || file_start + file_size > (size_t)st.st_size) {
            fail(err, err_len, "section %.8s truncated", s->Name);
            goto done;
        }
        memcpy(buf + s->VirtualAddress, file + file_start, file_size);
        if (file_size & align_mask) {
            size_t end = ROUND_UP(file_size, align_mask);
            if (end > map_size) end = map_size;
            memset(buf + s->VirtualAddress + file_size, 0, end - file_size);
        }
    }

    // from here on: Wine's code on the mapped image
    struct file_view view = { buf, total_size };
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(buf + dos->e_lfanew);
    IMAGE_SECTION_HEADER sections[REF_MAX_SECTIONS];
    IMAGE_DATA_DIRECTORY *dir;
    memcpy(sections, fsec, nsec * sizeof(*sections));

    if ((dir = get_data_dir(nt, total_size, IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG))) {
        const IMAGE_LOAD_CONFIG_DIRECTORY *cfg = (const void *)(buf + dir->VirtualAddress);
        ULONG size = dir->Size < cfg->Size ? dir->Size : cfg->Size;
        img->hybrid = size > offsetof(IMAGE_LOAD_CONFIG_DIRECTORY, CHPEMetadataPointer) && cfg->CHPEMetadataPointer;
        if (nt->FileHeader.Machine == IMAGE_FILE_MACHINE_ARM64 && ec_view) {
            update_arm64x_mapping(&view, nt, dir, sections);
            img->fixups = nt->FileHeader.Machine != IMAGE_FILE_MACHINE_ARM64;
        }
    }

    INT_PTR delta = base - fnt->OptionalHeader.ImageBase;
    if (delta && !(nt->FileHeader.Characteristics & IMAGE_FILE_RELOCS_STRIPPED)) {
        nt->OptionalHeader.ImageBase = base;
        if ((dir = get_data_dir(nt, total_size, IMAGE_DIRECTORY_ENTRY_BASERELOC))) {
            IMAGE_BASE_RELOCATION *rel = (IMAGE_BASE_RELOCATION *)(buf + dir->VirtualAddress);
            IMAGE_BASE_RELOCATION *end = (IMAGE_BASE_RELOCATION *)((char *)rel + dir->Size);

            while (rel && rel < end - 1 && rel->SizeOfBlock && rel->VirtualAddress < total_size)
                rel = process_relocation_block((char *)buf + rel->VirtualAddress, rel, delta);
            if (!rel) { fail(err, err_len, "unsupported relocation"); goto done; }
        }
    }
    ret = 0;

done:
    munmap(file, st.st_size ? st.st_size : 1);
    if (ret) ref_free(img);
    return ret;
}

void ref_free(struct ref_image *img) {
    if (img->buf) munmap(img->buf, ROUND_UP(img->size, HOST_PAGE_MASK));
    img->buf = NULL;
}

unsigned ref_export_rva(const struct ref_image *img, const char *name) {
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)img->buf;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(img->buf + dos->e_lfanew);
    IMAGE_DATA_DIRECTORY *dir = get_data_dir(nt, img->size, IMAGE_DIRECTORY_ENTRY_EXPORT);
    if (!dir) return 0;
    const IMAGE_EXPORT_DIRECTORY *exp = (const void *)(img->buf + dir->VirtualAddress);
    const DWORD *names = (const void *)(img->buf + exp->AddressOfNames);
    const WORD *ordinals = (const void *)(img->buf + exp->AddressOfNameOrdinals);
    const DWORD *funcs = (const void *)(img->buf + exp->AddressOfFunctions);
    for (DWORD i = 0; i < exp->NumberOfNames; i++)
        if (!strcmp((const char *)img->buf + names[i], name)) return funcs[ordinals[i]];
    return 0;
}
