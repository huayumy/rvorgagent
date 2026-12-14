/*
 * create.c - 数据目录、privacy.txt 的 AES-256-GCM 加解密与配置读写。
 *
 * privacy.txt 里的内容为：
 *   RVENCV1
 *   <base64(nonce || tag || ciphertext)>
 *
 * 明文是 model/base_url/api_key 三行。密钥由当前设备的 machine-id
 * （没有时用主机名）、用户名和 uid 派生，因此配置文件被复制到另一台
 * 设备上时无法直接解密。
 */
#include "rvorg.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

static void set_error(char *err, size_t err_size, const char *fmt, ...)
{
    va_list ap;

    if (!err || err_size == 0)
        return;
    va_start(ap, fmt);
    vsnprintf(err, err_size, fmt, ap);
    va_end(ap);
}

static int path_join(const char *dir, const char *name, char *out, size_t out_size)
{
    int n = snprintf(out, out_size, "%s/%s", dir, name);
    return (n < 0 || (size_t)n >= out_size) ? -1 : 0;
}

static int make_dir(const char *path, mode_t mode, char *err, size_t err_size)
{
    struct stat st;

    if (mkdir(path, mode) == 0)
        return 0;
    if (errno != EEXIST) {
        set_error(err, err_size, "无法创建目录 %s: %s", path, strerror(errno));
        return -1;
    }
    if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) {
        set_error(err, err_size, "%s 已存在但不是目录", path);
        return -1;
    }
    return 0;
}

int rv_data_dir(char *out, size_t out_size)
{
    const char *home = getenv("HOME");
    struct passwd *pw;
    struct stat st;
    int n;

    if (!home || !*home) {
        pw = getpwuid(getuid());
        if (!pw || !pw->pw_dir)
            return -1;
        home = pw->pw_dir;
    }
    n = snprintf(out, out_size, "%s/%s", home, RVORG_DATA_DIRNAME);
    if (n < 0 || (size_t)n >= out_size)
        return -1;
    if (mkdir(out, 0700) != 0) {
        if (errno != EEXIST)
            return -1;
        if (stat(out, &st) != 0 || !S_ISDIR(st.st_mode))
            return -1;
    }
    return 0;
}

int rv_config_path(char *out, size_t out_size)
{
    char dir[RVORG_PATH_MAX];

    if (rv_data_dir(dir, sizeof(dir)) != 0)
        return -1;
    return path_join(dir, RVORG_PRIVACY_FILE, out, out_size);
}

int rv_conv_dir(char *out, size_t out_size)
{
    char dir[RVORG_PATH_MAX];
    char sub[RVORG_PATH_MAX];
    char err[256];

    if (rv_data_dir(dir, sizeof(dir)) != 0)
        return -1;
    if (path_join(dir, RVORG_CONV_DIRNAME, sub, sizeof(sub)) != 0)
        return -1;
    if (make_dir(sub, 0700, err, sizeof(err)) != 0)
        return -1;
    if (strlen(sub) >= out_size)
        return -1;
    strcpy(out, sub);
    return 0;
}

int rv_config_exists(void)
{
    char path[RVORG_PATH_MAX];
    struct stat st;

    if (rv_config_path(path, sizeof(path)) != 0)
        return 0;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

void rv_trim(char *s)
{
    char *start = s;
    char *end;

    while (*start && isspace((unsigned char)*start))
        start++;
    if (start != s)
        memmove(s, start, strlen(start) + 1);
    end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1]))
        *--end = '\0';
}

