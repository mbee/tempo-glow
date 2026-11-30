#include "ota_logic.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

void ota_normalize_version(const char *in, char *out, size_t out_len) {
    if (!out || out_len == 0) {
        return;
    }
    out[0] = '\0';
    if (!in) {
        return;
    }
    while (*in && isspace((unsigned char)*in)) {
        in++;
    }
    if (*in == 'v' || *in == 'V') {
        in++;
    }
    size_t i = 0;
    while (*in && !isspace((unsigned char)*in) && i + 1 < out_len) {
        out[i++] = *in++;
    }
    out[i] = '\0';
}

static void parse_semver_parts(const char *ver, int parts[3]) {
    parts[0] = parts[1] = parts[2] = 0;
    if (!ver) {
        return;
    }
    while (*ver && isspace((unsigned char)*ver)) {
        ver++;
    }
    if (*ver == 'v' || *ver == 'V') {
        ver++;
    }
    for (int i = 0; i < 3 && *ver; i++) {
        char *end = NULL;
        long v = strtol(ver, &end, 10);
        if (end == ver) {
            break;
        }
        parts[i] = (v < 0) ? 0 : (int)v;
        ver = end;
        if (*ver == '.') {
            ver++;
        } else {
            break;
        }
    }
}

int ota_compare_semver(const char *a, const char *b) {
    int pa[3], pb[3];
    parse_semver_parts(a, pa);
    parse_semver_parts(b, pb);
    for (int i = 0; i < 3; i++) {
        if (pa[i] != pb[i]) {
            return (pa[i] < pb[i]) ? -1 : 1;
        }
    }
    return 0;
}

static const char *skip_ws(const char *p) {
    while (*p && isspace((unsigned char)*p)) {
        p++;
    }
    return p;
}

static const char *extract_quoted(const char *p, char *out, size_t out_len) {
    if (!p || *p != '"') {
        return NULL;
    }
    p++;
    size_t i = 0;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1] != '\0') {
            p++;
        }
        if (out && i + 1 < out_len) {
            out[i++] = *p;
        }
        p++;
    }
    if (out && out_len > 0) {
        out[i] = '\0';
    }
    return (*p == '"') ? (p + 1) : NULL;
}

static bool ends_with(const char *str, const char *suffix) {
    size_t slen = strlen(str);
    size_t suflen = strlen(suffix);
    if (suflen > slen) {
        return false;
    }
    return strcmp(str + slen - suflen, suffix) == 0;
}

bool ota_parse_github_release(const char *json,
                              char *out_version,
                              size_t out_version_len,
                              char *out_bin_url,
                              size_t out_bin_url_len) {
    if (out_version && out_version_len > 0) {
        out_version[0] = '\0';
    }
    if (out_bin_url && out_bin_url_len > 0) {
        out_bin_url[0] = '\0';
    }
    if (!json) {
        return false;
    }

    bool found_ver = false;
    bool found_preferred_url = false;
    bool found_any_bin = false;

    const char *p = json;
    while (*p) {
        const char *q = strchr(p, '"');
        if (!q) {
            break;
        }
        char key[32];
        const char *after = extract_quoted(q, key, sizeof(key));
        if (!after) {
            break;
        }
        p = after;

        const char *colon = skip_ws(p);
        if (*colon != ':') {
            continue;
        }
        const char *val = skip_ws(colon + 1);
        if (*val != '"') {
            continue;
        }

        if (!found_ver && strcmp(key, "tag_name") == 0) {
            char raw_tag[32];
            const char *next = extract_quoted(val, raw_tag, sizeof(raw_tag));
            if (next) {
                ota_normalize_version(raw_tag, out_version, out_version_len);
                found_ver = (out_version && out_version[0] != '\0');
                p = next;
            }
        } else if (!found_preferred_url && strcmp(key, "browser_download_url") == 0) {
            char url[320];
            const char *next = extract_quoted(val, url, sizeof(url));
            if (next) {
                if (ends_with(url, "tempo-glow.bin")) {
                    if (out_bin_url && out_bin_url_len > 0) {
                        strncpy(out_bin_url, url, out_bin_url_len - 1);
                        out_bin_url[out_bin_url_len - 1] = '\0';
                    }
                    found_preferred_url = true;
                    found_any_bin = true;
                } else if (!found_any_bin && ends_with(url, ".bin")) {
                    if (out_bin_url && out_bin_url_len > 0) {
                        strncpy(out_bin_url, url, out_bin_url_len - 1);
                        out_bin_url[out_bin_url_len - 1] = '\0';
                    }
                    found_any_bin = true;
                }
                p = next;
            }
        }
    }

    return found_ver && found_any_bin;
}
