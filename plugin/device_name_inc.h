/**
 * @file device_name_inc.h
 * @brief Device name lines of audio8dj.conf, included by the plug-in
 *        (plugin/Audio8DJ.c), a8dj-ctl and the unit test
 *        (tests/device_name_test.c).
 *
 *   name=hn Audio 8 DJ          default for every device
 *   name.SN-KT9FS65MTQ=A8 Live  one device by USB serial number; wins over name=
 *
 * Keys and values are trimmed, the value is split off at the first '=', the
 * last line of a key wins, and lines starting with '#' are comments. An empty
 * value counts as absent. Names are cut to A8DJ_NAME_MAX - 1 bytes without
 * splitting a UTF-8 character. Both functions only work on text: reading and
 * writing the file is the caller's job.
 */

#ifndef A8DJ_DEVICE_NAME_INC_H
#define A8DJ_DEVICE_NAME_INC_H

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#define A8DJ_DEFAULT_NAME "hn Audio 8 DJ"   ///< name without a config line
#define A8DJ_NAME_MAX     64                ///< name buffer size, including the NUL

/**
 * Copies at most n bytes of src into out (size bytes), trimmed and cut back
 * to a UTF-8 character boundary.
 *
 * @param src  Text, not necessarily NUL-terminated.
 * @param n    Bytes of src to consider.
 * @param out  Receives the NUL-terminated result.
 * @param size Size of out; the result is also kept below A8DJ_NAME_MAX.
 */
static inline void A8DJ_NameCopy(const char *src, size_t n, char *out, size_t size)
{
    if (size == 0) return;
    while (n && (*src == ' ' || *src == '\t')) { src++; n--; }
    while (n && (src[n - 1] == ' ' || src[n - 1] == '\t' || src[n - 1] == '\r')) n--;
    size_t cap = size < A8DJ_NAME_MAX ? size : A8DJ_NAME_MAX;
    if (n > cap - 1) {
        n = cap - 1;
        while (n && ((unsigned char)src[n] & 0xC0) == 0x80) n--;   // src[n] continues a character
        while (n && (src[n - 1] == ' ' || src[n - 1] == '\t')) n--;
    }
    memcpy(out, src, n);
    out[n] = 0;
}

/**
 * Splits one config line into trimmed key and raw value.
 *
 * @param line   Start of the line.
 * @param end    End of the line (its '\n' or the terminating NUL).
 * @param key    Receives the start of the key.
 * @param keyLen Receives the key length.
 * @param value  Receives the start of the value (right after '=').
 * @return Nonzero for a "key=value" line that is not a comment.
 */
static inline int A8DJ_NameSplit(const char *line, const char *end, const char **key, size_t *keyLen,
                          const char **value)
{
    while (line < end && (*line == ' ' || *line == '\t')) line++;
    if (line == end || *line == '#') return 0;
    const char *eq = memchr(line, '=', (size_t)(end - line));
    if (!eq) return 0;
    const char *k = eq;
    while (k > line && (k[-1] == ' ' || k[-1] == '\t')) k--;
    *key = line;
    *keyLen = (size_t)(k - line);
    *value = eq + 1;
    return 1;
}

/**
 * Finds the name for a device in config text.
 *
 * @param text   Config file contents, NULL for no file.
 * @param serial USB serial number without padding, "" if unknown.
 * @param out    Receives the name; A8DJ_DEFAULT_NAME if no line applies.
 * @param size   Size of out.
 */
static inline void A8DJ_ResolveName(const char *text, const char *serial, char *out, size_t size)
{
    char global[A8DJ_NAME_MAX] = "", device[A8DJ_NAME_MAX] = "";
    size_t serialLen = strlen(serial);
    for (const char *line = text; line && *line; ) {
        const char *end = strchr(line, '\n');
        if (!end) end = line + strlen(line);
        const char *key, *value;
        size_t keyLen;
        if (A8DJ_NameSplit(line, end, &key, &keyLen, &value)) {
            if (keyLen == 4 && !memcmp(key, "name", 4))
                A8DJ_NameCopy(value, (size_t)(end - value), global, sizeof(global));
            else if (serialLen && keyLen == 5 + serialLen && !memcmp(key, "name.", 5) &&
                     !memcmp(key + 5, serial, serialLen))
                A8DJ_NameCopy(value, (size_t)(end - value), device, sizeof(device));
        }
        line = *end ? end + 1 : end;
    }
    const char *name = device[0] ? device : global[0] ? global : A8DJ_DEFAULT_NAME;
    A8DJ_NameCopy(name, strlen(name), out, size);
}

/**
 * Appends n bytes of s and a newline to out.
 *
 * @param out  Output buffer.
 * @param size Size of out.
 * @param used Bytes already in out; advanced.
 * @param s    Line without its newline.
 * @param n    Length of s.
 * @return 0, or -1 if it does not fit.
 */
static inline int A8DJ_NameAppend(char *out, size_t size, size_t *used, const char *s, size_t n)
{
    if (*used + n + 2 > size) return -1;
    memcpy(out + *used, s, n);
    *used += n;
    out[(*used)++] = '\n';
    out[*used] = 0;
    return 0;
}

/**
 * Rewrites config text so that key has the given name: the first line of the
 * key is replaced, further ones are dropped, and the line is appended if the
 * key was missing. An empty name removes the key. Other lines stay as they are.
 *
 * @param text Config file contents, NULL for no file.
 * @param key  "name" or "name.<serial>".
 * @param name New name; only its first line counts.
 * @param out  Receives the new contents, ending in a newline unless empty.
 * @param size Size of out.
 * @return 0, or -1 if out is too small.
 */
static inline int A8DJ_RenderName(const char *text, const char *key, const char *name, char *out, size_t size)
{
    if (size == 0) return -1;
    char value[A8DJ_NAME_MAX], line[A8DJ_NAME_MAX + 80];
    const char *nl = strpbrk(name, "\r\n");
    A8DJ_NameCopy(name, nl ? (size_t)(nl - name) : strlen(name), value, sizeof(value));
    int own = snprintf(line, sizeof(line), "%s=%s", key, value);
    if (own < 0 || (size_t)own >= sizeof(line)) return -1;
    size_t keyLen = strlen(key), used = 0;
    int written = !value[0];   // an empty name is never written
    out[0] = 0;
    for (const char *p = text; p && *p; ) {
        const char *end = strchr(p, '\n');
        if (!end) end = p + strlen(p);
        const char *k, *v;
        size_t kLen;
        if (A8DJ_NameSplit(p, end, &k, &kLen, &v) && kLen == keyLen && !memcmp(k, key, keyLen)) {
            if (!written && A8DJ_NameAppend(out, size, &used, line, (size_t)own)) return -1;
            written = 1;
        } else if (A8DJ_NameAppend(out, size, &used, p, (size_t)(end - p))) {
            return -1;
        }
        p = *end ? end + 1 : end;
    }
    if (!written && A8DJ_NameAppend(out, size, &used, line, (size_t)own)) return -1;
    return 0;
}

#endif
