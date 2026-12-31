#include <atomic>
#include "pack_extension_language.h"
#include "pack_extensions.h"
#include "server_pack_resources.h"
#include "pack_work.h"
#include "../hook_manager.h"
#include "../state.h"
#include "../commands/native_types.h"
#include "resource_pack_manager_view.h"

enum { LANGUAGE_BYTES = 2 * 1024 * 1024, LANGUAGE_ENTRIES = 8192, LANGUAGE_LOCALES = 32 };

struct Translation {
    Translation *next;
    u32 hash;
    const char *value;
};
struct TextFile {
    TextFile *next;
    u8 *bytes;
    u32 length;
};
struct Locale {
    Locale *next;
    char name[32];
    Translation *entries;
    TextFile *files;
    u32 bytes, count;
};
constinit static Locale *locales{};
constinit static u32 locale_count{}, retained_bytes{};
constinit static std::atomic_flag lock{};

static int add_file(Locale *locale, void *pack, const char *language) {
    char path[64] = "texts/";
    u32 length = text_len(language);
    cp(path + 6, language, length);
    cp(path + 6 + length, ".lang", 6);
    u8 *bytes = nullptr;
    u32 size;
    int read = server_pack_resources_read(pack, path, &bytes, &size);
    if (!read) {
        return 1;
    }
    if (read < 0 || !bytes || sizeof(TextFile) + 1u > LANGUAGE_BYTES - retained_bytes - locale->bytes ||
        size > LANGUAGE_BYTES - retained_bytes - locale->bytes - sizeof(TextFile) - 1u) {
        if (bytes) {
            s->host.heap_free(bytes);
        }
        return 0;
    }
    u8 *terminated = static_cast<u8 *>(s->host.heap_alloc(size + 1));
    if (!terminated) {
        s->host.heap_free(bytes);
        return 0;
    }
    cp(terminated, bytes, size);
    terminated[size] = 0;
    s->host.heap_free(bytes);
    bytes = terminated;
    TextFile *file = static_cast<TextFile *>(s->host.heap_alloc(sizeof(*file)));
    if (!file) {
        s->host.heap_free(bytes);
        return 0;
    }
    *file = (TextFile){locale->files, bytes, size};
    locale->files = file;
    locale->bytes += size + 1u + sizeof(*file);
    u32 at = size >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf ? 3 : 0;
    while (at < size) {
        u32 start = at;
        u32 equal = size;
        while (at < size && bytes[at] != '\n' && bytes[at] != '\r') {
            if (!bytes[at]) {
                return 0;
            }
            if (bytes[at] == '=' && equal == size) {
                equal = at;
            }
            at++;
        }
        while (at < size && (bytes[at] == '\n' || bytes[at] == '\r')) {
            bytes[at++] = 0;
        }
        if (equal == size || equal == start || bytes[start] == '#') {
            continue;
        }
        bytes[equal] = 0;
        u32 hash = reinterpret_cast<u32 (*)(const char *)>(SEAM_StringUtils_hashCode)(
            reinterpret_cast<const char *>(bytes) + start);
        Translation *entry;
        for (entry = locale->entries; entry; entry = entry->next) {
            if (entry->hash == hash) {
                break;
            }
        }
        if (entry) {
            continue;
        }
        if (locale->count == LANGUAGE_ENTRIES || sizeof(*entry) > LANGUAGE_BYTES - retained_bytes - locale->bytes) {
            return 0;
        }
        entry = static_cast<Translation *>(s->host.heap_alloc(sizeof(*entry)));
        if (!entry) {
            return 0;
        }
        *entry = (Translation){locale->entries, hash, reinterpret_cast<const char *>(bytes) + equal + 1};
        locale->entries = entry;
        locale->bytes += sizeof(*entry);
        locale->count++;
    }
    return 1;
}

static void release(Locale *locale) {
    while (locale->entries) {
        Translation *next = locale->entries->next;
        s->host.heap_free(locale->entries);
        locale->entries = next;
    }
    while (locale->files) {
        TextFile *next = locale->files->next;
        s->host.heap_free(locale->files->bytes);
        s->host.heap_free(locale->files);
        locale->files = next;
    }
    s->host.heap_free(locale);
}

/* the player's language, or English for a name that couldn't be one of a file */
static const char *language_name(void *manager) {
    const char *selected;
    u32 length;
    if (!native_string_view(&resource_pack_manager_view(manager)->language, &selected, &length) || !length ||
        length >= 32) {
        return "en_US";
    }
    for (u32 i = 0; i < length; i++) {
        if (!((selected[i] >= 'a' && selected[i] <= 'z') || (selected[i] >= 'A' && selected[i] <= 'Z') ||
              selected[i] == '_')) {
            return "en_US";
        }
    }
    return selected;
}

