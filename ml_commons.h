// This project is licensed under the GNU Affero General Public License
#pragma once
#include "./mila.h"
#include <stdio.h>
#include <stdlib.h>

char *read_file(const char *name) {
    FILE *fhandle = fopen(name, "r");
    if (!fhandle)
        return NULL;
    fseek(fhandle, 0, SEEK_END);
    size_t size = ftell(fhandle);
    char *file = (char *)mila_malloc(sizeof(char) * size + 1);
    if (!file) {
        fclose(fhandle);
        return NULL;
    }
    fseek(fhandle, 0, SEEK_SET);
    size_t got = fread(file, sizeof(char), size, fhandle);
    file[got] = '\0'; // text mode may shrink the data (CRLF)
    fclose(fhandle);
    return file;
}

typedef struct {
    void **items;
    size_t size, count;
} __dynamic_array_mask;

void da_append(void *arr, void *item) {
    if (!arr) {
        fprintf(stderr, "Given dynamic array was NULL! <%p>\n", arr);
        abort();
    }

    __dynamic_array_mask *array = (__dynamic_array_mask *)arr;

    if (array->count >= array->size) {
        size_t new_size = array->size
            ? array->size + array->size / 2 + 1
            : 1;

        if (new_size <= array->count ||
            new_size > SIZE_MAX / sizeof(*array->items))
            abort();

        void **new_items = array->items
            ? (void **)mila_realloc(
                  array->items, new_size * sizeof(*array->items))
            : (void **)mila_malloc(new_size * sizeof(*array->items));

        if (!new_items)
            abort();

        array->items = new_items;
        array->size = new_size;
    }

    array->items[array->count] = item;
    array->count++;
}