static int read_file(const char *path, char **out, size_t *out_len,
                     char *err, size_t err_size)
{
    FILE *fp;
    long size;
    char *data;
    size_t got;

    *out = NULL;
    *out_len = 0;
    fp = fopen(path, "rb");
    if (!fp) {
        set_error(err, err_size, "无法打开 %s: %s", path, strerror(errno));
        return -1;
    }
    if (fseek(fp, 0, SEEK_END) != 0 || (size = ftell(fp)) < 0 ||
        fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        set_error(err, err_size, "无法读取 %s", path);
        return -1;
    }
    if (size > 8 * 1024 * 1024) {
        fclose(fp);
        set_error(err, err_size, "%s 体积异常", path);
        return -1;
    }
    data = malloc((size_t)size + 1);
    if (!data) {
        fclose(fp);
        set_error(err, err_size, "内存不足");
        return -1;
    }
    got = fread(data, 1, (size_t)size, fp);
    if (got != (size_t)size || ferror(fp)) {
        free(data);
        fclose(fp);
        set_error(err, err_size, "读取 %s 失败", path);
        return -1;
    }
    fclose(fp);
    data[got] = '\0';
    *out = data;
    *out_len = got;
    return 0;
}

static int read_machine_id(char *out, size_t out_size)
{
    static const char *const paths[] = {
        "/etc/machine-id",
        "/var/lib/dbus/machine-id"
    };
    size_t i;

    out[0] = '\0';
    for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        FILE *fp = fopen(paths[i], "r");
        if (!fp)
            continue;
        if (fgets(out, (int)out_size, fp)) {
            fclose(fp);
            rv_trim(out);
            if (out[0] != '\0')
                return 0;
        } else {
            fclose(fp);
        }
    }
    out[0] = '\0';
    return -1;
}

static void derive_key(unsigned char key[32])
{
    char machine[512];
    char host[256];
    char material[1024];
    const char *user = getenv("USER");
    struct passwd *pw;
    int n;

    if (read_machine_id(machine, sizeof(machine)) != 0) {
        if (gethostname(host, sizeof(host) - 1) == 0) {
            host[sizeof(host) - 1] = '\0';
            snprintf(machine, sizeof(machine), "host:%s", host);
        } else {
            snprintf(machine, sizeof(machine), "host:unknown");
        }
    }
    if (!user || !*user) {
        pw = getpwuid(getuid());
        user = (pw && pw->pw_name) ? pw->pw_name : "unknown";
    }
    n = snprintf(material, sizeof(material), "rvorg.privacy.v1|%s|%s|%lu",
                 machine, user, (unsigned long)getuid());
    if (n < 0)
        material[0] = '\0';
    if (EVP_Digest(material, strlen(material), key, NULL, EVP_sha256(), NULL) != 1)
        memset(key, 0, 32);
    OPENSSL_cleanse(material, sizeof(material));
}

static int gcm_encrypt(const unsigned char key[32], const char *plain,
                       size_t plain_len, unsigned char **blob,
                       size_t *blob_len, char *err, size_t err_size)
{
    static const char aad[] = "rvorg.privacy.v1";
    EVP_CIPHER_CTX *ctx = NULL;
    unsigned char *data = NULL;
    unsigned char *nonce;
    unsigned char *tag;
    unsigned char *cipher;
    int out_len = 0;
    int final_len = 0;
    int total;
    int ok = 0;

    *blob = NULL;
    *blob_len = 0;
    if (plain_len > (size_t)0x7FFFFFFF) {
        set_error(err, err_size, "配置内容过大");
        return -1;
    }
    data = malloc(12 + 16 + plain_len);
    if (!data) {
        set_error(err, err_size, "内存不足");
        return -1;
    }
    nonce = data;
    tag = data + 12;
    cipher = data + 28;

    if (RAND_bytes(nonce, 12) != 1) {
        set_error(err, err_size, "无法生成随机数");
        goto done;
    }
    ctx = EVP_CIPHER_CTX_new();
    if (!ctx) {
        set_error(err, err_size, "无法创建加密上下文");
        goto done;
    }
    if (EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), NULL, NULL, NULL) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, 12, NULL) != 1 ||
        EVP_EncryptInit_ex(ctx, NULL, NULL, key, nonce) != 1 ||
        EVP_EncryptUpdate(ctx, NULL, &out_len, (const unsigned char *)aad,
                          (int)(sizeof(aad) - 1)) != 1) {
        set_error(err, err_size, "加密初始化失败");
        goto done;
    }
    if (EVP_EncryptUpdate(ctx, cipher, &out_len, (const unsigned char *)plain,
                          (int)plain_len) != 1) {
        set_error(err, err_size, "加密失败");
        goto done;
    }
    if (EVP_EncryptFinal_ex(ctx, cipher + out_len, &final_len) != 1) {
        set_error(err, err_size, "加密结束失败");
        goto done;
    }
    if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, 16, tag) != 1) {
        set_error(err, err_size, "无法取得校验标签");
        goto done;
    }
    total = out_len + final_len;
    *blob = data;
    *blob_len = (size_t)total + 28;
    data = NULL;
    ok = 1;

