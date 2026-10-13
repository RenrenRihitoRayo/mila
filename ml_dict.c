// This project is licensed under the GNU Affero General Public License
#pragma once

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mila.h"
#include "ml_dict.h"
#include "ml_primitives.h"
#include "ml_string.h"

unsigned long HASH_SEED = 5381;

void hash_set_seed(unsigned long seed) { HASH_SEED = seed; }

static unsigned long hash_string(const char *str) {
    unsigned long hash = HASH_SEED;
    int c;
    while ((c = *str++))
        hash = ((hash << 5) + hash) + c;
    return hash;
}

FN_UNUSED static unsigned long hash_value(Value *val) {
    char *og = as_c_string_repr(val);
    char *str = og;
    unsigned long hash = HASH_SEED;
    int c;
    while ((c = *str++))
        hash = ((hash << 5) + hash) + c;
    mila_free(og);
    return hash;
}

static DictEntry *dict_entry_create(const char *key, Value *value,
                                    unsigned long hash) {
    DictEntry *entry = (DictEntry *)mila_malloc(sizeof(DictEntry));
    if (!entry)
        return NULL;
    entry->key = mila_strdup(key);
    entry->value = val_retain(value);
    entry->hash = hash;
    entry->next = NULL;
    return entry;
}

static void dict_entry_free(DictEntry *entry) {
    if (!entry)
        return;
    mila_free(entry->key);
    val_release(entry->value);
    mila_free(entry);
}

Dict *dict_create() {
    Dict *dict = (Dict *)mila_malloc(sizeof(Dict));
    if (!dict)
        return NULL;
    dict->capacity = INITIAL_CAPACITY;
    dict->size = 0;
    dict->buckets =
        (DictEntry **)mila_malloc(dict->capacity * sizeof(DictEntry *));
    if (!dict->buckets) {
        mila_free(dict);
        return NULL;
    }
    dict->cache_key = NULL;
    dict->cache_entry = NULL;
    return dict;
}

static void dict_resize(Dict *dict) {
    size_t new_capacity = dict->capacity * 2;
    DictEntry **new_buckets =
        (DictEntry **)mila_malloc(new_capacity * sizeof(DictEntry *));
    if (!new_buckets)
        return;

    for (size_t i = 0; i < dict->capacity; i++) {
        DictEntry *entry = dict->buckets[i];
        while (entry) {
            DictEntry *next = entry->next;
            unsigned long index = entry->hash % new_capacity;
            entry->next = new_buckets[index];
            new_buckets[index] = entry;
            entry = next;
        }
    }

    mila_free(dict->buckets);
    dict->buckets = new_buckets;
    dict->capacity = new_capacity;
    dict->cache_key = NULL;
    dict->cache_entry = NULL;
}

static DictEntry *dict_find_entry(Dict *dict, const char *key_str,
                                  unsigned long hash) {
    if (dict->cache_key && strcmp(dict->cache_key, key_str) == 0)
        return dict->cache_entry;

    unsigned long index = hash % dict->capacity;
    DictEntry *entry = dict->buckets[index];

    while (entry) {
        if (entry->hash == hash && strcmp(entry->key, key_str) == 0) {
            dict->cache_key = entry->key;
            dict->cache_entry = entry;
            return entry;
        }
        entry = entry->next;
    }
    return NULL;
}

int dict_set(Dict *dict, Value *key, Value *value) {
    if (!dict || !key)
        return 0;

    if ((double)dict->size / dict->capacity > LOAD_FACTOR) {
        dict_resize(dict);
    }

    char *key_str = as_c_string_repr(key);
    unsigned long hash = hash_string(key_str);
    DictEntry *entry = dict_find_entry(dict, key_str, hash);

    if (entry) {
        val_release(entry->value);
        entry->value = val_retain(value);
        mila_free(key_str);
        return 1;
    }

    unsigned long index = hash % dict->capacity;
    DictEntry *new_entry = dict_entry_create(key_str, value, hash);
    new_entry->key_type = key->type;
    if (!new_entry) {
        mila_free(key_str);
        return 0;
    }
    new_entry->next = dict->buckets[index];
    dict->buckets[index] = new_entry;
    dict->size++;
    dict->cache_key = new_entry->key;
    dict->cache_entry = new_entry;
    mila_free(key_str);
    return 1;
}

