#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __QNXNTO__
#include <devctl.h>
#include <fcntl.h>
#include <stddef.h>
#include <sys/elf.h>
#include <sys/procfs.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#include <elf.h>
#endif

enum {
    MAX_FILE_BYTES = 32 * 1024 * 1024,
    MAX_STRING_BYTES = 2 * 1024 * 1024,
    MAX_NAME = 192,
    MAX_SYMBOLS = 100
};

static int range_ok(long size, uint64_t offset, size_t count)
{
    return offset <= (uint64_t)size && count <= (uint64_t)size - offset;
}

static int read_at(FILE *file, long size, uint64_t offset, void *out, size_t count)
{
    return range_ok(size, offset, count) && fseek(file, (long)offset, SEEK_SET) == 0 &&
           fread(out, 1, count, file) == count;
}

static int section_at(FILE *file, long size, const Elf32_Ehdr *header,
                      unsigned int index, Elf32_Shdr *section)
{
    uint64_t offset = (uint64_t)header->e_shoff + (uint64_t)index * sizeof(*section);
    return index < header->e_shnum && read_at(file, size, offset, section, sizeof(*section));
}

static int candidate_name(const char *name, size_t length)
{
    char lower[MAX_NAME + 1];
    size_t i;

    if (length == 0 || length > MAX_NAME)
        return 0;
    for (i = 0; i < length; i++) {
        unsigned char ch = (unsigned char)name[i];
        if (!(isalnum(ch) || ch == '_' || ch == '.' || ch == '@' || ch == '$'))
            return 0;
        lower[i] = (char)tolower(ch);
    }
    lower[length] = '\0';
    return strstr(lower, "spp") || strstr(lower, "sdp") || strstr(lower, "rfcomm") ||
           strstr(lower, "carplay") || strstr(lower, "iap") || strstr(lower, "register") ||
           strstr(lower, "discover");
}

static const char *inspect_symbols(FILE *file, long size, const Elf32_Ehdr *header,
                                   const Elf32_Shdr *symbols)
{
    Elf32_Shdr strings;
    char *names;
    unsigned int emitted = 0;
    uint32_t index;
    const char *result = "completed";

    if (symbols->sh_entsize != sizeof(Elf32_Sym) ||
        symbols->sh_size % sizeof(Elf32_Sym) != 0 ||
        !range_ok(size, symbols->sh_offset, symbols->sh_size) ||
        !section_at(file, size, header, symbols->sh_link, &strings) ||
        strings.sh_type != SHT_STRTAB || strings.sh_size == 0 ||
        strings.sh_size > MAX_STRING_BYTES ||
        !range_ok(size, strings.sh_offset, strings.sh_size))
        return "invalid_symbol_table";

    names = malloc(strings.sh_size);
    if (!names)
        return "out_of_memory";
    if (!read_at(file, size, strings.sh_offset, names, strings.sh_size) ||
        fseek(file, (long)symbols->sh_offset, SEEK_SET) != 0) {
        free(names);
        return "read_failed";
    }

    for (index = 0; index < symbols->sh_size / sizeof(Elf32_Sym); index++) {
        Elf32_Sym symbol;
        const char *name, *end;
        unsigned int binding, visibility;
        size_t remaining;

        if (fread(&symbol, sizeof(symbol), 1, file) != 1) {
            result = "read_failed";
            break;
        }
        binding = ELF32_ST_BIND(symbol.st_info);
        visibility = symbol.st_other & 3u;
        if ((binding != STB_GLOBAL && binding != STB_WEAK) ||
            ELF32_ST_TYPE(symbol.st_info) != STT_FUNC ||
            (visibility != 0 && visibility != 3) ||
            symbol.st_shndx == SHN_UNDEF || symbol.st_name >= strings.sh_size)
            continue;

        name = names + symbol.st_name;
        remaining = strings.sh_size - symbol.st_name;
        if (remaining > MAX_NAME + 1)
            remaining = MAX_NAME + 1;
        end = memchr(name, '\0', remaining);
        if (!end || !candidate_name(name, (size_t)(end - name)))
            continue;
        if (emitted == MAX_SYMBOLS) {
            result = "limit_reached";
            break;
        }
        printf("api_symbol=%s\n", name);
        emitted++;
    }

    free(names);
    printf("api_symbol_count=%u\n", emitted);
    return result;
}