done:
    EVP_CIPHER_CTX_free(ctx);
    if (data)
        OPENSSL_cleanse(data, 12 + 16 + plain_len);
    free(data);
    return ok ? 0 : -1;
}

static int gcm_decrypt(const unsigned char key[32], const unsigned char *blob,
                       size_t blob_len, char **plain, size_t *plain_len,
                       char *err, size_t err_size)
{
    static const char aad[] = "rvorg.privacy.v1";
    EVP_CIPHER_CTX *ctx = NULL;
    const unsigned char *nonce;
    const unsigned char *tag;
    const unsigned char *cipher;
    size_t cipher_len;
    char *out = NULL;
    int out_len = 0;
    int final_len = 0;
    int ok = 0;

    *plain = NULL;
    *plain_len = 0;
    if (blob_len < 28) {
        set_error(err, err_size, "隐私文件格式损坏");
        return -1;
    }
    nonce = blob;
    tag = blob + 12;
    cipher = blob + 28;
    cipher_len = blob_len - 28;
    if (cipher_len > (size_t)0x7FFFFFFF) {
        set_error(err, err_size, "隐私文件过大");
        return -1;
    }

    out = malloc(cipher_len + 1);
    if (!out) {
        set_error(err, err_size, "内存不足");
        return -1;
    }
    ctx = EVP_CIPHER_CTX_new();
    if (!ctx) {
        set_error(err, err_size, "无法创建解密上下文");
        goto done;
    }
    if (EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), NULL, NULL, NULL) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, 12, NULL) != 1 ||
        EVP_DecryptInit_ex(ctx, NULL, NULL, key, nonce) != 1 ||
        EVP_DecryptUpdate(ctx, NULL, &out_len, (const unsigned char *)aad,
                          (int)(sizeof(aad) - 1)) != 1) {
        set_error(err, err_size, "解密初始化失败");
        goto done;
    }
    if (EVP_DecryptUpdate(ctx, (unsigned char *)out, &out_len, cipher,
                          (int)cipher_len) != 1) {
        set_error(err, err_size, "解密失败");
        goto done;
    }
    if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, 16,
                            (void *)(uintptr_t)tag) != 1 ||
        EVP_DecryptFinal_ex(ctx, (unsigned char *)out + out_len,
                            &final_len) != 1) {
        set_error(err, err_size, "无法解密 privacy.txt（配置可能来自其他设备）");
        goto done;
    }
    out[out_len + final_len] = '\0';
    *plain = out;
    *plain_len = (size_t)(out_len + final_len);
    out = NULL;
    ok = 1;

done:
    EVP_CIPHER_CTX_free(ctx);
    if (out)
        OPENSSL_cleanse(out, cipher_len + 1);
    free(out);
    return ok ? 0 : -1;
}

static char *base64_encode(const unsigned char *data, size_t len)
{
    size_t out_size = 4 * ((len + 2) / 3) + 1;
    char *out;

    if (len > (size_t)0x7FFFFFFF)
        return NULL;
    out = malloc(out_size);
    if (!out)
        return NULL;
    EVP_EncodeBlock((unsigned char *)out, data, (int)len);
    out[out_size - 1] = '\0';
    return out;
}