int dict_set_raw(Dict *dict, char *key, Value *value) {
    if (!dict || !key)
        return 0;

    if ((double)dict->size / dict->capacity > LOAD_FACTOR) {
        dict_resize(dict);
    }

    unsigned long hash = hash_string(key);
    DictEntry *entry = dict_find_entry(dict, key, hash);

    if (entry) {
        val_release(entry->value);
        entry->value = val_retain(value);
        return 1;
    }

    unsigned long index = hash % dict->capacity;
    DictEntry *new_entry = dict_entry_create(key, value, hash);
    if (!new_entry) {
        mila_free(key);
        return 0;
    }
    new_entry->key_type = T_INT;
    new_entry->next = dict->buckets[index];
    dict->buckets[index] = new_entry;
    dict->size++;
    dict->cache_key = new_entry->key;
    dict->cache_entry = new_entry;
    return 1;
}

Value *dict_get_str(Dict *dict, const char *key) {
    if (!dict || !key)
        return NULL;
    char *key_str = NULL;
    malloc_sprintf(&key_str, "\"%s\"", key);
    unsigned long hash = hash_string(key_str);
    DictEntry *entry = dict_find_entry(dict, key_str, hash);
    free(key_str);
    return entry ? entry->value : NULL;
}

int dict_set_str(Dict *dict, char *str_key, Value *value) {
    if (!dict || !str_key)
        return 0;

    if ((double)dict->size / dict->capacity > LOAD_FACTOR) {
        dict_resize(dict);
    }

    char *key = NULL;
    malloc_sprintf(&key, "\"%s\"", str_key);
    unsigned long hash = hash_string(key);
    DictEntry *entry = dict_find_entry(dict, key, hash);

    if (entry) {
        val_release(entry->value);
        entry->value = val_retain(value);
        mila_free(key);
        return 1;
    }

    unsigned long index = hash % dict->capacity;
    DictEntry *new_entry = dict_entry_create(key, value, hash);
    if (!new_entry) {
        mila_free(key);
        return 0;
    }
    new_entry->key_type = T_INT;
    new_entry->next = dict->buckets[index];
    dict->buckets[index] = new_entry;
    dict->size++;
    dict->cache_key = new_entry->key;
    dict->cache_entry = new_entry;
    mila_free(key);
    return 1;
}

Value *dict_get(Dict *dict, Value *key) {
    if (!dict || !key)
        return NULL;
    char *key_str = as_c_string_repr(key);
    unsigned long hash = hash_string(key_str);
    DictEntry *entry = dict_find_entry(dict, key_str, hash);
    mila_free(key_str);
    return entry ? entry->value : NULL;
}

int dict_remove(Dict *dict, Value *key) {
    if (!dict || !key)
        return 0;

    char *key_str = as_c_string_repr(key);
    unsigned long hash = hash_string(key_str);
    unsigned long index = hash % dict->capacity;
    DictEntry *entry = dict->buckets[index];
    DictEntry *prev = NULL;

    while (entry) {
        if (entry->hash == hash && strcmp(entry->key, key_str) == 0) {
            if (prev)
                prev->next = entry->next;
            else
                dict->buckets[index] = entry->next;

            if (dict->cache_entry == entry) {
                dict->cache_key = NULL;
                dict->cache_entry = NULL;
            }

            dict_entry_free(entry);
            dict->size--;
            mila_free(key_str);
            return 1;
        }
        prev = entry;
        entry = entry->next;
    }
    mila_free(key_str);
    return 0;
}

