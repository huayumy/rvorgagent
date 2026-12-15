#ifndef JSONLITE_H
#define JSONLITE_H

#include <stddef.h>

typedef enum {
    JV_NULL,
    JV_BOOL,
    JV_NUMBER,
    JV_STRING,
    JV_ARRAY,
    JV_OBJECT
} JvType;

typedef struct Jv Jv;

Jv *jv_parse(const char *text);
void jv_free(Jv *value);

Jv *jv_get(const Jv *object, const char *key);
Jv *jv_at(const Jv *array, size_t index);
size_t jv_length(const Jv *value);
const char *jv_string(const Jv *value);
int jv_number(const Jv *value, double *out);

#endif /* JSONLITE_H */