static int base64_decode(const char *encoded, unsigned char **out,
                         size_t *out_len)
{
    char *clean;
    size_t n = strlen(encoded);
    size_t i;
    size_t j = 0;
    int decoded;
    int padding = 0;

    clean = malloc(n + 1);
    if (!clean)
        return -1;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)encoded[i];
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t')
            continue;
        clean[j++] = (char)c;
    }
    clean[j] = '\0';
    if (j == 0 || (j % 4) != 0) {
        free(clean);
        return -1;
    }
    if (j > (size_t)0x7FFFFFFF / 3) {
        free(clean);
        return -1;
    }
    *out = malloc((j / 4) * 3 + 1);
    if (!*out) {
        free(clean);
        return -1;
    }
    if (j >= 1 && clean[j - 1] == '=')
        padding++;
    if (j >= 2 && clean[j - 2] == '=')
        padding++;
    decoded = EVP_DecodeBlock(*out, (const unsigned char *)clean, (int)j);
    free(clean);
    if (decoded < 0)
        goto fail;
    decoded -= padding;
    *out_len = (size_t)decoded;
    return 0;

fail:
    free(*out);
    *out = NULL;
    *out_len = 0;
    return -1;
}

static int check_field(const char *name, const char *value, size_t limit,
                       char *err, size_t err_size)
{
    if (strchr(value, '\n') || strchr(value, '\r')) {
        set_error(err, err_size, "%s 不能包含换行符", name);
        return -1;
    }
    if (strlen(value) >= limit) {
        set_error(err, err_size, "%s 太长", name);
        return -1;
    }
    return 0;
}

int rv_config_save(const RvConfig *cfg, char *err, size_t err_size)
{
    char path[RVORG_PATH_MAX];
    char tmp[RVORG_PATH_MAX + 48];
    char plain[RVORG_MODEL_MAX + RVORG_URL_MAX + RVORG_KEY_MAX + 64];
    unsigned char key[32];
    unsigned char *blob = NULL;
    size_t blob_len = 0;
    char *b64 = NULL;
    FILE *fp = NULL;
    int fd = -1;
    int n;
    int rc = -1;

    path[0] = '\0';
    tmp[0] = '\0';
    if (check_field("模型", cfg->model, sizeof(cfg->model), err, err_size) != 0 ||
        check_field("API 地址", cfg->base_url, sizeof(cfg->base_url), err, err_size) != 0 ||
        check_field("API Key", cfg->api_key, sizeof(cfg->api_key), err, err_size) != 0)
        return -1;
    if (!cfg->model[0] || !cfg->api_key[0]) {
        set_error(err, err_size, "模型和 API Key 不能为空");
        return -1;
    }
    if (rv_config_path(path, sizeof(path)) != 0) {
        set_error(err, err_size, "无法确定配置目录");
        return -1;
    }

    n = snprintf(plain, sizeof(plain), "model=%s\nbase_url=%s\napi_key=%s\n",
                 cfg->model, cfg->base_url, cfg->api_key);
    if (n < 0 || (size_t)n >= sizeof(plain)) {
        set_error(err, err_size, "配置内容过长");
        return -1;
    }

    derive_key(key);
    if (gcm_encrypt(key, plain, (size_t)n, &blob, &blob_len,
                    err, err_size) != 0)
        goto done;
    b64 = base64_encode(blob, blob_len);
    if (!b64) {
        set_error(err, err_size, "内存不足");
        goto done;
    }

    n = snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
    if (n < 0 || (size_t)n >= sizeof(tmp)) {
        set_error(err, err_size, "配置路径过长");
        goto done;
    }
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, S_IRUSR | S_IWUSR);
    if (fd < 0) {
        set_error(err, err_size, "无法写入 %s: %s", tmp, strerror(errno));
        goto done;
    }
    (void)fchmod(fd, S_IRUSR | S_IWUSR);
    fp = fdopen(fd, "w");
    if (!fp) {
        set_error(err, err_size, "无法写入 %s: %s", tmp, strerror(errno));
        goto done;
    }
    fd = -1;
    if (fprintf(fp, "RVENCV1\n%s\n", b64) < 0 || ferror(fp)) {
        set_error(err, err_size, "写入配置失败");
        goto done;
    }
    if (fclose(fp) != 0) {
        fp = NULL;
        set_error(err, err_size, "写入配置失败: %s", strerror(errno));
        goto done;
    }
    fp = NULL;
    if (rename(tmp, path) != 0) {
        set_error(err, err_size, "保存配置失败: %s", strerror(errno));
        goto done;
    }
    rc = 0;

