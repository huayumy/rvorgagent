/*
 * jsonlite.c - 极小的 JSON 解析器。
 *
 * 只用于解析 OpenAI 兼容接口的返回内容，支持完整的字符串转义、
 * \uXXXX 代理对、数组和对象。没有第三方依赖。
 */
#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jsonlite.h"

struct Jv {
    JvType type;
    int boolean;
    double number;
    char *string;
    Jv **items;  /* 数组元素 */
    char **keys; /* 对象键 */
    Jv **values; /* 对象值 */
    size_t count;
};

typedef struct {
    const char *s;
    int depth;
} Parser;

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} Buf;

static void buf_init(Buf *b)
{
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static void buf_free(Buf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static int buf_reserve(Buf *b, size_t extra)
{
    size_t need;
    size_t cap;
    char *p;

    if (b->len > (size_t)-1 - extra)
        return -1;
    need = b->len + extra;
    if (need + 1 <= b->cap)
        return 0;
    cap = b->cap ? b->cap : 64;
    while (cap < need + 1) {
        if (cap > ((size_t)-1) / 2)
            return -1;
        cap *= 2;
    }
    p = realloc(b->data, cap);
    if (!p)
        return -1;
    b->data = p;
    b->cap = cap;
    return 0;
}

static int buf_append(Buf *b, const char *s, size_t n)
{
    if (buf_reserve(b, n) != 0)
        return -1;
    memcpy(b->data + b->len, s, n);
    b->len += n;
    return 0;
}

static void skip_ws(Parser *p)
{
    while (*p->s == ' ' || *p->s == '\t' || *p->s == '\n' || *p->s == '\r')
        p->s++;
}

static Jv *jv_new(JvType type)
{
    Jv *v = calloc(1, sizeof(*v));
    if (v)
        v->type = type;
    return v;
}

static int hex_value(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

/* 把一个码点编码为 UTF-8，返回写入的字节数。 */
static size_t utf8_encode(uint32_t cp, char out[4])
{
    if (cp <= 0x7F) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp <= 0x7FF) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp <= 0xFFFF) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

static int parse_hex4(Parser *p, uint32_t *out)
{
    uint32_t value = 0;
    int i;

    for (i = 0; i < 4; i++) {
        unsigned char c = (unsigned char)p->s[i];
        int h;

        if (c == '\0')
            return -1;
        h = hex_value(c);
        if (h < 0)
            return -1;
        value = (value << 4) | (uint32_t)h;
    }
    p->s += 4;
    *out = value;
    return 0;
}

static char *parse_string(Parser *p)
{
    Buf b;
    char encoded[4];

    if (*p->s != '"')
        return NULL;
    p->s++;
    buf_init(&b);

    while (*p->s) {
        unsigned char c = (unsigned char)*p->s;

        if (c == '"') {
            p->s++;
            if (buf_append(&b, "", 1) != 0)
                goto fail;
            return b.data;
        }
        if (c < 0x20)
            goto fail;
        if (c != '\\') {
            if (buf_append(&b, p->s, 1) != 0)
                goto fail;
            p->s++;
            continue;
        }

        p->s++;
        if (*p->s == '\0')
            goto fail;
        switch (*p->s) {
        case '"':
        case '\\':
        case '/':
            if (buf_append(&b, p->s, 1) != 0)
                goto fail;
            p->s++;
            break;
        case 'b':
            if (buf_append(&b, "\b", 1) != 0)
                goto fail;
            p->s++;
            break;
        case 'f':
            if (buf_append(&b, "\f", 1) != 0)
                goto fail;
            p->s++;
            break;
        case 'n':
            if (buf_append(&b, "\n", 1) != 0)
                goto fail;
            p->s++;
            break;
        case 'r':
            if (buf_append(&b, "\r", 1) != 0)
                goto fail;
            p->s++;
            break;
        case 't':
            if (buf_append(&b, "\t", 1) != 0)
                goto fail;
            p->s++;
            break;
        case 'u': {
            uint32_t cp;
            size_t n;

            p->s++;
            if (parse_hex4(p, &cp) != 0)
                goto fail;
            if (cp >= 0xD800 && cp <= 0xDBFF) {
                uint32_t low;
                if (p->s[0] != '\\' || p->s[1] != 'u')
                    goto fail;
                p->s += 2;
                if (parse_hex4(p, &low) != 0 || low < 0xDC00 || low > 0xDFFF)
                    goto fail;
                cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                goto fail;
            }
            n = utf8_encode(cp, encoded);
            if (buf_append(&b, encoded, n) != 0)
                goto fail;
            break;
        }
        default:
            goto fail;
        }
    }

fail:
    buf_free(&b);
    return NULL;
}

static Jv *parse_value(Parser *p);

static Jv *parse_array(Parser *p)
{
    Jv *arr;

    if (*p->s != '[')
        return NULL;
    p->s++;
    p->depth++;
    if (p->depth > 200)
        goto fail_depth;
    arr = jv_new(JV_ARRAY);
    if (!arr)
        goto fail_depth;

    skip_ws(p);
    if (*p->s == ']') {
        p->s++;
        p->depth--;
        return arr;
    }

    for (;;) {
        Jv *item;
        Jv **grown;

        skip_ws(p);
        item = parse_value(p);
        if (!item)
            goto fail;
        grown = realloc(arr->items, (arr->count + 1) * sizeof(*grown));
        if (!grown) {
            jv_free(item);
            goto fail;
        }
        arr->items = grown;
        arr->items[arr->count++] = item;

        skip_ws(p);
        if (*p->s == ',') {
            p->s++;
            continue;
        }
        if (*p->s == ']') {
            p->s++;
            p->depth--;
            return arr;
        }
        goto fail;
    }

fail:
    jv_free(arr);
fail_depth:
    p->depth--;
    return NULL;
}

static Jv *parse_object(Parser *p)
{
    Jv *obj;

    if (*p->s != '{')
        return NULL;
    p->s++;
    p->depth++;
    if (p->depth > 200)
        goto fail_depth;
    obj = jv_new(JV_OBJECT);
    if (!obj)
        goto fail_depth;

    skip_ws(p);
    if (*p->s == '}') {
        p->s++;
        p->depth--;
        return obj;
    }

    for (;;) {
        char *key;
        Jv *value;
        Jv **grown;
        char **kgrown;

        skip_ws(p);
        key = parse_string(p);
        if (!key)
            goto fail;
        skip_ws(p);
        if (*p->s != ':') {
            free(key);
            goto fail;
        }
        p->s++;
        skip_ws(p);
        value = parse_value(p);
        if (!value) {
            free(key);
            goto fail;
        }

        kgrown = realloc(obj->keys, (obj->count + 1) * sizeof(*kgrown));
        if (!kgrown) {
            free(key);
            jv_free(value);
            goto fail;
        }
        obj->keys = kgrown;
        grown = realloc(obj->values, (obj->count + 1) * sizeof(*grown));
        if (!grown) {
            free(key);
            jv_free(value);
            goto fail;
        }
        obj->values = grown;
        obj->keys[obj->count] = key;
        obj->values[obj->count] = value;
        obj->count++;

        skip_ws(p);
        if (*p->s == ',') {
            p->s++;
            continue;
        }
        if (*p->s == '}') {
            p->s++;
            p->depth--;
            return obj;
        }
        goto fail;
    }

fail:
    jv_free(obj);
fail_depth:
    p->depth--;
    return NULL;
}

static Jv *parse_number(Parser *p)
{
    Jv *v;
    char *end = NULL;
    double number;

    errno = 0;
    number = strtod(p->s, &end);
    if (end == p->s || errno == ERANGE)
        return NULL;
    v = jv_new(JV_NUMBER);
    if (!v)
        return NULL;
    v->number = number;
    p->s = end;
    return v;
}

static Jv *parse_value(Parser *p)
{
    skip_ws(p);
    switch (*p->s) {
    case '{':
        return parse_object(p);
    case '[':
        return parse_array(p);
    case '"': {
        char *s = parse_string(p);
        Jv *v;
        if (!s)
            return NULL;
        v = jv_new(JV_STRING);
        if (!v) {
            free(s);
            return NULL;
        }
        v->string = s;
        return v;
    }
    case 't':
        if (strncmp(p->s, "true", 4) == 0) {
            Jv *v = jv_new(JV_BOOL);
            if (!v)
                return NULL;
            v->boolean = 1;
            p->s += 4;
            return v;
        }
        return NULL;
    case 'f':
        if (strncmp(p->s, "false", 5) == 0) {
            Jv *v = jv_new(JV_BOOL);
            if (!v)
                return NULL;
            v->boolean = 0;
            p->s += 5;
            return v;
        }
        return NULL;
    case 'n':
        if (strncmp(p->s, "null", 4) == 0) {
            Jv *v = jv_new(JV_NULL);
            if (!v)
                return NULL;
            p->s += 4;
            return v;
        }
        return NULL;
    default:
        if (*p->s == '-' || isdigit((unsigned char)*p->s))
            return parse_number(p);
        return NULL;
    }
}

Jv *jv_parse(const char *text)
{
    Parser p;
    Jv *value;

    if (!text)
        return NULL;
    p.s = text;
    p.depth = 0;
    value = parse_value(&p);
    if (!value)
        return NULL;
    skip_ws(&p);
    if (*p.s != '\0') {
        jv_free(value);
        return NULL;
    }
    return value;
}

void jv_free(Jv *value)
{
    size_t i;

    if (!value)
        return;
    if (value->type == JV_STRING) {
        free(value->string);
    } else if (value->type == JV_ARRAY) {
        for (i = 0; i < value->count; i++)
            jv_free(value->items[i]);
        free(value->items);
    } else if (value->type == JV_OBJECT) {
        for (i = 0; i < value->count; i++) {
            free(value->keys[i]);
            jv_free(value->values[i]);
        }
        free(value->keys);
        free(value->values);
    }
    free(value);
}

Jv *jv_get(const Jv *object, const char *key)
{
    size_t i;
    Jv *found = NULL;

    if (!object || object->type != JV_OBJECT || !key)
        return NULL;
    for (i = 0; i < object->count; i++) {
        if (strcmp(object->keys[i], key) == 0)
            found = object->values[i];
    }
    return found;
}

Jv *jv_at(const Jv *array, size_t index)
{
    if (!array || array->type != JV_ARRAY || index >= array->count)
        return NULL;
    return array->items[index];
}

size_t jv_length(const Jv *value)
{
    if (!value)
        return 0;
    if (value->type == JV_ARRAY || value->type == JV_OBJECT)
        return value->count;
    return 0;
}

const char *jv_string(const Jv *value)
{
    if (!value || value->type != JV_STRING)
        return NULL;
    return value->string;
}

int jv_number(const Jv *value, double *out)
{
    if (!value || value->type != JV_NUMBER)
        return 0;
    if (out)
        *out = value->number;
    return 1;
}