static const char *inspect(FILE *file)
{
    Elf32_Ehdr header;
    long size;
    unsigned int index;

    if (fseek(file, 0, SEEK_END) != 0 || (size = ftell(file)) < 0)
        return "size_unavailable";
    if (size > MAX_FILE_BYTES)
        return "file_too_large";
    if (!read_at(file, size, 0, &header, sizeof(header)) ||
        memcmp(header.e_ident, "\177ELF", 4) != 0 ||
        header.e_ident[EI_CLASS] != ELFCLASS32 || header.e_ident[EI_DATA] != ELFDATA2LSB ||
        header.e_machine != EM_ARM || header.e_type != ET_DYN ||
        header.e_shentsize != sizeof(Elf32_Shdr))
        return "unsupported_elf";
    if (!range_ok(size, header.e_shoff, (size_t)header.e_shnum * sizeof(Elf32_Shdr)))
        return "invalid_section_table";

    for (index = 0; index < header.e_shnum; index++) {
        Elf32_Shdr section;
        if (!section_at(file, size, &header, index, &section))
            return "invalid_section_table";
        if (section.sh_type == SHT_DYNSYM)
            return inspect_symbols(file, size, &header, &section);
    }
    return "dynamic_symbol_table_not_seen";
}

static int inspect_file(const char *path)
{
    const char *result = "file_unavailable";
    FILE *file;

    file = fopen(path, "rb");
    if (file) {
        result = inspect(file);
        fclose(file);
    }
    printf("api_symbol_inventory=%s\n", result);
    return strcmp(result, "completed") != 0 && strcmp(result, "limit_reached") != 0;
}

#ifdef __QNXNTO__
enum { MAP_PATH_BYTES = 1024, MAX_MAPPINGS = 2048 };

static const char *path_basename(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static int bluetooth_library(const char *path)
{
    const char *name = path_basename(path);
    const char *suffix;
    unsigned int i;
    static const char *const names[] = {"BtStack_API.so", "BT_Service_API.so"};

    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        suffix = strstr(name, names[i]);
        if (suffix) {
            suffix += strlen(names[i]);
            if (*suffix == '\0' || (*suffix == '.' && suffix[1] >= '0' && suffix[1] <= '9'))
                return (int)i;
        }
    }
    return -1;
}

static int system_path(const char *path, char *out, size_t size)
{
    const char *relative = *path == '/' ? path + 1 : path;
    const char *cursor;
    int written;

    if (strncmp(relative, "fs/mp/", 6) != 0 && strncmp(relative, "usr/lib/", 8) != 0 &&
        strncmp(relative, "lib/", 4) != 0 && strncmp(relative, "proc/boot/", 10) != 0 &&
        strncmp(relative, "apps/", 5) != 0)
        return 0;
    if (strstr(relative, "/../") || strstr(relative, "//"))
        return 0;
    for (cursor = relative; *cursor; cursor++) {
        unsigned char ch = (unsigned char)*cursor;
        if (!(isalnum(ch) || ch == '_' || ch == '.' || ch == '/' || ch == '-' || ch == '+'))
            return 0;
    }
    written = snprintf(out, size, "/%s", relative);
    return written > 0 && (size_t)written < size;
}