done:
    if (fp)
        fclose(fp);
    if (fd >= 0)
        close(fd);
    if (rc != 0 && tmp[0])
        unlink(tmp);
    if (b64)
        OPENSSL_cleanse(b64, strlen(b64));
    free(b64);
    if (blob)
        OPENSSL_cleanse(blob, blob_len);
    free(blob);
    OPENSSL_cleanse(key, sizeof(key));
    OPENSSL_cleanse(plain, sizeof(plain));
    return rc;
}

static int copy_field(char *dst, size_t dst_size, const char *value)
{
    size_t len = strlen(value);

    if (len >= dst_size)
        return -1;
    memcpy(dst, value, len + 1);
    return 0;
}

int rv_config_load(RvConfig *cfg, char *err, size_t err_size)
{
    char path[RVORG_PATH_MAX];
    char *file = NULL;
    size_t file_len = 0;
    char *encoded;
    unsigned char *blob = NULL;
    size_t blob_len = 0;
    char *plain = NULL;
    size_t plain_len = 0;
    unsigned char key[32];
    char *save = NULL;
    char *line;
    int have_model = 0;
    int have_key = 0;
    int rc = -1;

    memset(cfg, 0, sizeof(*cfg));
    snprintf(cfg->base_url, sizeof(cfg->base_url), "%s", RVORG_DEFAULT_BASE);

    if (rv_config_path(path, sizeof(path)) != 0) {
        set_error(err, err_size, "无法确定配置目录");
        return -1;
    }
    if (read_file(path, &file, &file_len, err, err_size) != 0)
        return -1;
    if (file_len < 8 || strncmp(file, "RVENCV1", 7) != 0 ||
        file[7] != '\n') {
        set_error(err, err_size, "privacy.txt 不是 RVORG 加密配置");
        goto done;
    }
    encoded = file + 8;
    if (base64_decode(encoded, &blob, &blob_len) != 0) {
        set_error(err, err_size, "privacy.txt 内容损坏");
        goto done;
    }

    derive_key(key);
    if (gcm_decrypt(key, blob, blob_len, &plain, &plain_len,
                    err, err_size) != 0)
        goto done;

    line = strtok_r(plain, "\n", &save);
    while (line) {
        char *eq;

        rv_trim(line);
        eq = strchr(line, '=');
        if (eq) {
            *eq = '\0';
            rv_trim(line);
            rv_trim(eq + 1);
            if (strcmp(line, "model") == 0) {
                if (copy_field(cfg->model, sizeof(cfg->model), eq + 1) != 0) {
                    set_error(err, err_size, "模型名过长");
                    goto done;
                }
                have_model = 1;
            } else if (strcmp(line, "base_url") == 0) {
                if (eq[1] != '\0' &&
                    copy_field(cfg->base_url, sizeof(cfg->base_url), eq + 1) != 0) {
                    set_error(err, err_size, "API 地址过长");
                    goto done;
                }
            } else if (strcmp(line, "api_key") == 0) {
                if (copy_field(cfg->api_key, sizeof(cfg->api_key), eq + 1) != 0) {
                    set_error(err, err_size, "API Key 过长");
                    goto done;
                }
                have_key = 1;
            }
        }
        line = strtok_r(NULL, "\n", &save);
    }
    if (!have_model || !have_key || !cfg->model[0] || !cfg->api_key[0]) {
        set_error(err, err_size, "privacy.txt 缺少模型或 API Key");
        goto done;
    }
    if (!cfg->base_url[0])
        snprintf(cfg->base_url, sizeof(cfg->base_url), "%s", RVORG_DEFAULT_BASE);
    rc = 0;

done:
    OPENSSL_cleanse(key, sizeof(key));
    if (plain)
        OPENSSL_cleanse(plain, plain_len + 1);
    free(plain);
    if (blob)
        OPENSSL_cleanse(blob, blob_len);
    free(blob);
    if (file)
        OPENSSL_cleanse(file, file_len + 1);
    free(file);
    if (rc != 0)
        memset(cfg, 0, sizeof(*cfg));
    return rc;
}