void dict_free(Dict *dict) {
    if (!dict)
        return;
    for (size_t i = 0; i < dict->capacity; i++) {
        DictEntry *entry = dict->buckets[i];
        while (entry) {
            DictEntry *next = entry->next;
            dict_entry_free(entry);
            entry = next;
        }
    }
    mila_free(dict->buckets);
    mila_free(dict);
}

Value *dict_str(Value *self) {
    Dict *dict = (Dict *)self->v;

    if (!dict || !dict->buckets)
        return vstring_dup("[@]");

    char *buffer = NULL;
    malloc_sprintf(&buffer, "[@ ");

    KVPair *entries = NULL;
    size_t count = 0, capacity = 16;
    entries = (KVPair *)mila_malloc(capacity * sizeof(KVPair));
    if (!entries)
        return NULL;

    for (size_t i = 0; i < dict->capacity; i++) {
        DictEntry *entry = dict->buckets[i];
        while (entry) {
            if (count >= capacity) {
                capacity *= 2;
                KVPair *tmp =
                    (KVPair *)realloc(entries, capacity * sizeof(KVPair));
                if (!tmp) {
                    mila_free(entries);
                    return NULL;
                }
                entries = tmp;
            }
            entries[count].key = entry->key;
            entries[count].value = entry->value;
            count++;
            entry = entry->next;
        }
    }

    for (size_t i = count; i > 0; i--) {
        char *val_str = as_c_string_repr(entries[i - 1].value);
        if (i > 1)
            malloc_sprintf(&buffer, "%s = %s, ", entries[i - 1].key, val_str);
        else
            malloc_sprintf(&buffer, "%s = %s", entries[i - 1].key, val_str);
        mila_free(val_str);
    }

    malloc_sprintf(&buffer, "]");
    mila_free(entries);
    return vstring_take(buffer);
}

Value *dict_repr(Value *self) {
    Dict *dict = (Dict *)self->v;
    if (dict->size > MAX_ITEMS_DISPLAYED)
        return vstring_fmt("[@ %zu pairs]", dict->size);
    return dict_str(self);
}

Value *dict_copy(Value *self) {
    if (!self || !self->v)
        return NULL;

    Dict *original = (Dict *)self->v;
    Dict *copy = dict_create();
    if (!copy)
        return NULL;

    for (size_t i = 0; i < original->capacity; i++) {
        DictEntry *entry = original->buckets[i];
        while (entry) {
            Value *copied_value = val_copy(entry->value);
            if (!copied_value) {
                dict_free(copy);
                return NULL;
            }
            dict_set_raw(copy, entry->key, copied_value);
            val_release(copied_value);
            entry = entry->next;
        }
    }

    Value *result = val_new(T_OPAQUE);
    result->type_name = mila_strdup("dict");
    result->v = (void *)copy;
    val_set_table(result, dict_meta);
    return result;
}

Value **dict_keys(Dict *dict) {
    if (!dict || !dict->buckets)
        return NULL;

    Value **entries = NULL;
    size_t count = 0, capacity = 16;
    entries = (Value **)mila_malloc(capacity * sizeof(char *));
    if (!entries)
        return NULL;

    for (size_t i = 0; i < dict->capacity; i++) {
        DictEntry *entry = dict->buckets[i];
        while (entry) {
            if (count >= capacity) {
                capacity *= 2;
                Value **tmp =
                    (Value **)realloc(entries, capacity * sizeof(Value *));
                if (!tmp) {
                    mila_free(entries);
                    return NULL;
                }
                entries = tmp;
            }
            entries[count++] = eval_str(entry->key, NULL);
            entry = entry->next;
        }
    }

    if (count >= capacity) {
        capacity *= 2;
        Value **tmp = (Value **)realloc(entries, capacity * sizeof(Value *));
        if (!tmp) {
            mila_free(entries);
            return NULL;
        }
        entries = tmp;
    }
    entries[count] = NULL;
    return entries;
}

void dict_free_keys(char **entries) {
    for (size_t i = 0; entries[i]; ++i) {
        mila_free(entries[i]);
    }
}