static const char *inspect_process_maps(int fd, procfs_debuginfo *info, size_t debug_size)
{
    procfs_mapinfo *maps;
    char *path = (char *)info + offsetof(procfs_debuginfo, path);
    int count = 0, capacity, rc, i;
    unsigned int queries_ok = 0;
    unsigned int found[2] = {0, 0};
    unsigned int unresolved[2] = {0, 0};

    rc = devctl(fd, DCMD_PROC_MAPINFO, NULL, 0, &count);
    if (rc != 0 || count <= 0 || count > MAX_MAPPINGS) {
        printf("mapping_count_status=%d\n", rc);
        return "mapping_count_unavailable_or_out_of_range";
    }
    capacity = count < MAX_MAPPINGS - 16 ? count + 16 : MAX_MAPPINGS;
    maps = calloc((size_t)capacity, sizeof(*maps));
    if (!maps)
        return "out_of_memory";

    rc = devctl(fd, DCMD_PROC_MAPINFO, maps, (size_t)capacity * sizeof(*maps), &count);
    if (rc != 0 || count <= 0 || count > capacity) {
        free(maps);
        printf("mapping_rows_status=%d\n", rc);
        return "mapping_rows_unavailable_or_out_of_range";
    }

    for (i = 0; i < count; i++) {
        char resolved[MAP_PATH_BYTES + 2];
        struct stat details;
        int library;

        memset(info, 0, debug_size);
        info->vaddr = maps[i].vaddr;
        if (devctl(fd, DCMD_PROC_MAPDEBUG, info, debug_size, NULL) != 0 ||
            !memchr(path, '\0', MAP_PATH_BYTES))
            continue;
        queries_ok++;
        library = bluetooth_library(path);
        if (library < 0 || found[library])
            continue;
        if (!system_path(path, resolved, sizeof(resolved))) {
            unresolved[library] = 1;
            continue;
        }

        found[library] = 1;
        printf("mapped_library_file=%s\n", resolved);
        if (stat(resolved, &details) == 0 && S_ISREG(details.st_mode))
            inspect_file(resolved);
        else
            puts("api_symbol_inventory=mapped_path_not_readable_as_file");
    }
    free(maps);
    printf("mapping_path_queries_succeeded=%u\n", queries_ok);
    if (!found[0])
        printf("mapped_btstack_api=%s\n", unresolved[0] ? "location_not_resolved" : "not_observed");
    if (!found[1])
        printf("mapped_bt_service_api=%s\n", unresolved[1] ? "location_not_resolved" : "not_observed");
    return queries_ok ? "completed" : "paths_unavailable";
}

static int inspect_bt_service(const char *pid)
{
    char proc_path[48], *name;
    procfs_debuginfo *info;
    const size_t debug_size = offsetof(procfs_debuginfo, path) + MAP_PATH_BYTES;
    const char *result = "process_identity_unverified";
    size_t i, length = strlen(pid);
    int fd;

    if (length == 0 || length > 10)
        return 2;
    for (i = 0; i < length; i++) {
        if (pid[i] < '0' || pid[i] > '9')
            return 2;
    }
    snprintf(proc_path, sizeof(proc_path), "/proc/%s/as", pid);
    fd = open(proc_path, O_RDONLY);
    if (fd < 0) {
        printf("mapping_inventory=process_open_failed\n");
        return 1;
    }

    info = calloc(1, debug_size);
    if (!info) {
        close(fd);
        puts("mapping_inventory=out_of_memory");
        return 1;
    }
    name = (char *)info + offsetof(procfs_debuginfo, path);
    if (devctl(fd, DCMD_PROC_MAPDEBUG_BASE, info, debug_size, NULL) == 0 &&
        memchr(name, '\0', MAP_PATH_BYTES) && strcmp(path_basename(name), "BT_Service") == 0)
        result = inspect_process_maps(fd, info, debug_size);
    free(info);
    close(fd);
    printf("mapping_inventory=%s\n", result);
    return strcmp(result, "completed") != 0;
}
#endif

int main(int argc, char **argv)
{
#ifdef __QNXNTO__
    if (argc == 3 && strcmp(argv[1], "--mapped") == 0)
        return inspect_bt_service(argv[2]);
#endif
    if (argc != 2)
        return 2;
    return inspect_file(argv[1]);
}