static const char *extension_lookup(u32 hash) {
    void *manager = pack_extensions_manager();
    if (!manager) {
        return nullptr;
    }
    const char *name = language_name(manager);
    while (std::atomic_flag_test_and_set_explicit(&lock, std::memory_order_acquire)) {
        pack_work_sleep();
    }
    Locale *locale;
    for (locale = locales; locale; locale = locale->next) {
        if (streq(locale->name, name)) {
            break;
        }
    }
    if (!locale && locale_count < LANGUAGE_LOCALES && sizeof(Locale) <= LANGUAGE_BYTES - retained_bytes) {
        locale = static_cast<Locale *>(s->host.heap_alloc(sizeof(*locale)));
        if (locale) {
            zero(locale, sizeof(*locale));
            locale->bytes = sizeof(*locale);
            cp(locale->name, name, text_len(name) + 1);
            void *const *packs;
            unsigned count = pack_extensions_layers(&packs);
            int valid = 1;
            for (unsigned i = 0; valid && i < count; i++) {
                valid = add_file(locale, packs[i], name);
                if (valid && !streq(name, "en_US")) {
                    valid = add_file(locale, packs[i], "en_US");
                }
            }
            if (valid) {
                locale->next = locales;
                locales = locale;
                locale_count++;
                retained_bytes += locale->bytes;
            } else {
                release(locale);
                locale = nullptr;
            }
        }
    }
    const char *result = nullptr;
    if (locale) {
        for (Translation *entry = locale->entries; entry; entry = entry->next) {
            if (entry->hash == hash) {
                result = entry->value;
                break;
            }
        }
    }
    /* published locale buffers stay alive until process exit, including after
       another thread or a language change performs a subsequent lookup */
    std::atomic_flag_clear_explicit(&lock, std::memory_order_release);
    return result;
}

/* what the packs of the server being played on call things. It comes before the game's own names, as their textures do.
   Kept until the process exits: a name may still be being read when the server is left, and the next visit, or a switch
   back to a language used before, finds it here */
struct ServerNames {
    ServerNames *next;
    Locale *locale;
    u32 count;
    const Translation *sorted[];
};
constinit static ServerNames *server_names{};
constinit static std::atomic<const ServerNames *> server_current{};
constinit static u32 server_bytes{};

static const char *server_lookup(u32 hash) {
    const ServerNames *names = server_current.load(std::memory_order_acquire);
    if (!names) {
        return nullptr;
    }
    u32 low = 0, high = names->count;
    while (low < high) {
        const u32 middle = (low + high) / 2;
        const Translation *entry = names->sorted[middle];
        if (entry->hash == hash) {
            return entry->value;
        }
        if (entry->hash < hash) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }
    return nullptr;
}

static int same_names(const ServerNames *left, const ServerNames *right) {
    if (left->count != right->count) {
        return 0;
    }
    for (u32 i = 0; i < left->count; i++) {
        if (left->sorted[i]->hash != right->sorted[i]->hash ||
            !streq(left->sorted[i]->value, right->sorted[i]->value)) {
            return 0;
        }
    }
    return 1;
}

static ServerNames *read_server_names(const char *language) {
    Locale *locale = static_cast<Locale *>(s->host.heap_alloc(sizeof(*locale)));
    if (!locale) {
        return nullptr;
    }
    zero(locale, sizeof(*locale));
    int valid = 1;
    u32 position = 0;
    while (void *pack = valid ? server_pack_resources_in_use(&position) : nullptr) {
        valid = add_file(locale, pack, language);
        if (valid && !streq(language, "en_US")) {
            valid = add_file(locale, pack, "en_US");
        }
    }
    ServerNames *names = nullptr;
    const u32 size = sizeof(*names) + locale->count * sizeof(names->sorted[0]);
    if (valid && locale->count && locale->bytes + size <= LANGUAGE_BYTES - server_bytes) {
        names = static_cast<ServerNames *>(s->host.heap_alloc(size));
    }
    if (!names) {
        release(locale);
        return nullptr;
    }
    names->next = nullptr;
    names->locale = locale;
    names->count = 0;
    for (const Translation *entry = locale->entries; entry; entry = entry->next) {
        u32 at = names->count++;
        for (; at && names->sorted[at - 1]->hash > entry->hash; at--) {
            names->sorted[at] = names->sorted[at - 1];
        }
        names->sorted[at] = entry;
    }
    return names;
}

void pack_server_language_changed(void *manager) {
    ServerNames *names = read_server_names(manager ? language_name(manager) : "en_US");
    if (names) {
        ServerNames *known = server_names;
        while (known && !same_names(known, names)) {
            known = known->next;
        }
        if (known) {
            release(names->locale);
            s->host.heap_free(names);
            names = known;
        } else {
            names->next = server_names;
            server_names = names;
            server_bytes += names->locale->bytes + sizeof(*names) + names->count * sizeof(names->sorted[0]);
        }
    }
    server_current.store(names, std::memory_order_release);
}

static const char *lookup(void *table, u32 hash) {
    if (const char *name = server_lookup(hash)) {
        return name;
    }
    const char *result = reinterpret_cast<const char *(*)(void *, u32)>(SEAM_LanguageTable_lookupHash)(table, hash);
    return result ? result : extension_lookup(hash);
}

int pack_extension_language_install() {
    int result = hook_manager_patch_call(SEAM_Language_get_lookupMain, 0xEB000CEEu, reinterpret_cast<u32>(lookup));
    return result
               ? result
               : hook_manager_patch_call(SEAM_Language_get_lookupArgument, 0xEB000CCDu, reinterpret_cast<u32>(lookup));
}
